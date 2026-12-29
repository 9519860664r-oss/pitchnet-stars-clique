#pragma once

#include "UndoableAction.h"
#include "UnisonMidiHistory.h"
#include "PitchToolAction.h"
#include "../Models/Note.h"
#include "../Models/Project.h"
#include <vector>
#include <functional>

/**
 * Generic action for changing a single float property on multiple Notes.
 * Uses a member function pointer to call the appropriate setter.
 */
class MultiNoteFloatPropertyAction : public UndoableAction
{
public:
    using Setter = void (Note::*)(float);

    MultiNoteFloatPropertyAction(Project &project,
                                 const std::vector<Note *> &notes,
                                 const std::vector<float> &oldVals,
                                 const std::vector<float> &newVals,
                                 Setter setter, juce::String actionName,
                                 std::function<void(const std::vector<Note *> &)> onChanged = nullptr)
        : project(project), targets(project, notes), oldVals(oldVals), newVals(newVals),
          setter(setter), actionName(std::move(actionName)),
          onChanged(onChanged) {}

    void undo() override { apply(oldVals); }
    void redo() override { apply(newVals); }

    juce::String getName() const override { return actionName; }
    bool releaseView() override { onChanged = nullptr; return !ownsProjectContext(); }

private:
    void apply(const std::vector<float> &values)
    {
        std::vector<Note *> changed;
        const auto notes = targets.resolve(project);
        for (size_t i = 0; i < notes.size() && i < values.size(); ++i)
            if (notes[i])
            {
                (notes[i]->*setter)(values[i]);
                notes[i]->markDirty();
                changed.push_back(notes[i]);
            }
        if (onChanged && !changed.empty())
            onChanged(changed);
    }

    Project &project;
    UndoNotes targets;
    std::vector<float> oldVals;
    std::vector<float> newVals;
    Setter setter;
    juce::String actionName;
    std::function<void(const std::vector<Note *> &)> onChanged;
};

/**
 * Action for snapping multiple notes to the nearest semitone.
 */
class MultiNoteSnapToSemitoneAction : public UndoableAction
{
public:
    MultiNoteSnapToSemitoneAction(Project &project,
                                  const std::vector<Note *> &notes,
                                  std::vector<float> oldMidis,
                                  std::vector<float> oldOffsets,
                                  std::vector<float> newMidis,
                                  std::function<void(const std::vector<Note *> &)> onNotesChanged = nullptr)
        : project(project), targets(project, notes), history(notes),
          oldMidis(std::move(oldMidis)),
          oldOffsets(std::move(oldOffsets)),
          newMidis(std::move(newMidis)),
          onNotesChanged(onNotesChanged)
    {
        // Made before the notes take their new pitch.
        for (const auto *note : notes)
            oldManuals.push_back(note ? note->getLastNonMacroMidiNote() : 0.0f);
    }

    void undo() override { apply(oldMidis, oldOffsets, &oldManuals); }
    void redo() override { apply(newMidis, std::vector<float>(newMidis.size(), 0.0f)); }

    juce::String getName() const override { return "Snap Notes to Semitone"; }
    bool releaseView() override { onNotesChanged = nullptr; return !ownsProjectContext(); }

private:
    void apply(const std::vector<float> &midis, const std::vector<float> &offsets,
               const std::vector<float> *manuals = nullptr)
    {
        std::vector<Note *> changed;
        const auto notes = targets.resolve(project);
        for (size_t i = 0; i < notes.size(); ++i)
        {
            auto *note = notes[i];
            if (!note)
                continue;
            note->setMidiNote(history.rebase(*note, i, midis[i]));
            if (manuals)
                note->setLastNonMacroMidiNote(history.rebase(*note, i, (*manuals)[i]));
            note->setPitchOffset(offsets[i]);
            note->markDirty();
            note->markSynthDirty();
            changed.push_back(note);
        }
        if (onNotesChanged && !changed.empty())
            onNotesChanged(changed);
    }

    Project &project;
    UndoNotes targets;
    UnisonMidiHistory history;
    std::vector<float> oldMidis;
    std::vector<float> oldOffsets;
    std::vector<float> oldManuals; // what Correct Pitch works from
    std::vector<float> newMidis;
    std::function<void(const std::vector<Note *> &)> onNotesChanged;
};

/**
 * Action for splitting a note into two.
 */
class NoteSplitAction : public UndoableAction
{
public:
    NoteSplitAction(Project *proj, const Note &original, const Note &firstPart, const Note &secondPart,
                    std::function<void()> onChanged = nullptr)
        : project(proj), originalNote(original), firstNote(firstPart), secondNote(secondPart),
          onChanged(onChanged) {}

    void undo() override
    {
        if (!project)
            return;
        auto& notes = project->getNotes();
        auto left = findPart(firstNote), right = findPart(secondNote);
        if (left == notes.end() || right == notes.end() || left == right) return;
        *left = originalNote;
        notes.erase(right);
        if (onChanged)
            onChanged();
    }

    void redo() override
    {
        if (!project)
            return;
        auto original = findPart(originalNote);
        if (original == project->getNotes().end()) return;
        *original = firstNote;
        project->addNote(secondNote);
        if (onChanged)
            onChanged();
    }

    juce::String getName() const override { return "Split Note"; }
    bool releaseView() override { onChanged = nullptr; return !ownsProjectContext(); }
    bool requiresAudioResynthesis() const override { return false; }

private:
    // Automatic timing can move either half without changing its source.
    // Prefer the original playback position and reject ambiguous matches.
    std::vector<Note>::iterator findPart(const Note& saved) const
    {
        auto& notes = project->getNotes();
        auto candidate = notes.end();
        bool ambiguous = false;
        for (auto it = notes.begin(); it != notes.end(); ++it)
        {
            if (it->getSrcStartFrame() != saved.getSrcStartFrame() ||
                it->getSrcEndFrame() != saved.getSrcEndFrame()) continue;
            if (it->getStartFrame() == saved.getStartFrame()) return it;
            if (!it->hasAlignSource() && !saved.hasAlignSource()) continue;
            ambiguous |= candidate != notes.end();
            candidate = it;
        }
        return ambiguous ? notes.end() : candidate;
    }

    Project *project;
    Note originalNote;
    Note firstNote;
    Note secondNote;
    std::function<void()> onChanged;
};

/**
 * Action for merging two adjacent note segments.
 */
class NoteMergeAction : public UndoableAction
{
public:
    NoteMergeAction(Project *proj, const Note &firstPart, const Note &secondPart,
                    const Note &merged, std::function<void()> onChanged = nullptr)
        : split(proj, merged, firstPart, secondPart, std::move(onChanged)) {}

    void undo() override { split.redo(); }
    void redo() override { split.undo(); }

    juce::String getName() const override { return "Merge Notes"; }
    bool releaseView() override { return split.releaseView(); }
    bool requiresAudioResynthesis() const override { return false; }

private:
    NoteSplitAction split;
};
