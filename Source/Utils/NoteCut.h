#pragma once

#include "../Models/Note.h"
#include "NoteTimeMap.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace NoteCut
{
// A cut has one source position but may have different playback positions
// in the recording, the last automatic alignment and the hand-edited take.
// Split each timing map at the same source sample, normalising its anchors
// to the two new spans.
inline void splitTimingMaps(const Note& original, Note& left, Note& right)
{
    const int boundary = right.getSrcStartFrame();
    if (original.getSrcDurationFrames() <= 0) return;
    const float sourceCut = static_cast<float>(boundary - original.getSrcStartFrame()) /
                            original.getSrcDurationFrames();
    const auto anchorsFor = [sourceCut](const std::vector<Note::WarpAnchor>& anchors, float outputCut)
    {
        std::pair<std::vector<Note::WarpAnchor>, std::vector<Note::WarpAnchor>> parts;
        for (const auto& a : anchors)
        {
            if (a.src < sourceCut && a.dst < outputCut)
                parts.first.push_back({a.src / sourceCut, a.dst / outputCut});
            else if (a.src > sourceCut && a.dst > outputCut)
                parts.second.push_back({(a.src - sourceCut) / (1.0f - sourceCut),
                                        (a.dst - outputCut) / (1.0f - outputCut)});
        }
        return parts;
    };
    auto current = anchorsFor(original.getWarpAnchors(),
                              static_cast<float>(left.getDurationFrames()) / original.getDurationFrames());
    left.setWarpAnchors(std::move(current.first));
    right.setWarpAnchors(std::move(current.second));
    if (!original.hasAlignSource()) return;

    Note map = original;
    const auto splitMap = [&](int start, int end, const std::vector<Note::WarpAnchor>& anchors,
                              auto setter)
    {
        map.setStartFrame(start);
        map.setEndFrame(end);
        map.setWarpAnchors(anchors);
        const int cut = std::clamp(static_cast<int>(std::lround(
            NoteTimeMap::outputAt(NoteTimeMap::knots(map), boundary))), start + 1, end - 1);
        auto parts = anchorsFor(anchors, static_cast<float>(cut - start) / (end - start));
        (left.*setter)(start, cut, std::move(parts.first));
        (right.*setter)(cut, end, std::move(parts.second));
    };
    left.clearAlignSource();
    right.clearAlignSource();
    if (original.getAlignSourceEnd() - original.getAlignSourceStart() < 2) return;
    splitMap(original.getAlignSourceStart(), original.getAlignSourceEnd(),
             original.getAlignSourceAnchors(), &Note::setAlignSource);
    if (original.getAlignTargetEnd() - original.getAlignTargetStart() >= 2)
        splitMap(original.getAlignTargetStart(), original.getAlignTargetEnd(),
                 original.getAlignTargetAnchors(), &Note::setAlignTarget);
}

/**
 * The two halves of a note cut at an output frame inside it. Each half keeps
 * the source sound, the curves and the timing it already had there, so both
 * play exactly what the whole note played. Pitch centres are not touched.
 */
inline std::pair<Note, Note> cut(const Note& original, int frame)
{
    Note left = original, right = original;
    left.clearTimingPreview();
    right.clearTimingPreview();

    const int start = original.getStartFrame(), end = original.getEndFrame();
    const int srcStart = original.getSrcStartFrame(), srcEnd = original.getSrcEndFrame();
    const int sourceDuration = srcEnd - srcStart;
    const double ratio = static_cast<double>(frame - start) / std::max(1, end - start);
    const int candidate = static_cast<int>(std::lround(
        NoteTimeMap::sourceAt(NoteTimeMap::knots(original), frame)));
    const int srcCut = sourceDuration >= 2
                           ? std::clamp(candidate, srcStart + 1, srcEnd - 1)
                           : std::clamp(candidate, srcStart, std::max(srcStart, srcEnd));

    // Source-length curves use the warp map. Newly drawn curves on a
    // stretched note can instead be stored in output frames.
    const auto split = [&](const std::vector<float>& curve) {
        const int size = static_cast<int>(curve.size());
        const int at = std::clamp(size == sourceDuration
            ? srcCut - srcStart : static_cast<int>(std::lround(ratio * size)), 0, size);
        return std::make_pair(std::vector<float>(curve.begin(), curve.begin() + at),
                              std::vector<float>(curve.begin() + at, curve.end()));
    };
    const auto splitInto = [&](const std::vector<float>& curve, auto setter) {
        if (curve.empty()) return;
        auto parts = split(curve);
        (left.*setter)(std::move(parts.first));
        (right.*setter)(std::move(parts.second));
    };
    splitInto(original.getOriginalDeltaPitch(), &Note::setOriginalDeltaPitch);
    splitInto(original.getDeltaPitch(), &Note::setDeltaPitch);
    splitInto(original.getBakedDeltaPitch(), &Note::setBakedDeltaPitch);
    splitInto(original.getF0Values(), &Note::setF0Values);
    if (original.hasUnisonSource())
    {
        auto source = split(original.getUnisonSourceDelta());
        left.setUnisonSourceDelta(std::move(source.first), original.getUnisonSourceWasBaked());
        right.setUnisonSourceDelta(std::move(source.second), original.getUnisonSourceWasBaked());
        if (original.hasUnisonTarget())
        {
            auto target = split(original.getUnisonTargetDelta());
            left.setUnisonTarget(original.getUnisonTargetMidi(), std::move(target.first),
                                 original.hasLegacyUnisonTarget());
            right.setUnisonTarget(original.getUnisonTargetMidi(), std::move(target.second),
                                  original.hasLegacyUnisonTarget());
        }
    }

    left.setEndFrame(frame);
    left.setSrcEndFrame(srcCut);
    right.setStartFrame(frame);
    right.setSrcStartFrame(srcCut);
    splitTimingMaps(original, left, right);
    return {std::move(left), std::move(right)};
}
} // namespace NoteCut
