#pragma once

#include "UndoableAction.h"
#include "F0FrameEdit.h"
#include "UnisonMidiHistory.h"
#include "PitchToolAction.h"
#include "../Models/Note.h"
#include <vector>
#include <functional>

// A split may reallocate every note. Keep only the source identity and
// automatic centre in history. A lead may have retimed the note separately.
class PitchDragTarget
{
public:
    PitchDragTarget(Project& project, const Note* note)
        : target(&project, note), aligned(note && note->hasAlignSource()),
          automatic(note ? note->getUnisonTargetMidi() : -10000.0f) {}

    Note* resolve(Project& project) const
    {
        if (auto* note = target.resolve(project)) return note;
        auto* note = target.resolveSource(project);
        return note && (aligned || note->hasAlignSource()) ? note : nullptr;
    }

    float rebase(const Note& note, float pitch) const { return note.rebaseUnisonMidi(pitch, automatic); }

    void apply(Note& note, float pitch) const
    {
        note.setMidiNote(rebase(note, pitch));
        note.markDirty();
        note.markSynthDirty();
    }

private:
    PitchUndoTarget target;
    bool aligned;
    float automatic;
};

/** Action for dragging a note to change pitch. */
class NotePitchDragAction : public UndoableAction
{
public:
    NotePitchDragAction(Project& project, Note *note,
                        float oldMidi, float newMidi,
                        std::vector<F0FrameEdit> f0Edits,
                        float oldManual,
                        std::function<void(Note *)> onNoteChanged = nullptr)
        : project(project), target(project, note), oldMidi(oldMidi), newMidi(newMidi), oldManual(oldManual),
          f0Edits(std::move(f0Edits)), onNoteChanged(onNoteChanged) {}

    void undo() override { apply(false); }
    void redo() override { apply(true); }
    juce::String getName() const override { return "Drag Note Pitch"; }
    bool releaseView() override { onNoteChanged = nullptr; return !ownsProjectContext(); }

private:
    void apply(bool redo)
    {
        auto* note = target.resolve(project);
        if (!note) return;
        target.apply(*note, redo ? newMidi : oldMidi);
        if (!redo) note->setLastNonMacroMidiNote(target.rebase(*note, oldManual));
        auto& f0 = project.getAudioData().f0;
        for (const auto& e : f0Edits)
            if (e.idx >= 0 && e.idx < static_cast<int>(f0.size()))
                f0[static_cast<size_t>(e.idx)] = redo ? e.newF0 : e.oldF0;
        if (onNoteChanged) onNoteChanged(note);
    }

    Project& project;
    PitchDragTarget target;
    float oldMidi;
    float newMidi;
    float oldManual; // what Correct Pitch works from
    std::vector<F0FrameEdit> f0Edits;
    std::function<void(Note *)> onNoteChanged;
};

/**
 * Action for dragging multiple notes to change pitch.
 */
class MultiNotePitchDragAction : public UndoableAction
{
public:
    MultiNotePitchDragAction(Project& project, const std::vector<Note *>& notes,
                             std::vector<float> oldMidis, float pitchDelta,
                             std::vector<F0FrameEdit> f0Edits,
                             std::vector<float> oldManuals,
                             std::function<void(const std::vector<Note *> &)> onNotesChanged = nullptr)
        : project(project), oldMidis(std::move(oldMidis)), oldManuals(std::move(oldManuals)), pitchDelta(pitchDelta),
          f0Edits(std::move(f0Edits)), onNotesChanged(onNotesChanged)
    {
        targets.reserve(notes.size());
        for (const auto* note : notes) targets.emplace_back(project, note);
    }

    void undo() override { apply(false); }
    void redo() override { apply(true); }
    juce::String getName() const override { return "Drag Multiple Notes"; }
    bool releaseView() override { onNotesChanged = nullptr; return !ownsProjectContext(); }

private:
    void apply(bool redo)
    {
        if (targets.empty() || targets.size() != oldMidis.size()) return;
        // The shared F0 patch belongs to the full selection. Validate every
        // target before applying any part of the edit.
        std::vector<Note*> notes;
        notes.reserve(targets.size());
        for (const auto& target : targets)
        {
            auto* note = target.resolve(project);
            if (!note) return;
            notes.push_back(note);
        }
        for (size_t i = 0; i < notes.size(); ++i)
        {
            targets[i].apply(*notes[i], oldMidis[i] + (redo ? pitchDelta : 0.0f));
            if (!redo && i < oldManuals.size())
                notes[i]->setLastNonMacroMidiNote(targets[i].rebase(*notes[i], oldManuals[i]));
        }
        auto& f0 = project.getAudioData().f0;
        for (const auto& e : f0Edits)
            if (e.idx >= 0 && e.idx < static_cast<int>(f0.size()))
                f0[static_cast<size_t>(e.idx)] = redo ? e.newF0 : e.oldF0;
        if (onNotesChanged)
            onNotesChanged(notes);
    }

    Project& project;
    std::vector<PitchDragTarget> targets;
    std::vector<float> oldMidis, oldManuals;
    float pitchDelta;
    std::vector<F0FrameEdit> f0Edits;
    std::function<void(const std::vector<Note *> &)> onNotesChanged;
};

/**
 * Action for nudging selected notes by keyboard (up/down, octave).
 */
class MultiNoteMidiNudgeAction : public UndoableAction
{
public:
    MultiNoteMidiNudgeAction(Project& owner, const std::vector<Note*>& notes,
                             std::vector<float> before, std::vector<float> after,
                             std::function<void(const std::vector<Note*>&)> changed = {},
                             std::function<bool()> valid = {})
        : project(&owner), isValid(std::move(valid)), oldMidis(std::move(before)),
          newMidis(std::move(after)), onNotesChanged(std::move(changed))
    {
        for (const auto* note : notes) {
            targets.emplace_back(owner, note);
            oldManualCenters.push_back(note ? note->getLastNonMacroMidiNote() : 0.0f);
        }
    }

    void undo() override { apply(false); }
    void redo() override { apply(true); }
    juce::String getName() const override { return "Nudge Note Pitch"; }
    bool releaseView() override { onNotesChanged = nullptr; return !ownsProjectContext(); }
    bool valid() const { return !isValid || isValid(); }

    bool apply(bool forward)
    {
        const auto& values = forward ? newMidis : oldMidis;
        if (!valid() || targets.size() != values.size()) return false;
        std::vector<Note*> notes;
        for (const auto& target : targets)
        {
            auto* note = target.resolve(*project);
            if (!note) return false;
            notes.push_back(note);
        }
        for (size_t i = 0; i < notes.size(); ++i) {
            auto& note = *notes[i];
            targets[i].apply(note, values[i]);
            // Pitch Center may have moved the displayed MIDI without changing
            // the singer's manual baseline. Undo must restore both values.
            if (!forward)
                note.setLastNonMacroMidiNote(targets[i].rebase(note, oldManualCenters[i]));
            project->markNoteEditDirtyRange(note.getStartFrame(), note.getEndFrame());
        }
        project->setModified(true);
        if (onNotesChanged) onNotesChanged(notes);
        return true;
    }

private:
    Project* project;
    std::function<bool()> isValid;
    std::vector<PitchDragTarget> targets;
    std::vector<float> oldMidis, newMidis, oldManualCenters;
    std::function<void(const std::vector<Note *> &)> onNotesChanged;
};

/**
 * Undoable pitch macro, including note centers and drift scales. This
 * preserves the per-project Pitch Center setting shown by the dialog.
 */
class PitchCenterCorrectionAction : public UndoableAction
{
public:
    using ChangeCallback = std::function<void(float, const std::vector<Note *> &)>;

    PitchCenterCorrectionAction(std::vector<Note *> notes,
                                std::vector<float> oldMidis,
                                std::vector<float> newMidis,
                                std::vector<float> oldDrifts,
                                std::vector<float> newDrifts,
                                float oldPitchCenter,
                                float newPitchCenter,
                                ChangeCallback onChanged = nullptr)
        : notes(std::move(notes)), oldMidis(std::move(oldMidis)),
          newMidis(std::move(newMidis)), oldDrifts(std::move(oldDrifts)),
          newDrifts(std::move(newDrifts)), oldPitchCenter(oldPitchCenter),
          newPitchCenter(newPitchCenter), onChanged(std::move(onChanged)) {}

    void undo() override { apply(oldMidis, oldDrifts, oldPitchCenter); }
    void redo() override { apply(newMidis, newDrifts, newPitchCenter); }
    juce::String getName() const override { return "Pitch Macro"; }
    bool releaseView() override { onChanged = nullptr; return !ownsProjectContext(); }

private:
    void apply(const std::vector<float> &midis, const std::vector<float> &drifts, float pitchCenter)
    {
        for (size_t i = 0; i < notes.size() && i < midis.size(); ++i)
        {
            if (!notes[i]) continue;
            notes[i]->setMidiNoteFromPitchCorrection(midis[i]);
            notes[i]->setPitchDrift(drifts[i]);
            notes[i]->markDirty();
            notes[i]->markSynthDirty();
        }
        if (onChanged) onChanged(pitchCenter, notes);
    }

    std::vector<Note *> notes;
    std::vector<float> oldMidis, newMidis;
    std::vector<float> oldDrifts, newDrifts;
    float oldPitchCenter = 0.0f, newPitchCenter = 0.0f;
    ChangeCallback onChanged;
};
