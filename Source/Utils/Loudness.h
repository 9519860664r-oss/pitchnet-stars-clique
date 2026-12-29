#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

/**
 * Loudness of a recording whose notes are being turned up and down: LUFS
 * (ITU-R BS.1770-4, integrated), RMS and sample peak. The recording is read
 * once; measure() then answers at once for any set of note gains.
 *
 * PitchNet's waveform is mono and plays on both sides of the track, so it is
 * measured as a host's stereo meter shows it.
 */
class Loudness
{
public:
    static constexpr double kNone = -std::numeric_limits<double>::infinity();
    struct Region { int start = 0, end = 0; }; // samples of one note
    struct Result { double lufs = kNone, rms = kNone, peak = kNone; };

    Loudness() = default;
    Loudness(const float* samples, int count, int sampleRate, const std::vector<Region>& notes)
    {
        update(samples, count, sampleRate, std::numeric_limits<int>::max());
        const int block = blockSize(sampleRate);
        for (size_t n = 0; n < notes.size(); ++n)
            for (int b = std::max(0, (notes[n].start + block / 2) / block);
                 b < (notes[n].end + block / 2) / block && b < static_cast<int>(blocks.size()); ++b)
                blocks[static_cast<size_t>(b)].note = static_cast<int>(n);
    }

    /**
     * Follows a recording that is being edited: re-reads the seconds that
     * changed, at most `budget` of them per call, so it can run on a timer.
     * True when measure() has something new to say.
     */
    bool update(const float* samples, int count, int sampleRate, int budget)
    {
        const int block = blockSize(sampleRate), chunk = block * kChunk;
        const auto size = static_cast<size_t>(std::max(0, count) / block);
        bool changed = false;
        if (rate != sampleRate || blocks.size() != size)
        {
            changed = rate != sampleRate || size < blocks.size();
            rate = sampleRate;
            blocks.resize(size);
            // The last second may be longer or shorter now: always re-read it.
            marks.resize((size + kChunk - 1) / kChunk, 0);
        }
        for (size_t c = 0; c < marks.size() && budget > 0; ++c)
        {
            const int from = static_cast<int>(c) * chunk;
            const int to = std::min(static_cast<int>(size) * block, from + chunk);
            std::uint64_t mark = 1469598103934665603ull ^ static_cast<std::uint64_t>(to);
            for (int i = from; i < to; i += 16)
            {
                std::uint32_t bits;
                std::memcpy(&bits, samples + i, sizeof(bits));
                mark = (mark ^ bits) * 1099511628211ull;
            }
            if (mark == marks[c])
                continue;
            marks[c] = mark;
            read(samples, from, to, block);
            changed = true;
            --budget;
        }
        return changed;
    }

    /** `gainsDb`: what each note is changed by, in the order of the regions. */
    Result measure(const std::vector<float>& gainsDb) const
    {
        std::vector<double> gains;
        for (const float db : gainsDb) gains.push_back(std::pow(10.0, db / 10.0));
        const auto gainOf = [&](const Block& b) {
            return b.note >= 0 && b.note < static_cast<int>(gains.size()) ? gains[static_cast<size_t>(b.note)] : 1.0;
        };
        Result result;
        double peak = 0.0, power = 0.0;
        int sounding = 0;
        for (const auto& b : blocks)
        {
            const double g = gainOf(b);
            peak = std::max(peak, b.peak * std::sqrt(g));
            if (b.power * g > 1.0e-7) { power += b.power * g; ++sounding; } // without the silence
        }
        if (peak > 0.0) result.peak = 20.0 * std::log10(peak);
        if (sounding > 0) result.rms = 10.0 * std::log10(power / sounding);

        // 400 ms windows every 100 ms, gated at -70 LUFS, then 10 LU below
        // the level of what is left.
        std::vector<double> windows;
        for (size_t at = 0; at + 40 <= blocks.size(); at += 10)
        {
            double sum = 0.0;
            for (size_t i = at; i < at + 40; ++i) sum += blocks[i].weighted * gainOf(blocks[i]);
            windows.push_back(2.0 * sum / 40.0); // both sides
        }
        const auto mean = [&](double gate) {
            double sum = 0.0;
            int count = 0;
            for (const double w : windows)
                if (w > gate) { sum += w; ++count; }
            return count > 0 ? sum / count : 0.0;
        };
        const double absolute = std::pow(10.0, (-70.0 + 0.691) / 10.0);
        const double level = mean(std::max(absolute, mean(absolute) * 0.1));
        if (level > 0.0) result.lufs = -0.691 + 10.0 * std::log10(level);
        return result;
    }

private:
    static constexpr int kChunk = 100; // blocks re-read together: one second
    static int blockSize(int sampleRate) { return std::max(1, sampleRate / 100); } // 10 ms

    void read(const float* samples, int from, int to, int block)
    {
        Filter shelf = Filter::shelf(rate), highPass = Filter::highPass(rate);
        for (int i = std::max(0, from - 30 * block); i < from; ++i) // let the filters settle
            highPass(shelf(samples[i]));
        for (int at = from; at < to; at += block)
        {
            auto& out = blocks[static_cast<size_t>(at / block)];
            out = {0.0, 0.0, 0.0, out.note};
            for (int i = at; i < at + block; ++i)
            {
                const double x = samples[i], k = highPass(shelf(x));
                out.power += x * x / block;
                out.weighted += k * k / block;
                out.peak = std::max(out.peak, std::abs(x));
            }
        }
    }

    struct Block { double power = 0.0, weighted = 0.0, peak = 0.0; int note = -1; };
    struct Filter
    {
        double b0, b1, b2, a1, a2, z1 = 0.0, z2 = 0.0;
        double operator()(double x)
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        static Filter shelf(double rate)
        {
            const double k = std::tan(3.14159265358979323846 * 1681.974450955533 / rate), q = 0.7071752369554196;
            const double vh = std::pow(10.0, 3.999843853973347 / 20.0), vb = std::pow(vh, 0.4996667741545416);
            const double a0 = 1.0 + k / q + k * k;
            return {(vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
                    2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
        }
        static Filter highPass(double rate)
        {
            const double k = std::tan(3.14159265358979323846 * 38.13547087602444 / rate), q = 0.5003270373238773;
            const double a0 = 1.0 + k / q + k * k;
            return {1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
        }
    };
    std::vector<Block> blocks;
    std::vector<std::uint64_t> marks;
    int rate = 0;
};
