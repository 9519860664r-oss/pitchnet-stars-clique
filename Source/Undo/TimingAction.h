#pragma once

#include "UndoableAction.h"
#include "PitchToolAction.h"
#include "../Models/Project.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/TimingRegionUtils.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

struct NoteTimingState
{
    Note* note = nullptr;
    int startFrame = 0;
    int endFrame = 0;
    int targetStart = -1, targetEnd = -1;

    static NoteTimingState capture(Note& note)
    {
        return {&note, note.getStartFrame(), note.getEndFrame(),
                note.hasAlignTarget() ? note.getAlignTargetStart() : note.getSrcStartFrame(),
                note.hasAlignTarget() ? note.getAlignTargetEnd() : note.getSrcEndFrame()};
    }

    void rebase()
    {
        if (!note || targetEnd <= targetStart) return;
        const auto current = capture(*note);
        startFrame += current.targetStart - targetStart;
        endFrame = std::max(startFrame + 1, endFrame + current.targetEnd - targetEnd);
        targetStart = current.targetStart;
        targetEnd = current.targetEnd;
    }
};

inline void applyNoteTimingStates(Project& project,
                                  const std::vector<NoteTimingState>& states)
{
    int dirtyStart = std::numeric_limits<int>::max();
    int dirtyEnd = std::numeric_limits<int>::min();

    for (auto state : states)
    {
        if (!state.note)
            continue;
        state.rebase();

        const bool leftEdgeChanged =
            state.note->getStartFrame() != state.startFrame;
        const bool rightEdgeChanged =
            state.note->getEndFrame() != state.endFrame;
        if (!leftEdgeChanged && !rightEdgeChanged)
            continue;

        if (leftEdgeChanged &&
            timingRegions::isFirstNote(project, *state.note))
        {
            const auto region =
                timingRegions::getSourceRegion(project, *state.note);
            const int currentRegionStart =
                region.start + state.note->getStartFrame() -
                state.note->getSrcStartFrame();
            const int destinationRegionStart =
                region.start + state.startFrame -
                state.note->getSrcStartFrame();
            dirtyStart = std::min({dirtyStart, region.start,
                                   currentRegionStart,
                                   destinationRegionStart});
        }

        if (rightEdgeChanged &&
            timingRegions::isLastNote(project, *state.note))
        {
            const auto region =
                timingRegions::getSourceRegion(project, *state.note);
            const int currentRegionEnd =
                region.end + state.note->getEndFrame() -
                state.note->getSrcEndFrame();
            const int destinationRegionEnd =
                region.end + state.endFrame - state.note->getSrcEndFrame();
            dirtyEnd = std::max({dirtyEnd, region.end,
                                 currentRegionEnd,
                                 destinationRegionEnd});
        }

        dirtyStart = std::min({dirtyStart, state.note->getStartFrame(),
                               state.startFrame});
        dirtyEnd = std::max({dirtyEnd, state.note->getEndFrame(),
                             state.endFrame});
        state.note->setStartFrame(state.startFrame);
        state.note->setEndFrame(state.endFrame);
        state.note->markDirty();
        state.note->markSynthDirty();
    }

    PitchCurveProcessor::rebuildBaseFromNotes(project);
    if (dirtyStart <= dirtyEnd)
    {
        const int frameCount = project.getAudioData().getNumFrames();
        project.setF0DirtyRange(std::max(0, dirtyStart - 24),
                                std::min(frameCount, dirtyEnd + 24));
    }
    project.setModified(true);
}

/** Shift `moved` by `deltaFrames`; a note joined to a moved note's edge and
    not moved itself stretches so the edge stays joined (Main Tool).
    Returns the new state of every note that changes. */
inline std::vector<NoteTimingState> shiftNotesKeepingJoins(
    Project& project, const std::vector<Note*>& moved, int deltaFrames)
{
    std::vector<NoteTimingState> result;
    if (deltaFrames == 0)
        return result;
    const auto isMoved = [&](const Note* n) {
        return std::find(moved.begin(), moved.end(), n) != moved.end();
    };
    auto stateOf = [&](Note* n) -> NoteTimingState& {
        for (auto& s : result)
            if (s.note == n)
                return s;
        result.push_back(NoteTimingState::capture(*n));
        return result.back();
    };
    for (auto* note : moved)
    {
        auto& s = stateOf(note);
        s.startFrame = note->getStartFrame() + deltaFrames;
        s.endFrame = note->getEndFrame() + deltaFrames;
    }
    for (auto& other : project.getNotes())
    {
        if (isMoved(&other))
            continue;
        for (auto* note : moved)
        {
            if (other.getEndFrame() == note->getStartFrame())
            {
                auto& s = stateOf(&other);
                s.endFrame = std::max(s.startFrame + 1, note->getStartFrame() + deltaFrames);
            }
            if (other.getStartFrame() == note->getEndFrame())
            {
                auto& s = stateOf(&other);
                s.startFrame = std::min(s.endFrame - 1, note->getEndFrame() + deltaFrames);
            }
        }
    }
    return result;
}

class TimingAction final : public UndoableAction
{
public:
    TimingAction(Project& project,
                 std::vector<NoteTimingState> before,
                 std::vector<NoteTimingState> after,
                 juce::String name = "Edit Timing")
        : project(project), before(capture(project, before)), after(capture(project, after)),
          name(std::move(name)) {}

    void undo() override { apply(before); }
    void redo() override { apply(after); }
    juce::String getName() const override { return name; }

private:
    struct Saved
    {
        PitchUndoTarget target;
        NoteTimingState timing;
    };

    static std::vector<Saved> capture(Project& project, const std::vector<NoteTimingState>& states)
    {
        std::vector<Saved> saved;
        saved.reserve(states.size());
        for (const auto& state : states)
            saved.push_back({{&project, state.note}, state});
        return saved;
    }

    void apply(const std::vector<Saved>& saved)
    {
        std::vector<NoteTimingState> states;
        states.reserve(saved.size());
        for (const auto& item : saved)
            if (auto* note = item.target.resolveSource(project))
            {
                states.push_back(item.timing);
                states.back().note = note;
            }
        if (!states.empty()) applyNoteTimingStates(project, states);
    }

    Project& project;
    std::vector<Saved> before;
    std::vector<Saved> after;
    juce::String name;
};
