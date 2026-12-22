#include "NoteSplitter.h"
#include "../../Utils/NoteAmplitude.h"
#include "../../Utils/Constants.h"
#include "../../Utils/NoteTimeMap.h"
#include <algorithm>
#include <cmath>

namespace
{
float calculatePitchCenter(const AudioData& audioData, int startFrame,
                           int endFrame, float fallback)
{
    const int f0Size = static_cast<int>(audioData.f0.size());
    const int start = std::clamp(startFrame, 0, f0Size);
    const int end = std::clamp(endFrame, start, f0Size);

    double midiSum = 0.0;
    int voicedCount = 0;
    for (int frame = start; frame < end; ++frame) {
        const bool voiced = audioData.voicedMask.empty() ||
                            (frame < static_cast<int>(audioData.voicedMask.size()) &&
                             audioData.voicedMask[static_cast<size_t>(frame)]);
        const float f0 = audioData.f0[static_cast<size_t>(frame)];
        if (voiced && f0 > 0.0f && std::isfinite(f0)) {
            midiSum += freqToMidi(f0);
            ++voicedCount;
        }
    }

    return voicedCount > 0
               ? static_cast<float>(midiSum / voicedCount)
               : fallback;
}

void rebasePitchDeviation(Note& note, float amount)
{
    if (std::abs(amount) < 0.0001f)
        return;

    if (note.hasOriginalDeltaPitch()) {
        auto delta = note.getOriginalDeltaPitch();
        for (auto& value : delta)
            value += amount;
        note.setOriginalDeltaPitch(std::move(delta));
    }

    if (note.hasDeltaPitch()) {
        auto delta = note.getDeltaPitch();
        for (auto& value : delta)
            value += amount;
        note.setDeltaPitch(std::move(delta));
    }

    if (note.hasBakedDeltaPitch()) {
        auto delta = note.getBakedDeltaPitch();
        for (auto& value : delta)
            value += amount;
        note.setBakedDeltaPitch(std::move(delta));
    }
}

// A cut has one source position but may have different playback positions
// in the recording, the last automatic alignment and the hand-edited take.
// Split each timing map at the same source sample, normalising its anchors
// to the two new spans.
void splitTimingMaps(const Note& original, Note& left, Note& right)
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

void joinTimingMaps(const Note& left, const Note& right, Note& joined)
{
    if (joined.getSrcDurationFrames() <= 0) return;
    const float source = static_cast<float>(left.getSrcDurationFrames()) / joined.getSrcDurationFrames();
    const auto combine = [source](const std::vector<Note::WarpAnchor>& a,
                                  const std::vector<Note::WarpAnchor>& b,
                                  int start, int split, int end) {
        std::vector<Note::WarpAnchor> result;
        if (split <= start || split >= end) return result;
        const float output = static_cast<float>(split - start) / (end - start);
        for (const auto& point : a)
            result.push_back({source * point.src, output * point.dst});
        if (!a.empty() || !b.empty() || source != output)
            result.push_back({source, output});
        for (const auto& point : b)
            result.push_back({source + (1.0f - source) * point.src,
                              output + (1.0f - output) * point.dst});
        return result;
    };
    joined.setWarpAnchors(combine(left.getWarpAnchors(), right.getWarpAnchors(),
                                  left.getStartFrame(), left.getEndFrame(), right.getEndFrame()));
    joined.clearAlignSource();
    if (!left.hasAlignSource() || !right.hasAlignSource()) return;
    joined.setAlignSource(left.getAlignSourceStart(), right.getAlignSourceEnd(),
        combine(left.getAlignSourceAnchors(), right.getAlignSourceAnchors(),
                left.getAlignSourceStart(), left.getAlignSourceEnd(), right.getAlignSourceEnd()));
    if (left.hasAlignTarget() && right.hasAlignTarget())
        joined.setAlignTarget(left.getAlignTargetStart(), right.getAlignTargetEnd(),
            combine(left.getAlignTargetAnchors(), right.getAlignTargetAnchors(),
                    left.getAlignTargetStart(), left.getAlignTargetEnd(), right.getAlignTargetEnd()));
}
}

Note* NoteSplitter::findNoteAt(float x, float y) {
    if (!project || !coordMapper)
        return nullptr;

    float pixelsPerSecond = coordMapper->getPixelsPerSecond();
    float pixelsPerSemitone = coordMapper->getPixelsPerSemitone();

    for (auto& note : project->getNotes()) {
        if (note.isRest())
            continue;

        float noteX = framesToSeconds(note.getStartFrame()) * pixelsPerSecond;
        float noteW = framesToSeconds(note.getDurationFrames()) * pixelsPerSecond;
        float noteY = coordMapper->midiToY(note.getAdjustedMidiNote());
        float noteH = pixelsPerSemitone;

        if (x >= noteX && x < noteX + noteW && y >= noteY && y < noteY + noteH) {
            return &note;
        }
    }

    return nullptr;
}

bool NoteSplitter::splitNoteAtFrame(Note* note, int splitFrame) {
    if (!note || !project)
        return false;

    int startFrame = note->getStartFrame();
    int endFrame = note->getEndFrame();
    const float previousPitchCenter = note->getAdjustedMidiNote();

    // Keep at least one analysis frame on each side of the split.
    if (splitFrame <= startFrame || splitFrame >= endFrame)
        return false;

    // Store original note data for undo
    Note originalNote = *note;

    // Create the second note (right part)
    Note secondNote = originalNote;
    secondNote.clearTimingPreview();
    secondNote.setStartFrame(splitFrame);
    secondNote.setEndFrame(endFrame);
    const int srcStartFrame = note->getSrcStartFrame();
    const int srcEndFrame = note->getSrcEndFrame();
    const double splitRatio = static_cast<double>(splitFrame - startFrame) /
                              static_cast<double>(endFrame - startFrame);
    const int sourceDuration = srcEndFrame - srcStartFrame;
    const int sourceSplitCandidate = static_cast<int>(std::lround(
        NoteTimeMap::sourceAt(NoteTimeMap::knots(originalNote), splitFrame)));
    const int srcSplitFrame = sourceDuration >= 2
                                  ? std::clamp(sourceSplitCandidate,
                                               srcStartFrame + 1,
                                               srcEndFrame - 1)
                                  : std::clamp(sourceSplitCandidate,
                                               srcStartFrame, srcEndFrame);
    secondNote.setSrcStartFrame(srcSplitFrame);
    secondNote.setSrcEndFrame(srcEndFrame);

    // Source-length curves use the warp map. Newly drawn curves on a
    // stretched note can instead be stored in output frames.
    const auto splitCurve = [&](const std::vector<float>& curve) {
        const auto cut = static_cast<int>(curve.size()) == sourceDuration
            ? srcSplitFrame - srcStartFrame : static_cast<int>(std::lround(splitRatio * curve.size()));
        return std::make_pair(std::vector<float>(curve.begin(), curve.begin() + cut),
                              std::vector<float>(curve.begin() + cut, curve.end()));
    };

    // Split originalDeltaPitch if available.
    if (note->hasOriginalDeltaPitch()) {
        auto [leftDelta, rightDelta] = splitCurve(originalNote.getOriginalDeltaPitch());
        note->setOriginalDeltaPitch(std::move(leftDelta));
        secondNote.setOriginalDeltaPitch(std::move(rightDelta));
    } else {
        // Fallback: extract from global deltaPitch if originalDeltaPitch is missing
        auto& audioData = project->getAudioData();
        const int totalFrames = static_cast<int>(audioData.deltaPitch.size());
        if (totalFrames > 0) {
            int leftLen = splitFrame - startFrame;
            int rightLen = endFrame - splitFrame;
            if (leftLen > 0) {
                std::vector<float> leftDelta(static_cast<size_t>(leftLen));
                for (int i = 0; i < leftLen; ++i) {
                    int gIdx = startFrame + i;
                    if (gIdx >= 0 && gIdx < totalFrames)
                        leftDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(gIdx)];
                }
                note->setOriginalDeltaPitch(std::move(leftDelta));
            }
            if (rightLen > 0) {
                std::vector<float> rightDelta(static_cast<size_t>(rightLen));
                for (int i = 0; i < rightLen; ++i) {
                    int gIdx = splitFrame + i;
                    if (gIdx >= 0 && gIdx < totalFrames)
                        rightDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(gIdx)];
                }
                secondNote.setOriginalDeltaPitch(std::move(rightDelta));
            }
        }
    }

    // Keep per-note pitch data aligned with the new frame ranges.
    if (note->hasDeltaPitch()) {
        auto [leftDelta, rightDelta] = splitCurve(originalNote.getDeltaPitch());
        note->setDeltaPitch(std::move(leftDelta));
        secondNote.setDeltaPitch(std::move(rightDelta));
    }

    if (note->hasBakedDeltaPitch()) {
        auto [leftDelta, rightDelta] = splitCurve(originalNote.getBakedDeltaPitch());
        note->setBakedDeltaPitch(std::move(leftDelta));
        secondNote.setBakedDeltaPitch(std::move(rightDelta));
    }

    const auto& f0Values = note->getF0Values();
    if (!f0Values.empty()) {
        auto [leftF0, rightF0] = splitCurve(f0Values);
        note->setF0Values(std::move(leftF0));
        secondNote.setF0Values(std::move(rightF0));
    }

    // Keep linked centres paired with their baselines. Recentring them on
    // already corrected F0 would turn part of the lead into a manual edit.
    const auto& audioData = project->getAudioData();
    if (originalNote.hasUnisonSource()) {
        auto [left, right] = splitCurve(originalNote.getUnisonSourceDelta());
        note->setUnisonSourceDelta(std::move(left), originalNote.getUnisonSourceWasBaked());
        secondNote.setUnisonSourceDelta(std::move(right), originalNote.getUnisonSourceWasBaked());
        if (originalNote.hasUnisonTarget()) {
            auto [leftTarget, rightTarget] = splitCurve(originalNote.getUnisonTargetDelta());
            note->setUnisonTarget(originalNote.getUnisonTargetMidi(), std::move(leftTarget),
                                  originalNote.hasLegacyUnisonTarget());
            secondNote.setUnisonTarget(originalNote.getUnisonTargetMidi(), std::move(rightTarget),
                                       originalNote.hasLegacyUnisonTarget());
        }
    } else if (!originalNote.isDoubleLocked()) {
        const auto recenter = [&](Note& part, int start, int end) {
            const float centre = calculatePitchCenter(audioData, start, end, previousPitchCenter);
            rebasePitchDeviation(part, previousPitchCenter - centre);
            part.setMidiNote(centre);
            part.setOriginalMidiNote(centre);
            part.setPitchOffset(0.0f);
        };
        recenter(*note, startFrame, splitFrame);
        recenter(secondNote, splitFrame, endFrame);
    }

    // Modify the first note (left part)
    note->setEndFrame(splitFrame);
    note->setSrcEndFrame(srcSplitFrame);
    splitTimingMaps(originalNote, *note, secondNote);

    NoteAmplitude::update(*note, audioData);
    NoteAmplitude::update(secondNote, audioData);

    // Splitting is a structural edit, so both segments inherit the source
    // note's processing state rather than treating the new tail as clean.
    const bool sourceIsDirty = originalNote.isDirty();
    const bool sourceIsSynthDirty = originalNote.isSynthDirty();
    const bool sourceHasRenderedEdit = originalNote.hasRenderedEdit();
    note->setDirty(sourceIsDirty);
    note->setSynthDirty(sourceIsSynthDirty);
    note->setRenderedEdit(sourceHasRenderedEdit);
    secondNote.setDirty(sourceIsDirty);
    secondNote.setSynthDirty(sourceIsSynthDirty);
    secondNote.setRenderedEdit(sourceHasRenderedEdit);

    // Save first note BEFORE addNote (addNote may invalidate note pointer due to vector reallocation)
    Note firstNote = *note;

    // Add the second note to project
    project->addNote(secondNote);

    // Create undo action - don't pass callback to avoid lifetime issues
    // UI refresh is handled by UndoManager's onUndoRedo callback
    if (undoManager) {
        auto action = std::make_unique<NoteSplitAction>(
            project, originalNote, firstNote, secondNote, nullptr);
        undoManager->addAction(std::move(action));
    }

    if (onNoteSplit)
        onNoteSplit();

    return true;
}

bool NoteSplitter::splitNoteAtX(Note* note, float x) {
    if (!note || !coordMapper)
        return false;

    // Convert X coordinate to frame
    float pixelsPerSecond = coordMapper->getPixelsPerSecond();
    double time = x / pixelsPerSecond;
    int frame = static_cast<int>(time * SAMPLE_RATE / HOP_SIZE);

    return splitNoteAtFrame(note, frame);
}

std::pair<Note*, Note*> NoteSplitter::findMergeableNotesAt(float x, float y)
{
    if (!project || !coordMapper)
        return {};

    const auto &chunkRanges = project->getAudioData().segmentChunkRanges;
    const auto getRegionIndex = [&chunkRanges](const Note &note)
    {
        if (chunkRanges.empty())
            return 0;

        const int midpoint = note.getSrcStartFrame() +
                             std::max(0, note.getSrcDurationFrames()) / 2;
        for (size_t i = 0; i < chunkRanges.size(); ++i)
            if (midpoint >= chunkRanges[i].first && midpoint < chunkRanges[i].second)
                return static_cast<int>(i);
        return -1;
    };

    auto &notes = project->getNotes();
    const float pixelsPerSecond = coordMapper->getPixelsPerSecond();
    const float pixelsPerSemitone = coordMapper->getPixelsPerSemitone();
    constexpr float boundaryHitPadding = 5.0f;

    for (size_t i = 0; i < notes.size(); ++i)
    {
        auto &left = notes[i];
        if (left.isRest())
            continue;

        for (size_t j = i + 1; j < notes.size(); ++j)
        {
            auto &right = notes[j];
            if (right.isRest())
                continue;

            // Only expose merge on a true split: the output and source frame
            // ranges must remain continuous across the boundary.
            if (left.getEndFrame() != right.getStartFrame() ||
                left.getSrcEndFrame() != right.getSrcStartFrame() ||
                getRegionIndex(left) < 0 || getRegionIndex(left) != getRegionIndex(right))
                break;

            const float boundaryX = 0.5f * framesToSeconds(
                left.getEndFrame() + right.getStartFrame()) * pixelsPerSecond;
            const float lineTop = std::min(
                coordMapper->midiToY(left.getAdjustedMidiNote()),
                coordMapper->midiToY(right.getAdjustedMidiNote()));
            const float lineBottom = std::max(
                coordMapper->midiToY(left.getAdjustedMidiNote()),
                coordMapper->midiToY(right.getAdjustedMidiNote())) + pixelsPerSemitone;

            if (std::abs(x - boundaryX) <= boundaryHitPadding &&
                y >= lineTop && y <= lineBottom)
                return {&left, &right};

            break;
        }
    }

    return {};
}

bool NoteSplitter::mergeNotes(Note *first, Note *second)
{
    if (!project || !first || !second || first->isRest() || second->isRest() ||
        first->getEndFrame() != second->getStartFrame() ||
        first->getSrcEndFrame() != second->getSrcStartFrame())
        return false;

    const Note firstNote = *first;
    const Note secondNote = *second;
    Note mergedNote = firstNote;
    mergedNote.setEndFrame(secondNote.getEndFrame());
    mergedNote.setSrcEndFrame(secondNote.getSrcEndFrame());
    mergedNote.setDoubleLocked(firstNote.isDoubleLocked() || secondNote.isDoubleLocked());
    joinTimingMaps(firstNote, secondNote, mergedNote);

    NoteAmplitude::update(mergedNote, project->getAudioData());

    auto append = [](auto left, const auto &right)
    {
        left.insert(left.end(), right.begin(), right.end());
        return left;
    };
    mergedNote.setF0Values(append(firstNote.getF0Values(), secondNote.getF0Values()));

    // Restore a single pitch center over the merged duration. Each half may
    // have been rebased when it was split, so convert its deviations through
    // the current absolute pitch before expressing them around the new center.
    const bool linked = firstNote.hasUnisonSource() && secondNote.hasUnisonSource();
    const bool keepCenter = linked || mergedNote.isDoubleLocked();
    const float mergedPitchCenter = keepCenter ? firstNote.getAdjustedMidiNote() : calculatePitchCenter(
        project->getAudioData(), mergedNote.getStartFrame(), mergedNote.getEndFrame(),
        firstNote.getAdjustedMidiNote());
    const float originalCenter = keepCenter ? firstNote.getOriginalMidiNote() : mergedPitchCenter;
    const auto mergeDeviation = [](float center,
                                  const std::vector<float> &firstValues,
                                  float firstCenter,
                                  const std::vector<float> &secondValues,
                                  float secondCenter)
    {
        std::vector<float> values;
        values.reserve(firstValues.size() + secondValues.size());
        for (const auto value : firstValues)
            values.push_back(value + (firstCenter - center));
        for (const auto value : secondValues)
            values.push_back(value + (secondCenter - center));
        return values;
    };
    mergedNote.setOriginalDeltaPitch(mergeDeviation(originalCenter,
        firstNote.getOriginalDeltaPitch(), firstNote.getOriginalMidiNote(),
        secondNote.getOriginalDeltaPitch(), secondNote.getOriginalMidiNote()));
    mergedNote.setDeltaPitch(mergeDeviation(mergedPitchCenter,
        firstNote.getDeltaPitch(), firstNote.getAdjustedMidiNote(),
        secondNote.getDeltaPitch(), secondNote.getAdjustedMidiNote()));
    if (firstNote.hasBakedDeltaPitch() || secondNote.hasBakedDeltaPitch()) {
        const auto& firstActive = firstNote.hasBakedDeltaPitch()
                                      ? firstNote.getBakedDeltaPitch()
                                      : firstNote.getOriginalDeltaPitch();
        const auto& secondActive = secondNote.hasBakedDeltaPitch()
                                       ? secondNote.getBakedDeltaPitch()
                                       : secondNote.getOriginalDeltaPitch();
        mergedNote.setBakedDeltaPitch(mergeDeviation(mergedPitchCenter,
            firstActive, firstNote.getAdjustedMidiNote(),
            secondActive, secondNote.getAdjustedMidiNote()));
    }
    if (linked) {
        mergedNote.setUnisonSourceDelta(mergeDeviation(firstNote.getUnisonSourceMidi(),
            firstNote.getUnisonSourceDelta(), firstNote.getUnisonSourceMidi(),
            secondNote.getUnisonSourceDelta(), secondNote.getUnisonSourceMidi()),
            firstNote.getUnisonSourceWasBaked() || secondNote.getUnisonSourceWasBaked());
        if (firstNote.hasUnisonTarget() && secondNote.hasUnisonTarget())
            mergedNote.setUnisonTarget(firstNote.getUnisonTargetMidi(),
                mergeDeviation(firstNote.getUnisonTargetMidi(),
                    firstNote.getUnisonTargetDelta(), firstNote.getUnisonTargetMidi(),
                    secondNote.getUnisonTargetDelta(), secondNote.getUnisonTargetMidi()),
                firstNote.hasLegacyUnisonTarget() && secondNote.hasLegacyUnisonTarget());
    } else {
        // A partial reference cannot describe a merged note. A future pass
        // can match its complete contour again.
        mergedNote.clearUnisonSource();
    }
    if (!keepCenter) {
        mergedNote.setMidiNote(mergedPitchCenter);
        mergedNote.setOriginalMidiNote(mergedPitchCenter);
        mergedNote.setPitchOffset(0.0f);
    }
    const bool isDirty = firstNote.isDirty() || secondNote.isDirty();
    const bool isSynthDirty = firstNote.isSynthDirty() || secondNote.isSynthDirty();
    mergedNote.setDirty(isDirty);
    mergedNote.setRenderedEdit(firstNote.hasRenderedEdit() ||
                               secondNote.hasRenderedEdit());
    if (isSynthDirty)
        mergedNote.markSynthDirty();
    else
        mergedNote.setSynthDirty(false);

    *first = mergedNote;
    project->removeNoteByStartFrame(secondNote.getStartFrame());

    if (undoManager)
        undoManager->addAction(std::make_unique<NoteMergeAction>(
            project, firstNote, secondNote, mergedNote, nullptr));

    if (onNoteSplit)
        onNoteSplit();

    return true;
}
