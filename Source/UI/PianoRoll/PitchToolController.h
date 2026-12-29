#pragma once

#include "../../JuceHeader.h"
#include "../../Models/Note.h"
#include "../../Models/Project.h"
#include "../../Undo/UndoActions.h"
#include "../../Utils/PitchToolOperations.h"
#include "../../Utils/TransformParams.h"
#include "CoordinateMapper.h"
#include "PitchToolHandles.h"
#include <functional>
#include <memory>
#include <vector>

/**
 * Handles mouse interaction with pitch tool handles.
 */
class PitchToolController {
public:
  PitchToolController();

  /**
   * Handle mouse down on pitch tool handle.
   * @return true if event was handled, false otherwise
   */
  bool mouseDown(juce::Point<float> position,
                 const PitchToolHandles& handles,
                 const std::vector<Note*>& selectedNotes);

  /**
   * Handle mouse drag on active handle.
   * @return true if event was handled, false otherwise
   */
  bool mouseDrag(juce::Point<float> position, bool shiftHeld,
                 const CoordinateMapper& mapper);

  /**
   * Handle mouse up (commit operation to undo stack).
   * @return true if event was handled, false otherwise
   */
  bool mouseUp(PitchUndoManager* undoManager);

  /**
   * A double-click on a control: its value goes back to the default (100 %
   * for slopes, Modulation and Drift, zero for the rest), as one undo step.
   * @return true if anything was edited
   */
  bool resetToDefault(const PitchToolHandles::Handle& handle,
                      const std::vector<Note*>& selectedNotes,
                      PitchUndoManager* undoManager);

  // Wheel ticks join a held diamond drag or commit independently on hover.
  bool adjustFade(const PitchToolHandles::Handle& handle, float delta,
                  PitchUndoManager* undoManager);

  bool isDragging() const { return dragging; }
  float getAmplitudePreviewGain(const Note& note) const;
  // A macro previews note levels that are not in the waveform yet: the notes
  // and the level the waveform still has. Empty ends the preview.
  void previewAmplitudes(std::vector<Note*> notes, std::vector<float> originalDb)
  {
    previewNotes = std::move(notes);
    previewOriginalDb = std::move(originalDb);
  }
  bool isPreviewingAmplitude() const
  {
    return !previewNotes.empty() ||
           (dragging && activeHandleType == PitchToolHandles::HandleType::Amplitude);
  }
  bool isDraggingVibrato() const
  {
    return dragging && activeHandleType == PitchToolHandles::HandleType::Vibrato;
  }
  bool isDraggingTilt() const
  {
    return dragging &&
           (activeHandleType == PitchToolHandles::HandleType::TiltLeft ||
            activeHandleType == PitchToolHandles::HandleType::TiltRight);
  }
  PitchToolHandles::HandleType getActiveHandleType() const
  {
    return activeHandleType;
  }
  Note* getActiveHandleNote() const { return activeHandleNote; }
  const std::vector<Note*>& getAffectedNotes() const { return affectedNotes; }

  /**
   * Cancel current drag operation.
   */
  void cancel();

  /**
   * Set project reference (required for accessing audioData.deltaPitch).
   */
  void setProject(Project* proj)
  {
    if (proj != project)
    {
      dragging = hasPitchPreview = false;
      activeHandleType = PitchToolHandles::HandleType::None;
      activeHandleNote = nullptr;
      affectedNotes.clear();
      originalParams.clear();
      previewAmplitudes({}, {});
    }
    project = proj;
  }

  /**
   * Callback fired when pitch is edited (for triggering repaint).
   */
  std::function<void()> onPitchEdited;
  std::function<void()> onPitchEditFinished;
  std::function<void()> onEdgeLayoutEdited;
  std::function<void()> onAmplitudeEdited;

private:
  Project* project = nullptr;
  bool dragging = false;
  bool hasPitchPreview = false;
  PitchToolHandles::HandleType activeHandleType = PitchToolHandles::HandleType::None;
  Note* activeHandleNote = nullptr;
  std::vector<Note*> affectedNotes;
  std::vector<TransformParams> originalParams;
  std::vector<Note*> previewNotes;
  std::vector<float> previewOriginalDb;
  juce::Point<float> dragStartPos;

  // Captures the notes a control edits and their state before the edit.
  bool begin(const PitchToolHandles::Handle& handle,
             const std::vector<Note*>& selectedNotes);
  bool isNeutralBoundaryEdit() const;
  void applyOperation(std::vector<Note*>& notes,
                      PitchToolHandles::HandleType type,
                      float dragDeltaX,
                      float dragDeltaY,
                      const CoordinateMapper& mapper);
  // Sets the control's parameter on every note to valueFor(the note's state
  // before the edit) and previews the result.
  void applyValues(std::vector<Note*>& notes,
                   PitchToolHandles::HandleType type,
                   const std::function<float(const TransformParams&)>& valueFor);
};
