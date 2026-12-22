#pragma once

#include "PitchToolAction.h"
#include "../Models/Note.h"
#include "../Models/Project.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/DoubleTuning.h"
#include "../Utils/TransformParams.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

struct PitchDrawingNoteState
{
    Note* note = nullptr;
    TransformParams params;
    std::vector<float> bakedDeltaPitch;
    float lastNonMacroMidiNote = params.midiNote;
};

/**
 * Commits an anchor-curve preview into each note's editable baked contour and
 * resets its pitch-tool transforms. The immutable analysis contour is never
 * changed; the previous baked contour and transforms are restored by undo/redo.
 */
class PitchDrawingAction final : public UndoableAction
{
public:
    PitchDrawingAction(Project* projectToEdit,
                      std::vector<PitchDrawingNoteState> beforeStates,
                      std::vector<PitchDrawingNoteState> afterStates)
        : project(projectToEdit), before(capture(projectToEdit, beforeStates)),
          after(capture(projectToEdit, afterStates))
    {
    }

    void undo() override { apply(before); }
    void redo() override { apply(after); }
    juce::String getName() const override { return "Apply Pitch Drawing"; }

private:
    struct SavedState
    {
        PitchUndoTarget target;
        TransformParams params;
        std::vector<float> bakedDeltaPitch;
        float lastNonMacroMidiNote;
        std::vector<float> automatic;
    };

    static std::vector<SavedState> capture(const Project* project,
                                           std::vector<PitchDrawingNoteState>& states)
    {
        std::vector<SavedState> saved;
        saved.reserve(states.size());
        for (auto& state : states)
            saved.push_back({{project, state.note}, state.params,
                             std::move(state.bakedDeltaPitch), state.lastNonMacroMidiNote,
                             state.note ? state.note->getUnisonTargetDelta() : std::vector<float>{}});
        return saved;
    }

    void apply(const std::vector<SavedState>& states)
    {
        if (!project) return;
        int minFrame = std::numeric_limits<int>::max();
        int maxFrame = std::numeric_limits<int>::min();

        for (const auto& state : states)
        {
            auto* note = state.target.resolve(*project);
            if (!note)
                continue;

            state.params.applyToNote(*note);
            // A draw can make its explicit manual baseline equal to the
            // saved pitch even when the captured transform's baseline differed.
            // Restore it for both cases; if it follows the pitch, use the
            // rebased value on a currently linked double.
            note->setLastNonMacroMidiNote(state.lastNonMacroMidiNote == state.params.midiNote
                                              ? note->getMidiNote() : state.lastNonMacroMidiNote);
            if (!state.automatic.empty() && note->hasUnisonTarget() &&
                state.automatic != note->getUnisonTargetDelta())
            {
                auto contour = note->getUnisonTargetDelta();
                DoubleTuning::carryContourEdits(contour, state.bakedDeltaPitch, state.automatic);
                note->setBakedDeltaPitch(std::move(contour));
            }
            else
                note->setBakedDeltaPitch(state.bakedDeltaPitch);
            note->markDirty();
            note->markSynthDirty();
            minFrame = std::min(minFrame, note->getStartFrame());
            maxFrame = std::max(maxFrame, note->getEndFrame());
        }

        if (minFrame > maxFrame)
            return;

        PitchCurveProcessor::rebuildBaseFromNotes(*project);
        project->markNoteEditDirtyRange(minFrame, maxFrame);
    }

    Project* project = nullptr;
    std::vector<SavedState> before;
    std::vector<SavedState> after;
};
