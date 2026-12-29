#pragma once

#include "UndoableAction.h"
#include <vector>
#include <memory>
#include <functional>
#include <algorithm>

/**
 * Simple undo manager for the pitch editor.
 */
class PitchUndoManager
{
public:
    PitchUndoManager(size_t maxHistory = 100) : maxHistory(maxHistory) {}
    
    void addAction(std::unique_ptr<UndoableAction> action)
    {
        if (decorateAction) action = decorateAction(std::move(action));
        if (!action) return;
        // Clear redo stack when new action is added
        redoStack.clear();
        redoStack.shrink_to_fit();

        undoStack.push_back(std::move(action));

        // Limit history size
        while (undoStack.size() > maxHistory)
        {
            undoStack.erase(undoStack.begin());
        }

        if (onHistoryChanged)
            onHistoryChanged();
    }
    
    /** The step the edits stand at; 0 before the first. */
    std::uint64_t currentStep() const { return undoStack.empty() ? 0 : undoStack.back()->serial; }

    bool canUndo() const { return !undoStack.empty(); }
    bool canRedo() const { return !redoStack.empty(); }
    
    bool undo()
    {
        if (undoStack.empty()) return false;
        
        auto action = std::move(undoStack.back());
        undoStack.pop_back();
        
        const bool requiresResynthesis = action->requiresAudioResynthesis();
        action->undo();
        redoStack.push_back(std::move(action));
        
        if (onHistoryChanged)
            onHistoryChanged();

        return requiresResynthesis;
    }
    
    bool redo()
    {
        if (redoStack.empty()) return false;
        
        auto action = std::move(redoStack.back());
        redoStack.pop_back();
        
        const bool requiresResynthesis = action->requiresAudioResynthesis();
        action->redo();
        undoStack.push_back(std::move(action));
        
        if (onHistoryChanged)
            onHistoryChanged();

        return requiresResynthesis;
    }
    
    void clear()
    {
        undoStack.clear();
        undoStack.shrink_to_fit();
        redoStack.clear();
        redoStack.shrink_to_fit();

        if (onHistoryChanged)
            onHistoryChanged();
    }
    
    juce::String getUndoName() const
    {
        return undoStack.empty() ? "" : undoStack.back()->getName();
    }
    
    juce::String getRedoName() const
    {
        return redoStack.empty() ? "" : redoStack.back()->getName();
    }
    
    /** The window behind these steps is closing. Steps that only it could
        perform go, and with them the ones that lie beyond them. */
    void releaseView()
    {
        const auto release = [](auto& stack) {
            size_t usable = stack.size();
            bool reachable = true;
            for (size_t i = stack.size(); i-- > 0;)
                if (reachable = stack[i]->releaseView() && reachable; reachable)
                    usable = i;
            stack.erase(stack.begin(), stack.begin() + static_cast<std::ptrdiff_t>(usable));
        };
        release(undoStack);
        release(redoStack);
        decorateAction = nullptr;
        onHistoryChanged = nullptr;
    }

    void removeContext(const juce::String& key)
    {
        const auto remove = [&key](auto& stack) {
            stack.erase(std::remove_if(stack.begin(), stack.end(), [&key](const auto& action)
                { return action->belongsToContext(key); }), stack.end());
        };
        remove(undoStack);
        remove(redoStack);
        if (onHistoryChanged) onHistoryChanged();
    }
    std::function<std::unique_ptr<UndoableAction>(std::unique_ptr<UndoableAction>)> decorateAction;
    std::function<void()> onHistoryChanged;
    
private:
    std::vector<std::unique_ptr<UndoableAction>> undoStack;
    std::vector<std::unique_ptr<UndoableAction>> redoStack;
    size_t maxHistory;
};
