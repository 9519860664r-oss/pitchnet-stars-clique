#pragma once

#include "../JuceHeader.h"
#include <atomic>
#include <cstdint>
#include <memory>

/**
 * Base class for undoable actions.
 */
class UndoableAction
{
public:
    virtual ~UndoableAction() = default;

    /** Tells steps apart for as long as the program runs. */
    const std::uint64_t serial = [] {
        static std::atomic<std::uint64_t> next{0};
        return ++next;
    }();
    virtual void undo() = 0;
    virtual void redo() = 0;
    virtual juce::String getName() const = 0;
    virtual bool ownsProjectContext() const { return false; }
    // The window that made this step is closing. Drops whatever refers to it;
    // false when the step cannot work without that window.
    virtual bool releaseView() { return !ownsProjectContext(); }
    virtual bool belongsToContext(const juce::String&) const { return false; }

    // Most edits alter rendered audio. Layout-only actions can override this
    // so undo/redo mirrors the original action's processing behaviour.
    virtual bool requiresAudioResynthesis() const { return true; }
};
