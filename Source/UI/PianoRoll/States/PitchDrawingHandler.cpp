#include "PitchDrawingHandler.h"
#include "../../../Audio/Synthesis/PitchDrawSplices.h"
#include "../../../Undo/PitchDrawingAction.h"
#include "../../../Utils/Constants.h"
#include "../../../Utils/NoteTimeMap.h"
#include "../../../Utils/PitchCurveProcessor.h"
#include "../../../Utils/TransformParams.h"
#include "../../../Utils/UI/Theme.h"

#include <algorithm>
#include <cmath>
#include <limits>

PitchDrawingHandler::PitchDrawingHandler(PianoRollComponent& owner)
    : InteractionHandler(owner)
{
}

bool PitchDrawingHandler::mouseDown(const juce::MouseEvent& e, float worldX,
                              float worldY)
{
  if (e.mods.isPopupMenu())
    return removeAnchorAt(worldX, worldY);

  if (!e.mods.isLeftButtonDown() || !owner_.project)
    return false;

  const int hitId = hitTest(worldX, worldY);
  if (hitId >= 0)
  {
    activeAnchorId = hitId;
    hoveredAnchorId = hitId;
    dragging = true;
    dragMoved = false;
    owner_.repaint();
    return true;
  }

  if (!isPitchRegionAtWorldX(worldX))
    return false;
  const int frame = frameFromWorldX(worldX);

  captureOriginalCurveIfNeeded();
  const float midi = midiFromWorldY(worldY);

  auto sameFrame = std::find_if(anchors.begin(), anchors.end(),
                                [frame](const Anchor& anchor)
                                { return anchor.frame == frame; });
  if (sameFrame != anchors.end())
  {
    sameFrame->midi = midi;
    activeAnchorId = sameFrame->id;
  }
  else
  {
    anchors.push_back({nextAnchorId++, frame, midi});
    activeAnchorId = anchors.back().id;
  }

  hoveredAnchorId = activeAnchorId;
  dragging = true;
  dragMoved = false;
  sortAnchors();
  rebuildPreview();
  applyPreviewToProject();
  notifyStateChanged();
  return true;
}

bool PitchDrawingHandler::mouseDrag(const juce::MouseEvent&, float worldX,
                              float worldY)
{
  if (!dragging)
    return false;

  auto* anchor = findAnchorById(activeAnchorId);
  if (!anchor || !owner_.project)
    return false;

  int newFrame = frameFromWorldX(worldX);
  const auto current = std::find_if(anchors.begin(), anchors.end(),
                                    [this](const Anchor& item)
                                    { return item.id == activeAnchorId; });
  if (current != anchors.end())
  {
    if (current != anchors.begin())
      newFrame = std::max(newFrame, std::prev(current)->frame + 1);
    if (std::next(current) != anchors.end())
      newFrame = std::min(newFrame, std::next(current)->frame - 1);
  }

  newFrame = juce::jlimit(0,
                          static_cast<int>(owner_.project->getAudioData().f0.size()) - 1,
                          newFrame);
  if (frameBelongsToPitchNote(newFrame))
    anchor->frame = newFrame;
  anchor->midi = midiFromWorldY(worldY);

  sortAnchors();
  rebuildPreview();
  dragMoved = true;
  owner_.repaint();
  return true;
}

bool PitchDrawingHandler::mouseUp(const juce::MouseEvent&, float, float)
{
  if (!dragging)
    return false;
  dragging = false;
  activeAnchorId = -1;
  if (dragMoved)
    applyPreviewToProject();
  dragMoved = false;
  owner_.repaint();
  return true;
}

void PitchDrawingHandler::mouseMove(const juce::MouseEvent&, float worldX,
                              float worldY)
{
  const int newHovered = hitTest(worldX, worldY);
  const bool newPointerOverPitchRegion =
      isPitchRegionAtWorldX(worldX);
  if (newHovered == hoveredAnchorId &&
      newPointerOverPitchRegion == pointerOverPitchRegion)
    return;
  hoveredAnchorId = newHovered;
  pointerOverPitchRegion = newPointerOverPitchRegion;
  owner_.setMouseCursor(
      newHovered >= 0
          ? juce::MouseCursor::DraggingHandCursor
          : (pointerOverPitchRegion ? juce::MouseCursor::CrosshairCursor
                                    : juce::MouseCursor::NormalCursor));
  owner_.repaint();
}

void PitchDrawingHandler::mouseDoubleClick(const juce::MouseEvent&, float worldX,
                                     float worldY)
{
  removeAnchorAt(worldX, worldY);
}

bool PitchDrawingHandler::addAnchor(int frame, float midi)
{
  if (!owner_.project || !frameBelongsToPitchNote(frame))
    return false;
  captureOriginalCurveIfNeeded();
  anchors.push_back({nextAnchorId++, frame, midi});
  sortAnchors();
  rebuildPreview();
  applyPreviewToProject();
  notifyStateChanged();
  return true;
}

bool PitchDrawingHandler::removeLastAnchor()
{
  if (anchors.empty() || dragging)
    return false;
  const auto last = std::max_element(anchors.begin(), anchors.end(),
                                     [](const Anchor& a, const Anchor& b) { return a.id < b.id; });
  anchors.erase(last);
  hoveredAnchorId = -1;
  activeAnchorId = -1;
  if (anchors.empty())
  {
    clearState(true);
    return true;
  }
  rebuildPreview();
  applyPreviewToProject();
  notifyStateChanged();
  return true;
}

bool PitchDrawingHandler::removeAnchorAt(float worldX, float worldY)
{
  const int hitId = hitTest(worldX, worldY);
  if (hitId < 0)
    return false;

  anchors.erase(std::remove_if(anchors.begin(), anchors.end(),
                               [hitId](const Anchor& anchor)
                               { return anchor.id == hitId; }),
                anchors.end());
  hoveredAnchorId = -1;
  activeAnchorId = -1;
  dragging = false;
  dragMoved = false;

  if (anchors.empty())
  {
    clearState(true);
    return true;
  }

  rebuildPreview();
  applyPreviewToProject();
  pointerOverPitchRegion = isPitchRegionAtWorldX(worldX);
  owner_.setMouseCursor(pointerOverPitchRegion
                            ? juce::MouseCursor::CrosshairCursor
                            : juce::MouseCursor::NormalCursor);
  notifyStateChanged();
  return true;
}

void PitchDrawingHandler::clearHover()
{
  if (hoveredAnchorId < 0 || dragging)
    return;
  hoveredAnchorId = -1;
  owner_.repaint();
}

void PitchDrawingHandler::draw(juce::Graphics& g)
{
  constexpr float radius = 5.0f;
  for (const auto& anchor : anchors)
  {
    const auto point = anchorPosition(anchor);
    const auto circle = juce::Rectangle<float>(point.x - radius, point.y - radius,
                                               radius * 2.0f, radius * 2.0f);
    const bool highlighted = anchor.id == hoveredAnchorId ||
                             anchor.id == activeAnchorId;
    g.setColour(APP_COLOR_PITCH_CURVE);
    if (highlighted)
      g.fillEllipse(circle);
    else
    {
      g.setColour(APP_COLOR_BACKGROUND);
      g.fillEllipse(circle);
      g.setColour(APP_COLOR_PITCH_CURVE);
      g.drawEllipse(circle, 1.5f);
    }
  }
}

bool PitchDrawingHandler::isActive() const
{
  return dragging || !anchors.empty();
}

void PitchDrawingHandler::cancel()
{
  clearState(true);
}

void PitchDrawingHandler::clearState(bool restoreNoteStates)
{
  if (restoreNoteStates)
  {
    restoreOriginalNoteStates(true);
  }
  if (splices && owner_.project && owner_.project->pitchDrawSplices.lock() == splices)
    owner_.project->pitchDrawSplices.reset();
  splices.reset();
  anchors.clear();
  originalNoteStates.clear();
  originalMidiCurve.clear();
  previewMidiCurve.clear();
  hoveredAnchorId = -1;
  pointerOverPitchRegion = false;
  activeAnchorId = -1;
  dragging = false;
  dragMoved = false;
  previewDirtyStart = -1;
  previewDirtyEnd = -1;
  notifyStateChanged();
}

bool PitchDrawingHandler::apply()
{
  if (!owner_.project || anchors.empty() || previewMidiCurve.empty())
    return false;

  const int firstFrame = anchors.front().frame;
  const int lastFrame = anchors.back().frame;
  auto& project = *owner_.project;
  std::vector<PitchDrawingNoteState> before;
  std::vector<PitchDrawingNoteState> after;

  for (auto& note : project.getNotes())
  {
    if (note.isRest() || note.getEndFrame() <= firstFrame ||
        note.getStartFrame() > lastFrame)
      continue;

    const auto* original = originalStateFor(note);
    if (!original)
      continue;

    PitchDrawingNoteState oldState;
    oldState.note = &note;
    oldState.params = original->params;
    oldState.lastNonMacroMidiNote = original->lastNonMacroMidiNote;
    oldState.bakedDeltaPitch = original->bakedDeltaPitch;
    before.push_back(oldState);

    PitchDrawingNoteState newState;
    newState.note = &note;
    newState.params = TransformParams::fromNote(note);
    newState.lastNonMacroMidiNote = note.getLastNonMacroMidiNote();
    newState.bakedDeltaPitch = note.getBakedDeltaPitch();
    after.push_back(std::move(newState));
  }

  if (before.empty())
    return false;

  auto action = std::make_unique<PitchDrawingAction>(
      &project, std::move(before), std::move(after));
  if (owner_.undoManager)
    owner_.undoManager->addAction(std::move(action));

  project.setModified(true);
  clearState(false);
  return true;
}

int PitchDrawingHandler::frameFromWorldX(float worldX) const
{
  if (!owner_.project || owner_.project->getAudioData().f0.empty())
    return 0;
  const int lastFrame =
      static_cast<int>(owner_.project->getAudioData().f0.size()) - 1;
  const int frame = static_cast<int>(std::round(
      secondsToFrames(static_cast<float>(owner_.xToTime(worldX)))));
  return juce::jlimit(0, lastFrame, frame);
}

float PitchDrawingHandler::midiFromWorldY(float worldY) const
{
  float midi = owner_.yToMidi(worldY - owner_.pixelsPerSemitone * 0.5f);
  if (owner_.project)
    midi -= owner_.project->getGlobalPitchOffset();
  return juce::jlimit(static_cast<float>(MIN_MIDI_NOTE),
                      static_cast<float>(MAX_MIDI_NOTE), midi);
}

juce::Point<float> PitchDrawingHandler::anchorPosition(const Anchor& anchor) const
{
  const float globalOffset = owner_.project
                                 ? owner_.project->getGlobalPitchOffset()
                                 : 0.0f;
  return {owner_.timeToX(framesToSeconds(anchor.frame)),
          owner_.midiToY(anchor.midi + globalOffset) +
              owner_.pixelsPerSemitone * 0.5f};
}

int PitchDrawingHandler::hitTest(float worldX, float worldY) const
{
  constexpr float hitRadius = 8.0f;
  for (auto it = anchors.rbegin(); it != anchors.rend(); ++it)
  {
    if (anchorPosition(*it).getDistanceFrom({worldX, worldY}) <= hitRadius)
      return it->id;
  }
  return -1;
}

PitchDrawingHandler::Anchor* PitchDrawingHandler::findAnchorById(int id)
{
  auto it = std::find_if(anchors.begin(), anchors.end(),
                         [id](const Anchor& anchor) { return anchor.id == id; });
  return it == anchors.end() ? nullptr : &*it;
}

const PitchDrawingHandler::Anchor* PitchDrawingHandler::findAnchorById(int id) const
{
  auto it = std::find_if(anchors.begin(), anchors.end(),
                         [id](const Anchor& anchor) { return anchor.id == id; });
  return it == anchors.end() ? nullptr : &*it;
}

bool PitchDrawingHandler::frameBelongsToPitchNote(int frame) const
{
  if (!owner_.project)
    return false;
  return std::any_of(owner_.project->getNotes().begin(),
                     owner_.project->getNotes().end(),
                     [frame](const Note& note)
                     {
                       return !note.isRest() && note.getStartFrame() <= frame &&
                              note.getEndFrame() > frame;
                     });
}

bool PitchDrawingHandler::isPitchRegionAtWorldX(float worldX) const
{
  if (!owner_.project)
    return false;

  const auto& f0 = owner_.project->getAudioData().f0;
  const int frame = static_cast<int>(std::round(
      secondsToFrames(static_cast<float>(owner_.xToTime(worldX)))));
  return frame >= 0 && frame < static_cast<int>(f0.size()) &&
         frameBelongsToPitchNote(frame);
}

void PitchDrawingHandler::captureOriginalCurveIfNeeded()
{
  if (!originalMidiCurve.empty() || !owner_.project)
    return;

  const auto& audioData = owner_.project->getAudioData();
  const size_t size = audioData.f0.size();
  splices = std::make_shared<PitchDrawSplices>(owner_.project);
  owner_.project->pitchDrawSplices = splices;
  originalMidiCurve.assign(size, 0.0f);
  for (size_t i = 0; i < size; ++i)
  {
    const float base = i < audioData.basePitch.size() ? audioData.basePitch[i] : 0.0f;
    const float delta = i < audioData.deltaPitch.size() ? audioData.deltaPitch[i] : 0.0f;
    originalMidiCurve[i] = base + delta;
  }
  previewMidiCurve = originalMidiCurve;

  originalNoteStates.clear();
  originalNoteStates.reserve(owner_.project->getNotes().size());
  for (auto& note : owner_.project->getNotes())
    if (!note.isRest())
      originalNoteStates.push_back(
          {&note, TransformParams::fromNote(note), note.getBakedDeltaPitch(),
           note.getLastNonMacroMidiNote()});
}

void PitchDrawingHandler::sortAnchors()
{
  std::sort(anchors.begin(), anchors.end(),
            [](const Anchor& a, const Anchor& b) { return a.frame < b.frame; });
}

const Note* PitchDrawingHandler::noteAtFrame(int frame) const
{
  if (!owner_.project)
    return nullptr;
  for (const auto& note : owner_.project->getNotes())
    if (!note.isRest() && note.getStartFrame() <= frame && note.getEndFrame() > frame)
      return &note;
  return nullptr;
}

void PitchDrawingHandler::rebuildPreview()
{
  previewMidiCurve = originalMidiCurve;
  if (anchors.empty() || previewMidiCurve.empty())
    return;

  const int size = static_cast<int>(previewMidiCurve.size());
  if (anchors.size() == 1)
  {
    previewMidiCurve[static_cast<size_t>(anchors.front().frame)] =
        anchors.front().midi;
  }
  else
  {
    // A smooth curve through every point (monotone cubic): level only at a
    // peak, a dip and the two ends, so a point on a slope adds no step and
    // the curve never overshoots between two points.
    const size_t count = anchors.size();
    std::vector<float> slope(count - 1), tangent(count, 0.0f);
    for (size_t k = 0; k + 1 < count; ++k)
      slope[k] = (anchors[k + 1].midi - anchors[k].midi) /
                 static_cast<float>(std::max(1, anchors[k + 1].frame - anchors[k].frame));
    for (size_t k = 1; k + 1 < count; ++k)
    {
      if (slope[k - 1] * slope[k] <= 0.0f)
        continue;
      const float before = static_cast<float>(anchors[k].frame - anchors[k - 1].frame);
      const float after = static_cast<float>(anchors[k + 1].frame - anchors[k].frame);
      const float w1 = 2.0f * after + before;
      const float w2 = after + 2.0f * before;
      tangent[k] = (w1 + w2) / (w1 / slope[k - 1] + w2 / slope[k]);
    }
    for (size_t k = 0; k + 1 < count; ++k)
    {
      const auto& left = anchors[k];
      const auto& right = anchors[k + 1];
      const float length = static_cast<float>(std::max(1, right.frame - left.frame));
      for (int frame = left.frame; frame <= right.frame && frame < size; ++frame)
      {
        const float t = static_cast<float>(frame - left.frame) / length;
        const float t2 = t * t, t3 = t2 * t;
        previewMidiCurve[static_cast<size_t>(frame)] =
            (2.0f * t3 - 3.0f * t2 + 1.0f) * left.midi +
            (t3 - 2.0f * t2 + t) * length * tangent[k] +
            (-2.0f * t3 + 3.0f * t2) * right.midi +
            (t3 - t2) * length * tangent[k + 1];
      }
    }
  }

  // Soft edges: the old curve bends towards the first and the last point
  // over about 70 ms inside their notes, instead of jumping to them.
  constexpr int blend = 6;
  const auto bendTowards = [&](const Anchor& anchor, int direction) {
    const Note* note = noteAtFrame(anchor.frame);
    if (!note)
      return;
    for (int step = 1; step <= blend; ++step)
    {
      const int frame = anchor.frame + direction * step;
      if (frame < note->getStartFrame() || frame >= note->getEndFrame() || frame < 0 ||
          frame >= size)
        break;
      const float t = 1.0f - static_cast<float>(step) / static_cast<float>(blend + 1);
      const float weight = t * t * (3.0f - 2.0f * t);
      auto& value = previewMidiCurve[static_cast<size_t>(frame)];
      value = juce::jmap(weight, originalMidiCurve[static_cast<size_t>(frame)], anchor.midi);
    }
  };
  bendTowards(anchors.front(), -1);
  bendTowards(anchors.back(), 1);

  updateAffectedNotePositions();
}

void PitchDrawingHandler::updateAffectedNotePositions()
{
  if (!owner_.project || anchors.empty() || previewMidiCurve.empty())
    return;

  // Start from the exact pre-anchor positions on every preview update, so
  // dragging an anchor or shrinking its range cannot accumulate movement.
  restoreOriginalNoteStates(false);

  const int firstFrame = anchors.front().frame;
  const int lastFrame = anchors.back().frame;
  const auto& audioData = owner_.project->getAudioData();

  for (auto& note : owner_.project->getNotes())
  {
    if (note.isRest() || note.getEndFrame() <= firstFrame ||
        note.getStartFrame() > lastFrame)
      continue;

    const int start = std::max(0, note.getStartFrame());
    const int end = std::min(note.getEndFrame(),
                             static_cast<int>(previewMidiCurve.size()));
    const auto knots = NoteTimeMap::knots(note);
    double sum = 0.0;
    int count = 0;
    for (int frame = start; frame < end; ++frame)
    {
      const auto source = static_cast<size_t>(std::max(0L, std::lround(
          NoteTimeMap::sourceFrameFor(knots, frame))));
      const bool voiced = audioData.voicedMask.empty() ||
                          (source < audioData.voicedMask.size() && audioData.voicedMask[source]);
      if (!voiced || !std::isfinite(previewMidiCurve[static_cast<size_t>(frame)]))
        continue;
      sum += previewMidiCurve[static_cast<size_t>(frame)];
      ++count;
    }

    if (count > 0)
      note.setMidiNote(static_cast<float>(sum / static_cast<double>(count)));
  }

  if (owner_.onPitchEdited)
    owner_.onPitchEdited();
}

void PitchDrawingHandler::applyPreviewToProject()
{
  if (!owner_.project || anchors.empty() || previewMidiCurve.empty())
    return;

  const int firstFrame = anchors.front().frame;
  const int lastFrame = anchors.back().frame;
  auto& project = *owner_.project;
  auto& audioData = project.getAudioData();
  std::vector<Note*> affected;

  for (auto& note : project.getNotes())
  {
    if (note.isRest() || note.getEndFrame() <= firstFrame ||
        note.getStartFrame() > lastFrame)
      continue;

    // Keep the live note center calculated by updateAffectedNotePositions(),
    // but make the per-note transforms neutral before deriving the base curve
    // for the baked preview contour.
    note.setTiltLeft(0.0f);
    note.setTiltRight(0.0f);
    note.resetEdgePitch();
    note.setVibrato(1.0f);
    note.setPitchDrift(1.0f);
    note.setSmoothLeftFrames(0);
    note.setSmoothRightFrames(0);
    note.setDeltaScale(1.0f);
    note.setDeltaOffset(0.0f);
    affected.push_back(&note);
  }

  if (affected.empty())
    return;

  PitchCurveProcessor::rebuildBaseFromNotes(project);
  int dirtyStart = std::numeric_limits<int>::max();
  int dirtyEnd = std::numeric_limits<int>::min();
  for (auto* note : affected)
  {
    const int duration = std::max(0, note->getDurationFrames());
    std::vector<float> bakedDelta(static_cast<size_t>(duration), 0.0f);
    for (int i = 0; i < duration; ++i)
    {
      const int frame = note->getStartFrame() + i;
      if (frame >= 0 && frame < static_cast<int>(previewMidiCurve.size()) &&
          frame < static_cast<int>(audioData.basePitch.size()))
        bakedDelta[static_cast<size_t>(i)] =
            previewMidiCurve[static_cast<size_t>(frame)] -
            audioData.basePitch[static_cast<size_t>(frame)];
    }
    note->setBakedDeltaPitch(NoteTimeMap::storedContour(*note, std::move(bakedDelta)));
    note->markDirty();
    note->markSynthDirty();
    dirtyStart = std::min(dirtyStart, note->getStartFrame());
    dirtyEnd = std::max(dirtyEnd, note->getEndFrame());
  }

  PitchCurveProcessor::rebuildBaseFromNotes(project);
  // Shrinking the stroke restores notes that were in the previous render.
  // Include them once so the waveform follows the restored contours too.
  if (previewDirtyStart >= 0)
    project.markNoteEditDirtyRange(previewDirtyStart, previewDirtyEnd);
  project.markNoteEditDirtyRange(dirtyStart, dirtyEnd);
  previewDirtyStart = dirtyStart;
  previewDirtyEnd = dirtyEnd;
  owner_.invalidateBasePitchCache();
  if (owner_.onPitchEdited)
    owner_.onPitchEdited();
  if (owner_.onPitchPreviewRenderRequested)
    owner_.onPitchPreviewRenderRequested();
}

void PitchDrawingHandler::restoreOriginalNoteStates(bool requestRender)
{
  if (!owner_.project || originalNoteStates.empty())
    return;

  for (const auto& state : originalNoteStates)
  {
    if (!state.note)
      continue;
    state.params.applyToNote(*state.note);
    state.note->setLastNonMacroMidiNote(state.lastNonMacroMidiNote);
    state.note->setBakedDeltaPitch(state.bakedDeltaPitch);
    if (previewDirtyStart >= 0 && state.note->getStartFrame() < previewDirtyEnd &&
        state.note->getEndFrame() > previewDirtyStart)
    {
      state.note->markDirty();
      state.note->markSynthDirty();
    }
  }

  if (!requestRender)
    return;

  PitchCurveProcessor::rebuildBaseFromNotes(*owner_.project);
  if (previewDirtyStart >= 0 && previewDirtyEnd > previewDirtyStart)
    owner_.project->markNoteEditDirtyRange(previewDirtyStart, previewDirtyEnd);
  owner_.invalidateBasePitchCache();
  if (owner_.onPitchEdited)
    owner_.onPitchEdited();
  if (previewDirtyStart >= 0 && owner_.onPitchPreviewRenderRequested)
    owner_.onPitchPreviewRenderRequested();
}

const PitchDrawingHandler::OriginalNoteState*
PitchDrawingHandler::originalStateFor(const Note& note) const
{
  const auto found = std::find_if(
      originalNoteStates.begin(), originalNoteStates.end(),
      [&note](const OriginalNoteState& state) { return state.note == &note; });
  return found != originalNoteStates.end() ? &*found : nullptr;
}

void PitchDrawingHandler::notifyStateChanged()
{
  owner_.updatePitchDrawingConfirmation();
  owner_.repaint();
}
