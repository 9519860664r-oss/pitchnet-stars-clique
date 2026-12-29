#include "PitchToolController.h"
#include "../../Undo/AmplitudeAction.h"
#include "../../Utils/PitchCurveProcessor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
bool sameParams(const TransformParams& a, const TransformParams& b)
{
  const auto near = [](float x, float y) { return std::abs(x - y) < 1.0e-4f; };
  return a.edgePitch == b.edgePitch && near(a.tiltLeft, b.tiltLeft) && near(a.tiltRight, b.tiltRight) &&
         near(a.formantShift, b.formantShift) && near(a.vibrato, b.vibrato) &&
         near(a.pitchDrift, b.pitchDrift) && near(a.midiNote, b.midiNote) &&
         a.smoothLeftFrames == b.smoothLeftFrames &&
         a.smoothRightFrames == b.smoothRightFrames;
}
} // namespace

PitchToolController::PitchToolController()
{
}

float PitchToolController::getAmplitudePreviewGain(const Note& note) const
{
  for (size_t i = 0; i < previewNotes.size(); ++i)
    if (previewNotes[i] == &note)
      return std::pow(10.0f, (note.getVolumeDb() - previewOriginalDb[i]) / 20.0f);
  if (!dragging || activeHandleType != PitchToolHandles::HandleType::Amplitude)
    return 1.0f;
  for (size_t i = 0; i < affectedNotes.size(); ++i)
    if (affectedNotes[i] == &note && i < originalParams.size())
      return std::pow(10.0f, (note.getVolumeDb() - originalParams[i].volumeDb) / 20.0f);
  return 1.0f;
}

bool PitchToolController::mouseDown(juce::Point<float> position,
                                    const PitchToolHandles& handles,
                                    const std::vector<Note*>& selectedNotes)
{
  const int hitIndex = handles.hitTest(position.x, position.y);
  if (hitIndex < 0) {
    return false;
  }

  if (!begin(handles.getHandle(hitIndex), selectedNotes))
    return false;
  dragStartPos = position;
  return true;
}

bool PitchToolController::begin(const PitchToolHandles::Handle& handle,
                                const std::vector<Note*>& selectedNotes)
{
  activeHandleType = handle.type;
  activeHandleNote = handle.note;

  // The visible top controls belong to the hovered note. When it is part of a
  // multi-note selection, slopes and vibrato are group edits, so capture the
  // complete selection. Hovering an unselected note must still only affect
  // that note rather than an unrelated selection.
  affectedNotes.clear();
  const bool handleIsSelected =
      handle.note && std::find(selectedNotes.begin(), selectedNotes.end(),
                               handle.note) != selectedNotes.end();
  const bool isGroupEdit = handleIsSelected && selectedNotes.size() > 1 &&
      (handle.type == PitchToolHandles::HandleType::TiltLeft ||
       handle.type == PitchToolHandles::HandleType::TiltRight ||
       handle.type == PitchToolHandles::HandleType::Vibrato ||
       handle.type == PitchToolHandles::HandleType::PitchDrift ||
       handle.type == PitchToolHandles::HandleType::Formant ||
       handle.type == PitchToolHandles::HandleType::Amplitude);
  if (isGroupEdit || !handle.note)
    affectedNotes = selectedNotes;
  else
    affectedNotes.push_back(handle.note);
  if (affectedNotes.empty())
    return false;
  
  // Capture original transformation parameters (not curves)
  originalParams.clear();
  originalParams.reserve(affectedNotes.size());
  for (auto* note : affectedNotes)
  {
    if (note)
      originalParams.push_back(TransformParams::fromNote(*note));
    else
    {
      originalParams.emplace_back();
    }
  }

  hasPitchPreview = false;
  dragging = true;
  return true;
}

bool PitchToolController::mouseDrag(juce::Point<float> position, bool shiftHeld,
                                    const CoordinateMapper& mapper)
{
  if (!dragging)
    return false;

  if (PitchToolHandles::isBoundary(activeHandleType) && shiftHeld)
  {
    // Keep the diamond anchored while Shift+wheel edits the transition.
    dragStartPos.x = position.x;
    return true;
  }
  const float deltaX = position.x - dragStartPos.x;
  const float deltaY = position.y - dragStartPos.y;

  applyOperation(affectedNotes, activeHandleType, deltaX, deltaY, mapper);
  if (PitchToolHandles::isBoundary(activeHandleType))
    dragStartPos.x = position.x;
  return true;
}

bool PitchToolController::isNeutralBoundaryEdit() const
{
  return PitchToolHandles::isBoundary(activeHandleType) && activeHandleNote &&
         !activeHandleNote->getEdgePitch().active();
}

bool PitchToolController::resetToDefault(const PitchToolHandles::Handle& handle,
                                         const std::vector<Note*>& selectedNotes,
                                         PitchUndoManager* undoManager)
{
  if (dragging || !begin(handle, selectedNotes))
    return false;
  using T = PitchToolHandles::HandleType;
  const auto type = handle.type;
  applyValues(affectedNotes, type, [type](const TransformParams&) {
    if (PitchToolHandles::isBoundary(type))
      return EdgePitch{}.leftFade;
    return type == T::Vibrato || type == T::PitchDrift ||
           type == T::TiltLeft || type == T::TiltRight ? 1.0f : 0.0f;
  });
  return mouseUp(undoManager);
}

bool PitchToolController::adjustFade(const PitchToolHandles::Handle& handle, float delta,
                                     PitchUndoManager* undoManager)
{
  const bool held = dragging;
  const auto type = held ? activeHandleType : handle.type;
  if (!PitchToolHandles::isBoundary(type) || (!held && !begin(handle, {})))
    return false;
  const auto edge = activeHandleNote->getEdgePitch();
  const float width = type == PitchToolHandles::HandleType::BoundaryLeft
                          ? edge.leftFade : edge.rightFade;
  applyValues(affectedNotes, type, [=](const TransformParams&) { return width + delta; });
  return held || mouseUp(undoManager);
}

bool PitchToolController::mouseUp(PitchUndoManager* undoManager)
{
  if (!dragging)
    return false;

  const bool layoutOnly = isNeutralBoundaryEdit();
  const auto type = activeHandleType;
  dragging = false;
  activeHandleType = PitchToolHandles::HandleType::None;
  activeHandleNote = nullptr;
  auto notes = std::move(affectedNotes);
  auto before = std::move(originalParams);

  if (layoutOnly && project)
  {
    // Boundary gestures always target one note, including a held-wheel drag.
    auto& note = *notes.front();
    const auto& edge = note.getEdgePitch();
    if (edge != before.front().edgePitch)
    {
      auto action = std::make_unique<EdgeLayoutAction>(
          *project, note, before.front().edgePitch, edge, onEdgeLayoutEdited);
      action->redo();
      if (undoManager) undoManager->addAction(std::move(action));
    }
    return true;
  }

  if (type == PitchToolHandles::HandleType::Amplitude && project)
  {
    std::vector<float> oldGain, newGain;
    for (size_t i = 0; i < notes.size(); ++i)
    {
      oldGain.push_back(before[i].volumeDb);
      newGain.push_back(notes[i] ? notes[i]->getVolumeDb() : oldGain.back());
    }
    if (oldGain != newGain)
    {
      auto action = std::make_unique<AmplitudeAction>(
          *project, notes, oldGain, newGain, onAmplitudeEdited);
      action->redo();
      if (undoManager) undoManager->addAction(std::move(action));
    }
    return true;
  }

  // A click, a wheel tick at a limit, or returning to the initial value must
  // leave any pending synthesis work exactly as it was before the gesture.
  if (!hasPitchPreview) return true;
  hasPitchPreview = false;

  int minFrame = std::numeric_limits<int>::max();
  int maxFrame = std::numeric_limits<int>::min();
  std::vector<TransformParams> newParams;
  newParams.reserve(notes.size());
  for (size_t i = 0; i < notes.size(); ++i)
  {
    auto* note = notes[i];
    newParams.push_back(note ? TransformParams::fromNote(*note) : TransformParams{});
    if (!note || sameParams(before[i], newParams.back())) continue;
    note->markDirty();
    note->markSynthDirty();
    minFrame = std::min(minFrame, note->getStartFrame());
    maxFrame = std::max(maxFrame, note->getEndFrame());
  }

  if (minFrame > maxFrame) return true;
  // Preview recomposes delta only. Commit through the same full rebuild as
  // PitchToolAction's undo and redo, then mark the affected render range.
  if (project)
  {
    PitchCurveProcessor::rebuildBaseFromNotes(*project);
    project->markNoteEditDirtyRange(minFrame, maxFrame);
  }
  if (undoManager)
    undoManager->addAction(std::make_unique<PitchToolAction>(
        project, notes, before, newParams));

  if (onPitchEditFinished) onPitchEditFinished();
  return true;
}

void PitchToolController::applyOperation(std::vector<Note*>& notes,
                                         PitchToolHandles::HandleType type,
                                         float dragDeltaX,
                                         float dragDeltaY,
                                         const CoordinateMapper& mapper)
{
  using T = PitchToolHandles::HandleType;
  if (PitchToolHandles::isBoundary(type))
  {
    const float width = mapper.timeToX(mapper.framesToSeconds(
        activeHandleNote->getEndFrame() - activeHandleNote->getStartFrame()));
    auto edge = activeHandleNote->getEdgePitch();
    // Keep fractional boundary adjustments possible even on a few-pixel note.
    const float offset = dragDeltaX / std::max(48.0f, width);
    const float gap = std::max(0.02f, (edge.leftFade + edge.rightFade) * 0.5f);
    if (type == T::BoundaryLeft)
      edge.leftBoundary = std::max(std::max(0.01f, edge.leftFade * 0.5f),
                                    std::min(edge.rightBoundary - gap, edge.leftBoundary + offset));
    else
      edge.rightBoundary = std::min(std::min(0.99f, 1.0f - edge.rightFade * 0.5f),
                                     std::max(edge.leftBoundary + gap, edge.rightBoundary + offset));
    activeHandleNote->setEdgePitch(edge);
    const auto adjusted = activeHandleNote->getEdgePitch();
    const float fade = type == T::BoundaryLeft ? adjusted.leftFade : adjusted.rightFade;
    applyValues(notes, type, [fade](const TransformParams&) { return fade; });
    return;
  }
  // Drag up raises: the pitch axis for formant, a fixed scale for
  // the rest so the feel does not change with the zoom.
  const float semitoneDelta = -dragDeltaY / juce::jmax(1.0f, mapper.getPixelsPerSemitone());
  applyValues(notes, type, [=](const TransformParams& original) -> float {
    switch (type)
    {
      case T::Amplitude:
        // Ten pixels per dB.
        return juce::jlimit(-60.0f, 24.0f,
                            std::round((original.volumeDb - dragDeltaY / 10.0f) * 10.0f) / 10.0f);
      case T::TiltLeft: return original.edgePitch.leftScale - dragDeltaY / 100.0f;
      case T::TiltRight: return original.edgePitch.rightScale - dragDeltaY / 100.0f;
      case T::Formant: return std::round((original.formantShift + semitoneDelta) * 10.0f) / 10.0f;
      case T::PitchDrift: return original.pitchDrift - dragDeltaY / 100.0f;
      case T::Vibrato: return original.vibrato - dragDeltaY / 100.0f;
      // Dragging into the note smooths more: 5 px per frame, 5 to 50 frames.
      case T::SmoothLeft:
        return static_cast<float>(juce::jlimit(5, 50, 5 + static_cast<int>(dragDeltaX / 5.0f)));
      case T::SmoothRight:
        return static_cast<float>(juce::jlimit(5, 50, 5 + static_cast<int>(-dragDeltaX / 5.0f)));
      default: return 0.0f;
    }
  });
}

void PitchToolController::applyValues(
    std::vector<Note*>& notes, PitchToolHandles::HandleType type,
    const std::function<float(const TransformParams&)>& valueFor)
{
  using T = PitchToolHandles::HandleType;
  if (!project || type == T::None)
    return;

  const bool editsPitch = type != T::Amplitude && !isNeutralBoundaryEdit();
  bool pitchChanged = false;
  for (size_t i = 0; i < notes.size(); ++i)
  {
    auto* note = notes[i];
    if (!note || i >= originalParams.size())
      continue;

    // Every step of the edit starts from the note as it was before it.
    const auto& origParams = originalParams[i];
    const float value = valueFor(origParams);
    if (type == T::Amplitude)
    {
      // A gain edit: pitch state is left alone.
      note->setVolumeDb(value);
      continue;
    }
    // A held diamond can move and change width in one undo gesture.
    auto edge = note->getEdgePitch();
    const float available = 2.0f * (edge.rightBoundary - edge.leftBoundary);
    if (!PitchToolHandles::isBoundary(type))
      origParams.applyToNote(*note);
    switch (type)
    {
      case T::BoundaryLeft:
        edge.leftFade = std::min(value, available - edge.rightFade);
        note->setEdgePitch(edge);
        break;
      case T::BoundaryRight:
        edge.rightFade = std::min(value, available - edge.leftFade);
        note->setEdgePitch(edge);
        break;
      case T::TiltLeft: edge.leftScale = value; note->setEdgePitch(edge); break;
      case T::TiltRight: edge.rightScale = value; note->setEdgePitch(edge); break;
      case T::Formant: note->setFormantShift(value); break;
      case T::PitchDrift: note->setPitchDrift(value); break;
      case T::Vibrato: note->setVibrato(value); break;
      case T::SmoothLeft: note->setSmoothLeftFrames(static_cast<int>(value)); break;
      case T::SmoothRight: note->setSmoothRightFrames(static_cast<int>(value)); break;
      default: break;
    }
    if (editsPitch && !pitchChanged)
      pitchChanged = !sameParams(origParams, TransformParams::fromNote(*note));
  }

  // Recompose once more on returning to the starting value to remove the
  // last preview. Only mouseUp can mark a range for synthesis.
  if (pitchChanged || hasPitchPreview)
  {
    PitchCurveProcessor::rebuildDeltaForNotes(*project, notes);
    hasPitchPreview = pitchChanged;
  }

  // Trigger visual update
  if (onPitchEdited)
    onPitchEdited();
}

void PitchToolController::cancel()
{
  if (!dragging)
    return;

  // Restore original transformation parameters
  for (size_t i = 0; i < affectedNotes.size(); ++i)
  {
    if (i < originalParams.size() && affectedNotes[i])
    {
      originalParams[i].applyToNote(*affectedNotes[i]);
    }
  }

  if (project && hasPitchPreview)
    PitchCurveProcessor::rebuildDeltaForNotes(*project, affectedNotes);
  hasPitchPreview = false;
  dragging = false;
  activeHandleType = PitchToolHandles::HandleType::None;
  activeHandleNote = nullptr;
  affectedNotes.clear();
  originalParams.clear();
}
