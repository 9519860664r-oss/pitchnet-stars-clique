#pragma once

#include "../Models/Project.h"
#include "Constants.h"
#include "NoteTimeMap.h"
#include <algorithm>
#include <cmath>
#include <vector>

// Correct Pitch operates in semitones. Analyse once when opening the popup,
// then vary only a slowly moving, additive correction during the drag.
// Neither the original observations nor their fast residual are replaced.
namespace NaturalPitch
{
struct Frame
{
    float trend = 0.0f;
    float stability = 0.0f;
    float edgeDistance = 0.0f;
    float manualWeight = 0.0f;
};

struct Analysis
{
    bool voiced = false;
    float centre = 0.0f;
    std::vector<Frame> frames;
};

inline float smooth(float value) { return EdgePitch::smooth(value); }

// A moved diamond (even before its slope changes) reserves that side for
// the user's edit. Left and right remain independent, with their own fades.
inline bool preserveBase(const Note& note)
{
    return note.getEdgePitch().active() || note.getSmoothLeftFrames() > 0 ||
           note.getSmoothRightFrames() > 0;
}

inline float automaticWeight(const Note& note, int i, int length)
{
    const auto& edge = note.getEdgePitch();
    const EdgePitch defaults;
    const float t = static_cast<float>(i) / std::max(1, length - 1);
    float weight = 1.0f;
    if (edge.leftScale != 1.0f || edge.leftBoundary != defaults.leftBoundary ||
        edge.leftFade != defaults.leftFade)
        weight *= 1.0f - edge.weight(t, true);
    if (edge.rightScale != 1.0f || edge.rightBoundary != defaults.rightBoundary ||
        edge.rightFade != defaults.rightFade)
        weight *= 1.0f - edge.weight(t, false);
    if (note.getSmoothLeftFrames() > 0)
        weight *= smooth(static_cast<float>(i) / note.getSmoothLeftFrames());
    if (note.getSmoothRightFrames() > 0)
        weight *= smooth(static_cast<float>(length - 1 - i) / note.getSmoothRightFrames());
    return weight;
}

inline Analysis analyse(const Note& note, const AudioData& audio, const std::vector<float>& source)
{
    Analysis result;
    const int length = note.getDurationFrames();
    if (length <= 0 || note.isAllSibilant()) return result;
    const auto knots = NoteTimeMap::knots(note);
    const auto bounds = NoteTimeMap::sibilantBounds(note);
    const auto contour = NoteTimeMap::toOutput(source, note, length);
    const auto voiced = [&](int i) {
        const int frame = note.getStartFrame() + i;
        if (frame < bounds.headEnd || frame >= bounds.tailStart ||
            !std::isfinite(contour[i])) return false;
        const auto src = std::lround(NoteTimeMap::sourceFrameFor(knots, frame));
        if (src < 0) return false;
        const auto index = static_cast<size_t>(src);
        if (!audio.voicedMask.empty())
            return index < audio.voicedMask.size() && audio.voicedMask[index];
        return audio.rawF0.empty() || (index < audio.rawF0.size() && audio.rawF0[index] > 0.0f);
    };

    // Symmetric ~85 ms Gaussian. At 5 Hz less than 3% of a sinusoid
    // enters the trend. No interpolation over a breath or an unvoiced gap.
    static const auto kernel = [] {
        constexpr double sigma = 0.085 * SAMPLE_RATE / HOP_SIZE;
        std::vector<double> weights(1 + static_cast<size_t>(std::ceil(3 * sigma)));
        for (size_t j = 0; j < weights.size(); ++j)
            weights[j] = std::exp(-0.5 * static_cast<double>(j * j) / (sigma * sigma));
        return weights;
    }();
    const int radius = static_cast<int>(kernel.size() - 1);
    result.frames.resize(static_cast<size_t>(length));
    std::vector<std::pair<float, float>> candidates;
    double total = 0.0;
    int longestRun = 0;
    auto filtered = contour;
    for (int end = 0; end < length;)
    {
        if (!voiced(end)) { ++end; continue; }
        const int start = end++;
        while (end < length && voiced(end)) ++end;
        longestRun = std::max(longestRun, end - start);
        result.voiced = longestRun >= std::min(length, 3);
        // Still allow ordinary MIDI correction on short or contourless notes.
        if (source.empty() || end - start < 9) continue;

        // Filter the analysis copy once per voiced span, never across breaths.
        for (int j = start + 1; j + 1 < end; ++j)
            filtered[j] = std::clamp(contour[j], std::min(contour[j - 1], contour[j + 1]),
                                                 std::max(contour[j - 1], contour[j + 1]));
        for (int i = start; i < end; ++i)
        {
            double sum = 0.0, weight = 0.0;
            for (int j = std::max(start, i - radius); j <= std::min(end - 1, i + radius); ++j)
            {
                const double w = kernel[std::abs(j - i)];
                sum += w * filtered[j];
                weight += w;
            }
            auto& f = result.frames[i];
            f.trend = static_cast<float>(sum / weight) * note.getDeltaScale() +
                      note.getPitchOffset() + note.getDeltaOffset();
            f.edgeDistance = static_cast<float>(std::min(i - start, end - 1 - i));
            f.manualWeight = automaticWeight(note, i, length);
        }
        for (int i = start; i < end; ++i)
        {
            auto& f = result.frames[i];
            // A persistent plateau votes for the musical centre. Fast scoops,
            // landings and large bends have little or no vote.
            const int l = std::max(start, i - 7), r = std::min(end - 1, i + 7);
            const float motion = (std::abs(f.trend - result.frames[l].trend) +
                                  std::abs(result.frames[r].trend - f.trend)) * 14.0f / (r - l);
            f.stability = 1.0f - smooth((motion - 0.08f) / 0.20f);
            const float vote = f.stability * smooth(f.edgeDistance / 7.0f) * f.manualWeight *
                               (1.0f - smooth((std::abs(f.trend) - 0.60f) / 0.25f));
            if (vote > 0.0f) { candidates.emplace_back(f.trend, vote); total += vote; }
        }
    }
    if (total < 1.0)
    {
        result.frames.clear();
        return result;
    }
    // A weighted median prevents a single sustained miss from pulling
    // already-in-tune passages on either side away from the target.
    std::sort(candidates.begin(), candidates.end());
    double accumulated = 0.0;
    for (const auto& candidate : candidates)
    {
        accumulated += candidate.second;
        if (accumulated >= 0.5 * total) { result.centre = candidate.first; break; }
    }
    return result;
}

// Keep the macro's original tolerance behaviour, including the continuous
// interpolation for scale tuning. Never quantize individual frames to keys.
inline float shift(float deviation, float strength, bool snapToScale)
{
    if (strength <= 0.0f) return 0.0f;
    if (snapToScale) return -strength * deviation;
    const float allowance = (1.0f - strength) * 0.5f;
    return std::clamp(deviation, -allowance, allowance) - deviation;
}

// The empty result means use the exact pre-macro source (possibly a drawing).
inline std::vector<float> correct(const Note& note, const std::vector<float>& source,
                                  const Analysis& analysis, float deviation, float strength,
                                  bool snapToScale, float naturalness)
{
    if (strength <= 0.0f || analysis.frames.empty() || source.empty() ||
        std::abs(note.getDeltaScale()) < 0.1f) return {};
    // Edge scaling operates on deltas after the MIDI base is added to the
    // model. A zero slope would erase any compensation for a base move.
    const float midiMove = preserveBase(note) ? 0.0f :
        shift(deviation, strength, snapToScale);
    const float centre = std::abs(analysis.centre) < 0.015f ? 0.0f : analysis.centre;
    std::vector<float> offsets(analysis.frames.size(), 0.0f);
    bool changed = false;
    for (size_t i = 0; i < offsets.size(); ++i)
    {
        const auto& f = analysis.frames[i];
        const float drift = f.trend - centre;
        // Leave small fluctuations alone. Only sustained slow movement gets
        // local correction, and even then retain part of the singer's drift.
        const float local = smooth((std::abs(drift) - 0.03f) / 0.07f) * f.stability *
                            (1.0f - 0.25f * naturalness);
        const float bend = smooth((std::abs(drift) - 0.4f) / 0.35f);
        const float gesture = std::max(bend, 1.0f - f.stability);
        const float ramp = 2.0f + naturalness * (4.0f + 8.0f * gesture);
        const float protection = f.manualWeight * smooth(f.edgeDistance / ramp) *
                                 (1.0f - naturalness * gesture) * (1.0f - bend);
        const float audibleMove = shift(deviation + centre + local * drift, strength, snapToScale);
        // Subtract the movement the base MIDI already supplies. Carry the
        // whole original contour with this offset, never replace it by a line.
        const float move = audibleMove * protection - midiMove;
        offsets[i] = move / note.getDeltaScale();
        changed |= std::abs(move) >= 0.005f;
    }
    if (!changed) return {};

    // Map only the offsets back into source time. A round trip of the whole
    // vocal contour through a warp would progressively smooth its vibrato.
    const auto knots = NoteTimeMap::knots(note);
    const bool warped = static_cast<int>(source.size()) == note.getSrcDurationFrames() &&
                        NoteTimeMap::isUneven(knots);
    auto output = source;
    if (!warped)
    {
        if (offsets.size() != source.size())
            offsets = CurveResampler::resampleLinear(offsets, static_cast<int>(source.size()));
        for (size_t i = 0; i < output.size(); ++i) output[i] += offsets[i];
        return output;
    }
    for (size_t i = 0; i < output.size(); ++i)
    {
        const double pos = std::clamp(NoteTimeMap::outputAt(knots, note.getSrcStartFrame() + i + 0.5)
                                      - note.getStartFrame() - 0.5,
                                      0.0, static_cast<double>(offsets.size() - 1));
        const auto left = static_cast<size_t>(pos), right = std::min(left + 1, offsets.size() - 1);
        const float t = static_cast<float>(pos - left);
        output[i] += offsets[left] + t * (offsets[right] - offsets[left]);
    }
    return output;
}
} // namespace NaturalPitch
