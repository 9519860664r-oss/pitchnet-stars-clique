#include "NoteSplitter.h"
#include "../../Utils/NoteAmplitude.h"
#include "../../Utils/NoteCut.h"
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

    auto [firstPart, secondNote] = NoteCut::cut(originalNote, splitFrame);
    *note = std::move(firstPart);

    if (!originalNote.hasOriginalDeltaPitch()) {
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

    // Keep linked centres paired with their baselines. Recentring them on
    // already corrected F0 would turn part of the lead into a manual edit.
    const auto& audioData = project->getAudioData();
    if (!originalNote.hasUnisonSource() && !originalNote.isDoubleLocked()) {
        const auto recenter = [&](Note& part, int start, int end) {
            const float centre = calculatePitchCenter(audioData, start, end, previousPitchCenter);
            rebasePitchDeviation(part, previousPitchCenter - centre);
            // The sung pitch stays where it was: the original centre moves
            // with the shown one, so Restore Pitch still finds it.
            const float shift = previousPitchCenter - originalNote.getOriginalMidiNote();
            part.setMidiNote(centre);
            part.setOriginalMidiNote(std::abs(shift) < 0.0001f ? centre : centre - shift);
            part.setPitchOffset(0.0f);
        };
        recenter(*note, startFrame, splitFrame);
        recenter(secondNote, splitFrame, endFrame);
    }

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
    // How far each half was moved from its sung pitch. The merged note keeps
    // that move; halves moved by different amounts need a curve of their own.
    const float firstShift = firstNote.getAdjustedMidiNote() - firstNote.getOriginalMidiNote();
    const float secondShift = secondNote.getAdjustedMidiNote() - secondNote.getOriginalMidiNote();
    const bool unevenShift = !keepCenter && std::abs(firstShift - secondShift) > 0.001f;
    const float firstShare = static_cast<float>(firstNote.getDurationFrames()) /
                             std::max(1, mergedNote.getDurationFrames());
    const float mergedShift = unevenShift
        ? firstShift * firstShare + secondShift * (1.0f - firstShare) : firstShift;
    const float originalCenter = keepCenter ? firstNote.getOriginalMidiNote()
        : std::abs(mergedShift) < 0.0001f ? mergedPitchCenter : mergedPitchCenter - mergedShift;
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
    if (unevenShift || firstNote.hasBakedDeltaPitch() || secondNote.hasBakedDeltaPitch()) {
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
        mergedNote.setOriginalMidiNote(originalCenter);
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

    // By place, not by start: another note may begin on the same frame.
    *first = mergedNote;
    auto& all = project->getNotes();
    all.erase(all.begin() + (second - all.data()));

    if (undoManager)
        undoManager->addAction(std::make_unique<NoteMergeAction>(
            project, firstNote, secondNote, mergedNote, nullptr));

    if (onNoteSplit)
        onNoteSplit();

    return true;
}
