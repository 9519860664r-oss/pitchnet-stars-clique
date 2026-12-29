#include "KeyDetector.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace
{
constexpr double kPi = juce::MathConstants<double>::pi;
/** How much better a new key must fit before it counts as a change. */
constexpr double kChangePrice = 50.0;
// A fifth apart, or major against minor on one tonic: a chord or two sounds like it.
constexpr double kClosePrice = 75.0;

float centsOf(float hz) { return 1200.0f * std::log2(hz / 440.0f); }

/** `value` moved into (-half, half] by whole multiples of 2 * half. */
float wrap(float value, float half)
{
    return value - 2.0f * half * std::floor((value + half) / (2.0f * half));
}

struct Point
{
    int frame;
    float hz, cents, weight;
};

/** The offset (-50..50 cents) most of the points agree on. */
float agreedOffset(const std::vector<Point>& points)
{
    if (points.empty()) return 0.0f;
    std::array<double, 100> bins{};
    for (const auto& p : points)
        bins[static_cast<size_t>(juce::jlimit(0, 99, static_cast<int>(std::floor(wrap(p.cents, 50.0f) + 50.0f))))] += p.weight;
    int best = 0;
    double bestSum = -1.0;
    for (int centre = 0; centre < 100; ++centre)
    {
        double sum = 0.0;
        for (int d = -21; d <= 21; ++d)
            sum += bins[static_cast<size_t>((centre + d + 100) % 100)] * std::exp(-0.5 * d * d / 49.0);
        if (sum > bestSum) { bestSum = sum; best = centre; }
    }
    const float centre = static_cast<float>(best) - 49.5f;
    double sum = 0.0, weight = 0.0;
    for (const auto& p : points)
    {
        const float d = wrap(p.cents - centre, 50.0f);
        if (std::abs(d) < 15.0f) { sum += d * p.weight; weight += p.weight; }
    }
    return wrap(centre + static_cast<float>(sum / std::max(1.0e-9, weight)), 50.0f);
}
} // namespace

KeyDetector::KeyDetector()
{
    window.resize(kSize);
    for (int i = 0; i < kSize; ++i)
        window[static_cast<size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / (kSize - 1)));
    scratch.resize(kSize * 2);
    history.resize(kSize);
    prepare(44100.0);
}

void KeyDetector::prepare(double sampleRate)
{
    factor = std::max(1, static_cast<int>(std::lround(sampleRate / 11025.0)));
    rate = sampleRate / factor;
    // Windowed sinc. Nothing above 3 kHz is used, so the band may be wide.
    const int length = 16 * factor + 1;
    taps.assign(static_cast<size_t>(length), 0.0f);
    line.assign(static_cast<size_t>(length), 0.0f);
    double sum = 0.0;
    for (int i = 0; i < length; ++i)
    {
        const double t = i - (length - 1) * 0.5, cutoff = 0.36 / factor;
        const double sinc = t == 0.0 ? 2.0 * cutoff : std::sin(2.0 * kPi * cutoff * t) / (kPi * t);
        const double v = sinc * (0.42 - 0.5 * std::cos(2.0 * kPi * i / (length - 1)) + 0.08 * std::cos(4.0 * kPi * i / (length - 1)));
        taps[static_cast<size_t>(i)] = static_cast<float>(v);
        sum += v;
    }
    for (auto& v : taps) v = static_cast<float>(v / sum);
    reset();
}

void KeyDetector::reset()
{
    std::fill(line.begin(), line.end(), 0.0f);
    linePos = phase = filled = 0;
    decimated = 0;
    clock = 0.0;
    frames.clear();
    steps.clear();
    settled = 0;
}

void KeyDetector::push(const float* mono, int numSamples)
{
    const int length = static_cast<int>(taps.size());
    for (int n = 0; n < numSamples; ++n)
    {
        line[static_cast<size_t>(linePos)] = mono[n];
        linePos = linePos + 1 == length ? 0 : linePos + 1;
        if (++phase < factor) continue;
        phase = 0;
        float sum = 0.0f;
        int k = linePos;
        for (int i = 0; i < length; ++i)
        {
            sum += taps[static_cast<size_t>(i)] * line[static_cast<size_t>(k)];
            k = k + 1 == length ? 0 : k + 1;
        }
        history[static_cast<size_t>(filled++)] = sum;
        ++decimated;
        if (filled == kSize)
        {
            frame();
            std::copy(history.begin() + kHop, history.end(), history.begin());
            filled = kSize - kHop;
        }
    }
}

void KeyDetector::frame()
{
    for (int i = 0; i < kSize; ++i)
        scratch[static_cast<size_t>(i)] = history[static_cast<size_t>(i)] * window[static_cast<size_t>(i)];
    std::fill(scratch.begin() + kSize, scratch.end(), 0.0f);
    fft.performFrequencyOnlyForwardTransform(scratch.data(), true);
    const float scale = 4.0f / kSize;
    float loudest = 0.0f;
    for (int k = 0; k <= kSize / 2; ++k) loudest = std::max(loudest, scratch[static_cast<size_t>(k)] *= scale);

    std::vector<Peak> peaks;
    const int first = static_cast<int>(35.0 * kSize / rate), last = static_cast<int>(3000.0 * kSize / rate);
    for (int k = first; k < last; ++k)
    {
        const float l = scratch[static_cast<size_t>(k - 1)], c = scratch[static_cast<size_t>(k)], r = scratch[static_cast<size_t>(k + 1)];
        if (!(c > l && c >= r && c > loudest * 1.0e-3f && c > 1.0e-5f)) continue;
        const float a = std::log(l + 1.0e-12f), b = std::log(c + 1.0e-12f), g = std::log(r + 1.0e-12f);
        const float d = 0.5f * (a - g) / (a - 2.0f * b + g - 1.0e-12f);
        peaks.push_back({static_cast<float>((k + d) * rate / kSize), std::exp(b - 0.25f * (a - g) * d), 0.0f, true});
    }
    const auto keep = std::min(peaks.size(), static_cast<size_t>(kPeaksPerFrame));
    std::partial_sort(peaks.begin(), peaks.begin() + static_cast<std::ptrdiff_t>(keep), peaks.end(),
                      [](const Peak& a, const Peak& b) { return a.level > b.level; });
    peaks.resize(keep);
    // Harmonics are not equal-tempered, so a peak that a lower one explains as
    // its 3rd, 5th... says nothing about the tuning.
    static const std::array<float, 6> harmonics = [] {
        std::array<float, 6> cents{};
        const int numbers[] = {3, 5, 6, 7, 9, 10};
        for (size_t i = 0; i < cents.size(); ++i) cents[i] = 1200.0f * std::log2(static_cast<float>(numbers[i]));
        return cents;
    }();
    for (auto& p : peaks) p.cents = centsOf(p.hz);
    const auto forTuning = std::min(peaks.size(), static_cast<size_t>(kTuningPeaks));
    for (size_t i = 0; i < forTuning; ++i)
        for (size_t j = 0; j < forTuning; ++j)
            if (peaks[j].hz > 75.0f && peaks[j].level > 0.36f * peaks[i].level)
                for (const float h : harmonics)
                    if (std::abs(peaks[i].cents - h - peaks[j].cents) < 30.0f) peaks[i].plain = false;

    if (frames.size() >= kMaxFrames)
    {
        frames.erase(frames.begin(), frames.begin() + kDroppedFrames);
        const int dropped = std::min(static_cast<int>(steps.size()), kDroppedFrames / KeyNet::kStepFrames);
        steps.erase(steps.begin(), steps.begin() + dropped);
        settled = std::max(0, settled - dropped);
    }
    frames.push_back({std::move(peaks), clock + (static_cast<double>(decimated) - kSize / 2) / rate});
}

bool KeyDetector::readNotes(float tuning, float reference, const std::function<bool()>& cancelled)
{
    // What was read stays good while tuning and level hardly move.
    if (steps.empty() || std::abs(tuning - stepsTuning) > 3.0f || std::abs(std::log(reference / stepsReference)) > 0.12f)
    {
        settled = 0;
        stepsTuning = tuning;
        stepsReference = reference;
    }
    const int total = static_cast<int>(frames.size()) / KeyNet::kStepFrames;
    steps.resize(static_cast<size_t>(total));
    std::vector<float> notes;
    for (int from = settled; from < total;)
    {
        if (cancelled && cancelled()) return false;
        const int to = std::min(total, from + 64);
        const int first = std::max(0, from - KeyNet::kReach), last = std::min(total, to + KeyNet::kReach);
        const int rows = (last - first) * KeyNet::kStepFrames;
        notes.assign(static_cast<size_t>(rows) * KeyNet::kPitches, 0.0f);
        for (int t = 0; t < rows; ++t)
            for (const auto& p : frames[static_cast<size_t>(first * KeyNet::kStepFrames + t)].peaks)
            {
                if (p.level <= stepsReference * 2.0e-3f) break; // strongest first
                const float at = (p.cents - stepsTuning) / 100.0f + 45.0f, nearest = std::round(at); // 0 = C1
                if (nearest < 0.0f || nearest >= static_cast<float>(KeyNet::kPitches)) continue;
                const float off = (at - nearest) / 0.5f;
                notes[static_cast<size_t>(t) * KeyNet::kPitches + static_cast<size_t>(nearest)] +=
                    std::sqrt(p.level / stepsReference) * std::max(0.0f, 1.0f - off * off);
            }
        const auto read = KeyNet::run(notes, last - first);
        std::copy(read.begin() + (from - first), read.begin() + (to - first), steps.begin() + from);
        from = to;
        settled = std::max(settled, std::min(to, total - KeyNet::kReach));
    }
    return true;
}

KeyDetector::Result KeyDetector::analyse(const std::function<bool()>& cancelled)
{
    Result result;
    result.seconds = secondsHeard();
    // The level everything is measured against: a loud, not the loudest, frame.
    std::vector<float> levels;
    for (const auto& f : frames)
        if (!f.peaks.empty()) levels.push_back(f.peaks.front().level);
    if (levels.size() < 8 || result.seconds < kMinSeconds) return result;
    std::sort(levels.begin(), levels.end());
    const float reference = levels[static_cast<size_t>((levels.size() - 1) * 0.95)];

    // ---- Tuning ------------------------------------------------------------
    std::vector<Point> plain;
    for (int t = 0; t < static_cast<int>(frames.size()); ++t)
    {
        const auto& peaks = frames[static_cast<size_t>(t)].peaks;
        for (size_t i = 0; i < std::min(peaks.size(), static_cast<size_t>(kTuningPeaks)); ++i)
            if (const auto& p = peaks[i]; p.plain && p.level > reference * 4.0e-3f && p.hz > 75.0f && p.hz < 1600.0f)
                plain.push_back({t, p.hz, p.cents, std::sqrt(p.level / reference)});
    }
    if (plain.size() < 20) return result;
    float tuning = agreedOffset(plain);
    // A beat half-way between two notes must not hop from one to the other.
    if (!steps.empty()) tuning = stepsTuning + wrap(tuning - stepsTuning, 50.0f);
    result.referenceHz = 440.0 * std::pow(2.0, tuning / 1200.0);

    // ---- Each note against that tuning -------------------------------------
    double total = 0.0;
    for (const auto& p : plain) total += p.weight;
    std::array<std::vector<Point>, 12> byNote;
    for (auto p : plain)
    {
        const float steps = (p.cents - tuning) / 100.0f + 9.0f;
        const float nearest = std::round(steps);
        p.cents = (steps - nearest) * 100.0f;
        byNote[static_cast<size_t>(((static_cast<int>(nearest) % 12) + 12) % 12)].push_back(p);
    }
    for (size_t n = 0; n < 12; ++n)
    {
        double weight = 0.0;
        int distinct = 0, previous = -1;
        for (const auto& p : byNote[n])
        {
            weight += p.weight;
            if (p.frame != previous) { ++distinct; previous = p.frame; }
        }
        auto& note = result.notes[n];
        note.share = static_cast<float>(weight / total);
        if (note.share < 0.02f || distinct < 12) continue;
        note.cents = agreedOffset(byNote[n]);
        double agreeing = 0.0;
        for (const auto& p : byNote[n])
            if (std::abs(p.cents - note.cents) < 12.0f) agreeing += p.weight;
        // Slides and vibrato spread out; a detuned note stays in one place.
        note.heard = agreeing > 0.6 * weight;
        if (!note.heard) note.cents = 0.0f;
    }

    // ---- Key ---------------------------------------------------------------
    if (!readNotes(tuning, reference, cancelled) || steps.empty()) return result;
    std::array<double, 24> score{};
    double weight = 1.0e-6;
    for (const auto& step : steps)
    {
        weight += step.weight;
        for (size_t k = 0; k < 24; ++k) score[k] += static_cast<double>(step.key[k]) * step.weight;
    }
    double highest = -1.0e9, sum = 0.0;
    for (auto& s : score) highest = std::max(highest, s /= weight);
    for (auto& s : score) sum += s = std::exp(s - highest);
    for (size_t k = 0; k < 24; ++k)
        result.keys[k] = {static_cast<int>(k % 12), k >= 12, static_cast<float>(score[k] / sum)};
    std::stable_sort(result.keys.begin(), result.keys.end(),
                     [](const Key& a, const Key& b) { return a.probability > b.probability; });
    result.parts = findParts();
    result.valid = true;
    return result;
}

std::vector<KeyDetector::Part> KeyDetector::findParts() const
{
    // What was heard at the same place of the project counts together, however
    // often and in whatever order it was played.
    const double length = kHop * KeyNet::kStepFrames / rate;
    struct Place { std::array<double, 24> key{}; double weight = 0.0; };
    std::map<juce::int64, Place> places;
    double loudest = 0.0;
    for (size_t s = 0; s < steps.size(); ++s)
    {
        const double middle = (frames[s * 4 + 1].seconds + frames[s * 4 + 2].seconds) * 0.5;
        if (!std::isfinite(middle)) continue;
        auto& place = places[static_cast<juce::int64>(std::floor(middle / length))];
        for (size_t k = 0; k < 24; ++k) place.key[k] += static_cast<double>(steps[s].key[k]) * steps[s].weight;
        place.weight += steps[s].weight;
    }
    if (places.empty()) return {};
    for (const auto& [at, place] : places) loudest += place.weight;
    loudest /= static_cast<double>(places.size());

    // The likeliest path through the keys, where every change has its price.
    // A relative key has the same notes, so it is not a change.
    const auto notesOf = [](size_t k) { return k < 12 ? k : (k - 12 + 3) % 12; };
    std::vector<std::array<unsigned char, 24>> came;
    std::array<double, 24> best{};
    for (const auto& [at, place] : places)
    {
        std::array<double, 24> fit{};
        double highest = -1.0e9, sum = 0.0;
        for (size_t k = 0; k < 24; ++k) highest = std::max(highest, fit[k] = place.key[k] / (place.weight + 1.0e-9));
        for (const double f : fit) sum += std::exp(f - highest);
        const double trust = std::min(2.0, place.weight / (loudest + 1.0e-9));
        const auto before = best;
        std::array<unsigned char, 24> from{};
        for (size_t k = 0; k < 24; ++k)
        {
            double reach = before[k];
            from[k] = static_cast<unsigned char>(k);
            if (!came.empty())
                for (size_t j = 0; j < 24; ++j)
                    if (notesOf(j) != notesOf(k))
                    {
                        const size_t apart = (notesOf(k) + 12 - notesOf(j)) % 12;
                        const bool close = apart == 5 || apart == 7 || j % 12 == k % 12;
                        const double price = close ? kClosePrice : kChangePrice;
                        if (before[j] - price > reach)
                        {
                            reach = before[j] - price;
                            from[k] = static_cast<unsigned char>(j);
                        }
                    }
            best[k] = reach + trust * (fit[k] - highest - std::log(sum));
        }
        came.push_back(from);
    }
    auto key = static_cast<size_t>(std::max_element(best.begin(), best.end()) - best.begin());
    std::vector<size_t> path(came.size());
    for (size_t i = came.size(); i-- > 0;)
    {
        path[i] = key;
        key = came[i][key];
    }
    std::vector<Part> parts;
    size_t i = 0;
    for (const auto& [at, place] : places)
    {
        const size_t k = path[i];
        if (i == 0 || path[i - 1] != k)
            parts.push_back({static_cast<double>(at) * length, static_cast<int>(k % 12), k >= 12, 0.0});
        parts.back().length += length;
        ++i;
    }
    return parts;
}
