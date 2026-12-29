#pragma once

#include "UndoableAction.h"
#include "../Models/Note.h"
#include "../Models/Project.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/TransformParams.h"
#include <algorithm>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

// Splitting a note can reallocate the vector. Undoing the split restores
// the slots, but not their addresses. A frame span alone can match two notes.
class PitchUndoTarget
{
public:
    PitchUndoTarget(const Project* project, const Note* note)
    {
        if (!project || !note) return;
        const auto& notes = project->getNotes();
        // Vector elements are in address order. Check membership without
        // subtracting pointers that may belong to different projects.
        const auto it = std::lower_bound(notes.begin(), notes.end(), note,
            [](const Note& candidate, const Note* target) {
                return std::less<const Note*>{}(&candidate, target);
            });
        if (it == notes.end() || &*it != note) return;
        index = static_cast<size_t>(it - notes.begin());
        sourceStart = it->getSrcStartFrame();
        sourceEnd = it->getSrcEndFrame();
        if (it->hasAlignSource())
            alignedSpan = {it->getAlignSourceStart(), it->getAlignSourceEnd()};
        ownSpan = beforeAlignment(*it);
    }

    Note* resolve(Project& project) const
    {
        auto* note = resolveSource(project);
        if (note && note->hasAlignSource() &&
            alignedSpan == std::make_pair(note->getAlignSourceStart(), note->getAlignSourceEnd()))
            return note;
        return note && beforeAlignment(*note) == ownSpan ? note : nullptr;
    }

    // A timing edit deliberately changes the note's own span. Its source
    // range and slot must still match after a split has been undone.
    Note* resolveSource(Project& project) const
    {
        auto& notes = project.getNotes();
        if (index >= notes.size()) return nullptr;
        auto& note = notes[index];
        if (note.getSrcStartFrame() != sourceStart || note.getSrcEndFrame() != sourceEnd)
            return nullptr;
        return &note;
    }

private:
    // A lead can change a double's output position without an undo action
    // on that double. Remove only the automatic shift, retaining any manual
    // retiming that was already there when following began.
    static std::pair<int, int> beforeAlignment(const Note& note)
    {
        if (note.hasAlignSource() && note.hasAlignTarget())
            return {note.getAlignSourceStart() + (note.getStartFrame() - note.getAlignTargetStart()),
                    note.getAlignSourceEnd() + (note.getEndFrame() - note.getAlignTargetEnd())};
        return note.hasAlignSource()
            ? std::make_pair(note.getAlignSourceStart(), note.getAlignSourceEnd())
            : std::make_pair(note.getStartFrame(), note.getEndFrame());
    }

    size_t index = std::numeric_limits<size_t>::max();
    int sourceStart = 0, sourceEnd = 0;
    std::pair<int, int> ownSpan;
    std::pair<int, int> alignedSpan{-1, -1};
};

/** The notes of an undo step. History keeps their slots and source ranges,
    never addresses: a split, paste or new take moves every note. */
class UndoNotes
{
public:
    UndoNotes(const Project& project, const std::vector<Note*>& notes)
    {
        targets.reserve(notes.size());
        for (const auto* note : notes)
            targets.emplace_back(&project, note);
    }

    /** In the original order; null where the note no longer exists. */
    std::vector<Note*> resolve(Project& project) const
    {
        std::vector<Note*> notes;
        notes.reserve(targets.size());
        for (const auto& target : targets)
            notes.push_back(target.resolveSource(project));
        return notes;
    }

private:
    std::vector<PitchUndoTarget> targets;
};

// Align to Reference has a pitch undo step separate from its timing step.
// Restore the local deviation around the current lead, even if it has moved
// or the note vector was reallocated since the popup was accepted.
class ReferencePitchAction final : public UndoableAction
{
public:
    explicit ReferencePitchAction(Project& owner) : project(owner) {}

    void add(const Note& note, float pitch)
    {
        if (std::abs(pitch - note.getMidiNote()) > 1.0e-4f)
            changes.push_back({{&project, &note}, note.getMidiNote(), pitch,
                               note.getUnisonTargetMidi(), note.getLastNonMacroMidiNote()});
    }

    bool empty() const { return changes.empty(); }
    void undo() override { apply(false); }
    void redo() override { apply(true); }
    juce::String getName() const override { return "Align Pitch to Reference"; }

private:
    struct Change
    {
        PitchUndoTarget target;
        float before, after, automatic, lastManual;
    };

    void apply(bool redo)
    {
        int first = std::numeric_limits<int>::max(), last = -1;
        for (const auto& change : changes)
        {
            auto* note = change.target.resolve(project);
            if (!note) continue;
            note->setMidiNote(note->rebaseUnisonMidi(redo ? change.after : change.before, change.automatic));
            if (!redo && change.lastManual != change.before)
                note->setLastNonMacroMidiNote(change.lastManual);
            note->markDirty();
            note->markSynthDirty();
            first = std::min(first, note->getStartFrame());
            last = std::max(last, note->getEndFrame());
        }
        if (last < first) return;
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        project.markNoteEditDirtyRange(first, last);
        project.setModified(true);
    }

    Project& project;
    std::vector<Change> changes;
};

// With both edge scales at 100%, moving a diamond or changing its fade only
// configures the next slope edit. Keep the waveform and pending renders intact.
class EdgeLayoutAction final : public UndoableAction
{
public:
    EdgeLayoutAction(Project& project, const Note& note, EdgePitch before, EdgePitch after,
                     std::function<void()> changed)
        : project(project), target(&project, &note),
          before(before), after(after), changed(std::move(changed))
    {
    }

    void undo() override { apply(before); }
    void redo() override { apply(after); }
    bool requiresAudioResynthesis() const override { return false; }
    juce::String getName() const override { return "Adjust Pitch Boundaries"; }
    bool releaseView() override { changed = nullptr; return !ownsProjectContext(); }

private:
    void apply(const EdgePitch& edge)
    {
        auto* note = target.resolve(project);
        if (!note) return;
        note->setEdgePitch(edge);
        project.setModified(true);
        if (changed) changed();
    }

    Project& project;
    PitchUndoTarget target;
    EdgePitch before, after;
    std::function<void()> changed;
};

/**
 * Undo action for pitch tool operations (tilt, modulation, smooth).
 * Stores transformation parameters, not full pitch curves.
 */
class PitchToolAction : public UndoableAction
{
public:
    PitchToolAction(
        Project *project,
        const std::vector<Note *> &affectedNotes,
        const std::vector<TransformParams> &oldParams,
        const std::vector<TransformParams> &newParams,
        std::function<void(int, int)> onRangeChanged = nullptr)
        : project(project),
          oldParams(oldParams),
          newParams(newParams),
          onRangeChanged(std::move(onRangeChanged))
    {
        targets.reserve(affectedNotes.size());
        for (const auto* note : affectedNotes)
            targets.emplace_back(project, note);
    }

    void undo() override
    {
        applyParams(oldParams);
    }

    void redo() override
    {
        applyParams(newParams);
    }

    juce::String getName() const override { return "Apply Pitch Tool"; }
    bool releaseView() override { onRangeChanged = nullptr; return !ownsProjectContext(); }

private:
    void applyParams(const std::vector<TransformParams> &params)
    {
        if (!project) return;
        int minFrame = std::numeric_limits<int>::max();
        int maxFrame = std::numeric_limits<int>::min();
        for (size_t i = 0; i < targets.size() && i < params.size(); ++i)
        {
            auto* note = targets[i].resolve(*project);
            if (!note) continue;
            params[i].applyToNote(*note);
            note->markDirty();
            note->markSynthDirty();
            minFrame = std::min(minFrame, note->getStartFrame());
            maxFrame = std::max(maxFrame, note->getEndFrame());
        }

        if (minFrame > maxFrame) return;
        PitchCurveProcessor::rebuildBaseFromNotes(*project);
        project->markNoteEditDirtyRange(minFrame, maxFrame);
        if (onRangeChanged) onRangeChanged(minFrame, maxFrame);
    }

    Project *project;
    std::vector<PitchUndoTarget> targets;
    std::vector<TransformParams> oldParams;
    std::vector<TransformParams> newParams;
    std::function<void(int, int)> onRangeChanged;
};
