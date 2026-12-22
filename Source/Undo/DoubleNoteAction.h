#pragma once

#include "PitchToolAction.h"

// Lead changes have their own history. Restoring a double therefore restores
// the matching automatic reference as well as the local values. The next
// coordinator pass can then carry those edits to the latest lead.
class DoubleNoteAction final : public UndoableAction
{
public:
    enum class Mode { Lock, Unlock, Reset };

    DoubleNoteAction(Project& owner, const Note& note, Mode operation, juce::String label)
        : project(owner), target(&owner, &note), before(note), mode(operation), name(std::move(label)) {}

    void undo() override { apply(true); }
    void redo() override { apply(false); }
    juce::String getName() const override { return name; }

private:
    void apply(bool undoing)
    {
        auto* note = mode == Mode::Reset ? target.resolveSource(project) : target.resolve(project);
        if (!note) return;
        const int oldStart = note->getStartFrame(), oldEnd = note->getEndFrame();
        if (undoing || mode == Mode::Lock)
        {
            // Preserve playback bookkeeping and the independent selection.
            const bool selected = note->isSelected(), rendered = note->hasRenderedEdit();
            const int renderedStart = note->getRenderedStartFrame();
            const int renderedEnd = note->getRenderedEndFrame();
            *note = before;
            note->clearTimingPreview();
            note->setSelected(selected);
            note->setRenderedEdit(rendered);
            note->setRenderedFrames(renderedStart, renderedEnd);
        }
        if (!undoing)
        {
            note->setDoubleLocked(mode == Mode::Lock);
            if (mode == Mode::Reset)
            {
                if (note->hasUnisonTarget())
                {
                    if (const auto& layer = note->getPitchCenterLayer(); layer && layer->linked)
                    {
                        note->setPitchCenterLayer({});
                        note->setPitchCenterMacro(-1.0f);
                    }
                    note->setMidiNoteFromPitchCorrection(note->getUnisonTargetMidi());
                    note->setLastNonMacroMidiNote(note->getUnisonSourceMidi());
                    note->setBakedDeltaPitch(note->getUnisonTargetDelta());
                    note->setPitchOffset(0.0f);
                    note->setTiltLeft(0.0f);
                    note->setTiltRight(0.0f);
                    note->setPitchDrift(1.0f);
                    note->setVibrato(1.0f);
                    note->setSmoothLeftFrames(0);
                    note->setSmoothRightFrames(0);
                    note->setDeltaScale(1.0f);
                    note->setDeltaOffset(0.0f);
                    note->resetEdgePitch();
                }
                if (note->hasAlignTarget())
                {
                    note->setStartFrame(note->getAlignTargetStart());
                    note->setEndFrame(note->getAlignTargetEnd());
                    note->setWarpAnchors(note->getAlignTargetAnchors());
                }
            }
        }
        note->markDirty();
        note->markSynthDirty();
        project.setModified(true);
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        project.markNoteEditDirtyRange(std::min(oldStart, note->getStartFrame()),
                                       std::max(oldEnd, note->getEndFrame()));
    }

    Project& project;
    PitchUndoTarget target;
    Note before;
    Mode mode;
    juce::String name;
};
