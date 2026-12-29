#include "KeyNet.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace KeyNet
{
namespace
{
/** One convolution over time and pitch, unpacked from its 8-bit weights. */
struct Layer
{
    int in = 0, out = 0, time = 0, pitch = 0;
    std::vector<float> weights, bias; // out, in, time, pitch
};

struct Network
{
    std::array<Layer, 7> layers;
    explicit Network(const unsigned int*& at)
    {
        const auto number = [&] { return static_cast<int>(*at++); };
        const auto real = [&] {
            float value;
            std::memcpy(&value, at++, sizeof(value));
            return value;
        };
        for (auto& layer : layers)
        {
            layer.out = number();
            layer.in = number();
            layer.time = number();
            layer.pitch = number();
            std::vector<float> scale(static_cast<size_t>(layer.out));
            for (auto& v : scale) v = real();
            layer.bias.resize(scale.size());
            for (auto& v : layer.bias) v = real();
            const size_t each = static_cast<size_t>(layer.in * layer.time * layer.pitch), count = each * scale.size();
            layer.weights.resize(count);
            const auto* packed = reinterpret_cast<const std::int8_t*>(at);
            for (size_t i = 0; i < count; ++i) layer.weights[i] = static_cast<float>(packed[i]) * scale[i / each];
            at += (count + 3) / 4;
        }
    }
};

/** Several networks trained apart agree more often than any one is right. */
const std::vector<Network>& networks()
{
    static const std::vector<Network> all = [] {
        std::vector<Network> read;
        const auto* at = Weights::data;
        for (auto left = *at++; left > 0; --left) read.emplace_back(at);
        return read;
    }();
    return all;
}

/** channels x time x width */
struct Map
{
    int channels, time, width;
    std::vector<float> data;
    Map(int c, int t, int w) : channels(c), time(t), width(w), data(static_cast<size_t>(c) * t * w, 0.0f) {}
    float* row(int c, int t) { return data.data() + (static_cast<size_t>(c) * time + t) * width; }
    const float* row(int c, int t) const { return data.data() + (static_cast<size_t>(c) * time + t) * width; }
};

/** Adds `count` weights' worth of one row to another. The width is known when
    compiling, so the compiler turns the loops into vector code. */
template <int Width>
void gather(float* __restrict to, const float* __restrict x, const float* __restrict w, int count)
{
    int p = 0;
    for (; p + 4 <= count; p += 4, x += 4)
    {
        const float a = w[p], b = w[p + 1], c = w[p + 2], d = w[p + 3];
        for (int i = 0; i < Width; ++i) to[i] += a * x[i] + b * x[i + 1] + c * x[i + 2] + d * x[i + 3];
    }
    for (; p < count; ++p, ++x)
        for (int i = 0; i < Width; ++i) to[i] += w[p] * x[i];
}

/** Same size out as in; silence before and after, and pitch either ends in
    silence too or goes round in octaves. */
Map convolve(const Map& in, const Layer& layer, bool octaves)
{
    const int left = octaves ? 0 : layer.pitch / 2, wide = in.width + layer.pitch - 1;
    Map padded(in.channels, in.time, wide), out(layer.out, in.time, in.width);
    for (int c = 0; c < in.channels; ++c)
        for (int t = 0; t < in.time; ++t)
        {
            const float* from = in.row(c, t);
            float* to = padded.row(c, t);
            std::copy(from, from + in.width, to + left);
            if (octaves)
                for (int p = in.width; p < wide; ++p) to[p] = from[p - in.width];
        }
    for (int o = 0; o < layer.out; ++o)
        for (int t = 0; t < in.time; ++t)
        {
            float* const to = out.row(o, t);
            std::fill(to, to + in.width, layer.bias[static_cast<size_t>(o)]);
            for (int c = 0; c < in.channels; ++c)
                for (int k = 0; k < layer.time; ++k)
                {
                    const int from = t + k - layer.time / 2;
                    if (from < 0 || from >= in.time) continue;
                    const float* const source = padded.row(c, from);
                    const float* const weights = layer.weights.data() +
                        ((static_cast<size_t>(o) * in.channels + c) * layer.time + k) * layer.pitch;
                    if (in.width == 12) gather<12>(to, source, weights, layer.pitch);
                    else gather<kPitches>(to, source, weights, layer.pitch);
                }
        }
    return out;
}

void rectify(Map& map)
{
    for (auto& v : map.data) v = std::max(0.0f, v);
}

/** Adds what one network says, its keys times their weight. */
void listen(const std::array<Layer, 7>& layers, const std::vector<float>& frames, int steps, std::vector<Step>& result)
{
    Map x(2, steps, kPitches);
    for (int t = 0; t < steps; ++t)
        for (int f = 0; f < kStepFrames; ++f)
        {
            const float* from = frames.data() + static_cast<size_t>(t * kStepFrames + f) * kPitches;
            for (int p = 0; p < kPitches; ++p)
            {
                x.row(0, t)[p] += from[p] / kStepFrames;
                x.row(1, t)[p] = std::max(x.row(1, t)[p], from[p]);
            }
        }
    for (size_t l = 0; l < 3; ++l)
    {
        x = convolve(x, layers[l], false);
        rectify(x);
    }
    // The seven octaves of a note become channels of its pitch class.
    Map folded(x.channels * 7, steps, 12);
    for (int c = 0; c < x.channels; ++c)
        for (int t = 0; t < steps; ++t)
            for (int o = 0; o < 7; ++o)
                std::copy(x.row(c, t) + o * 12, x.row(c, t) + o * 12 + 12, folded.row(c * 7 + o, t));
    x = convolve(folded, layers[3], false);
    rectify(x);
    x = convolve(x, layers[4], true);
    rectify(x);
    Map deeper = convolve(x, layers[5], true);
    for (size_t i = 0; i < x.data.size(); ++i) x.data[i] = std::max(0.0f, x.data[i] + deeper.data[i]);
    const Map out = convolve(x, layers[6], true);

    for (int t = 0; t < steps; ++t)
    {
        auto& step = result[static_cast<size_t>(t)];
        float sum = 0.0f;
        for (int p = 0; p < 12; ++p) sum += out.row(2, t)[p];
        const float weight = std::log1p(std::exp(sum / 12.0f));
        for (size_t p = 0; p < 12; ++p)
        {
            step.key[p] += weight * out.row(0, t)[p];
            step.key[p + 12] += weight * out.row(1, t)[p];
        }
        step.weight += weight;
    }
}
} // namespace

std::vector<Step> run(const std::vector<float>& frames, int steps)
{
    std::vector<Step> result(static_cast<size_t>(std::max(0, steps)));
    if (steps <= 0) return result;
    for (const auto& network : networks()) listen(network.layers, frames, steps, result);
    for (auto& step : result)
        for (auto& key : step.key) key /= step.weight + 1.0e-6f;
    return result;
}
} // namespace KeyNet
