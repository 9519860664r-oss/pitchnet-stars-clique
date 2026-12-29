#include "../Source/UI/PianoRollComponent.h"
#include "../Source/UI/ToolbarComponent.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/UI/PianoRoll/NoteSplitter.h"
#include "TestAssert.h"
#include <iostream>

static juce::MouseEvent event(juce::Component& source, juce::Point<float> point,
    int modifiers = juce::ModifierKeys::leftButtonModifier) {
  return {juce::Desktop::getInstance().getMainMouseSource(), point,
      juce::ModifierKeys(modifiers), 1.0f, 0, 0, 0, 0,
      &source, &source, juce::Time::getCurrentTime(), point, juce::Time::getCurrentTime(), 1, true};
}

static void recordOwnsReRecord()
{
  ToolbarComponent toolbar;
  toolbar.setSize(1200, 80);
  toolbar.setRecordControlVisible(true);
  juce::Button* record = nullptr;
  for (auto* child : toolbar.getChildren())
    if (child->getComponentID() == "skin-keep-colours")
      record = dynamic_cast<juce::Button*>(child);
  CHECK(record != nullptr && record->isVisible());

  int captureAll = 0;
  int replacements = 0;
  toolbar.onToggleRecord = [&](bool) { ++captureAll; };
  toolbar.onCaptureReplacement = [&] { ++replacements; };
  const auto normalBounds = record->getBounds();
  const int children = toolbar.getNumChildComponents();
  toolbar.setCaptureReplacement(true, false, "track-1");
  CHECK(toolbar.getNumChildComponents() == children && record->getBounds() == normalBounds);
  toolbar.buttonClicked(record);
  CHECK(captureAll == 1 && replacements == 0);

  juce::MouseListener& recordInput = *record;
  recordInput.mouseDown(event(*record, {10, 10}, juce::ModifierKeys::rightButtonModifier));
  CHECK(juce::PopupMenu::dismissAllActiveMenus());
  recordInput.mouseUp(event(*record, {10, 10}, 0));
  CHECK(captureAll == 1 && replacements == 0);

  toolbar.setCaptureReplacement(false, true, "track-1");
  CHECK(record->getToggleState());
  toolbar.buttonClicked(record);
  CHECK(captureAll == 1 && replacements == 1);
}

static void dragSurvivesSplit(bool multiple) {
  Project project;
  auto& notes = project.getNotes();
  auto& f0 = project.getAudioData().f0;
  f0.assign(50, 220.0f);
  project.addNote(Note(3, 20, 60.0f));
  project.addNote(Note(20, 40, 64.0f));
  notes[0].setUnisonSourceMidi(60.0f);
  notes[0].setUnisonTarget(61.0f, {});
  notes[0].setMidiNoteFromPitchCorrection(61.0f);
  PitchUndoManager history;
  const std::vector<F0FrameEdit> frames{{7, 220.0f, 233.0f}};
  int updates = 0;
  std::unique_ptr<UndoableAction> drag;
  if (multiple) {
    drag = std::make_unique<MultiNotePitchDragAction>(
        project, std::vector<Note*>{&notes[0], &notes[1]}, std::vector<float>{61, 64}, 1.0f, frames,
        std::vector<float>{notes[0].getLastNonMacroMidiNote(), notes[1].getLastNonMacroMidiNote()},
        [&](const std::vector<Note*>& resolved) {
          CHECK(resolved.size() == 2 && resolved[0] == &notes[0] && resolved[1] == &notes[1]);
          ++updates;
        });
  } else {
    drag = std::make_unique<NotePitchDragAction>(
        project, &notes[0], 61.0f, 62.0f, frames, notes[0].getLastNonMacroMidiNote(),
        [&](Note* resolved) { CHECK(resolved == &notes[0]); ++updates; });
  }
  drag->redo();
  history.addAction(std::move(drag));
  CHECK(notes[0].getMidiNote() == 62.0f && f0[7] == 233.0f);
  NoteSplitter splitter;
  splitter.setProject(&project);
  splitter.setUndoManager(&history);
  CHECK(splitter.splitNoteAtFrame(&notes.front(), 10));
  notes.reserve(notes.capacity() + 1);
  history.undo();
  CHECK(notes.size() == 2 && notes[0].getMidiNote() == 62.0f);
  // The lead changes between undoing the split and undoing the drag.
  notes[0].setUnisonTarget(61.5f, {});
  notes[0].setMidiNoteFromPitchCorrection(62.5f);
  notes[0].setAlignSource(3, 20, {});
  notes[0].setAlignTarget(5, 22, {});
  notes[0].setStartFrame(6);
  notes[0].setEndFrame(22);
  CHECK(history.undo());
  CHECK(updates == 2 && notes[0].getMidiNote() == 61.5f && notes[1].getMidiNote() == 64.0f);
  CHECK(notes[0].getStartFrame() == 6 && f0[7] == 220.0f);
  notes.reserve(notes.capacity() + 1);
  CHECK(history.redo());
  CHECK(updates == 3 && notes[0].getMidiNote() == 62.5f && f0[7] == 233.0f);
  CHECK(notes[1].getMidiNote() == (multiple ? 65.0f : 64.0f));
  // A replacement source must not receive a stale MIDI or F0 patch.
  notes[multiple ? 1 : 0].setSrcStartFrame(1);
  history.undo();
  CHECK(updates == 3 && notes[0].getMidiNote() == 62.5f && f0[7] == 233.0f);
}

// Undo gives back what Correct Pitch starts from, not just the pitch.
static void undoKeepsTheSungPitch()
{
  Project project;
  project.getAudioData().f0.assign(50, 220.0f);
  project.addNote(Note(3, 20, 60.3f));
  auto& note = project.getNotes().front();
  note.setMidiNoteFromPitchCorrection(60.0f);
  NotePitchDragAction drag(project, &note, 60.0f, 62.0f, {}, note.getLastNonMacroMidiNote());
  drag.redo();
  CHECK(note.getMidiNote() == 62.0f && note.getLastNonMacroMidiNote() == 62.0f);
  drag.undo();
  CHECK(note.getMidiNote() == 60.0f && note.getLastNonMacroMidiNote() == 60.3f);
  MultiNoteSnapToSemitoneAction snap(project, {&note}, {60.0f}, {0.0f}, {64.0f});
  snap.redo();
  snap.undo();
  CHECK(note.getMidiNote() == 60.0f && note.getLastNonMacroMidiNote() == 60.3f);
}

// Merging takes out the right-hand note, whatever else begins there.
static void mergeRemovesTheRightNote()
{
  Project project;
  project.getAudioData().f0.assign(60, 220.0f);
  project.getAudioData().basePitch.assign(60, 57.0f);
  project.getAudioData().deltaPitch.assign(60, 0.0f);
  Note other(20, 28, 72.0f);
  other.setSrcStartFrame(48);
  other.setSrcEndFrame(56);
  project.getNotes() = {other, Note(3, 20, 60.0f), Note(20, 40, 60.0f)};
  auto& notes = project.getNotes();
  NoteSplitter splitter;
  splitter.setProject(&project);
  CHECK(splitter.mergeNotes(&notes[1], &notes[2]));
  CHECK(notes.size() == 2 && notes[0].getMidiNote() == 72.0f);
  CHECK(notes[1].getStartFrame() == 3 && notes[1].getEndFrame() == 40);
}

static void mutedNoteRemembersItsLevel()
{
  Note note(0, 10, 60.0f);
  note.setVolumeDb(-6.0f);
  note.setVolumeDb(NoteGainCurve::kDeletedNoteDb);
  note.setVolumeDb(NoteGainCurve::kDeletedNoteDb);
  CHECK(note.getUnmutedVolumeDb() == -6.0f);
  // Moved by a macro is not moved by hand.
  CHECK(!note.isHandTimed());
  note.setStartFrame(2);
  CHECK(note.isHandTimed());
  note.setMacroStartFrame(2);
  CHECK(!note.isHandTimed());
  note.setStartFrame(3);
  CHECK(note.isHandTimed());
}

// Exercise the same up/down and Shift+arrow entry point as the piano roll.
static void keyboardHistoryAcrossTracks()
{
    Project a, b;
    for (auto* p : {&a, &b}) {
        p->getAudioData().f0.assign(50, 440.0f);
        p->getAudioData().basePitch.assign(50, 69.0f);
        p->getAudioData().deltaPitch.assign(50, 0.0f);
        p->addNote(Note(4, 16, 60));
        p->addNote(Note(4, 16, 64));
    }
    PitchUndoManager history;
    PianoRollComponent roll;
    roll.setProject(&a);
    roll.setUndoManager(&history);
    roll.setTrackViewMode(true);
    bool alive = true;
    int otherRenders = 0;
    roll.getTrackEditTargets = [&] {
        return std::vector<TrackPitchMacroTarget>{
           {&a, {}, [] { return true; }, {}},
           {&b, {}, [&] { return alive; }, [&](bool r) { if (r) ++otherRenders; }},
           {&b, {}, [&] { return alive; }, {}}}; // duplicate should not move twice
    };
    for (auto* p : {&a, &b}) {
        auto& n = p->getNotes()[1];
        n.setSelected(true);
        n.setMidiNoteFromPitchCorrection(64.5f); // manual baseline was 64
    }
    const auto up = juce::KeyPress(juce::KeyPress::upKey, {}, 0);
    const auto octaveDown = juce::KeyPress(juce::KeyPress::downKey, juce::ModifierKeys::shiftModifier, 0);
    CHECK(roll.keyPressed(up));
    CHECK(otherRenders == 1 && a.getNotes()[1].getMidiNote() == 65.5f);
    CHECK(b.getNotes()[1].getMidiNote() == 65.5f && history.canUndo());
    for (auto* p : {&a, &b})
        p->getNotes().reserve(p->getNotes().capacity() + 5); // split + merge may relocate notes
    const auto& an = a.getNotes()[1];
    CHECK(history.undo() && !history.canUndo());
    CHECK(an.getMidiNote() == 64.5f && an.getLastNonMacroMidiNote() == 64);
    CHECK(b.getNotes()[1].getMidiNote() == 64.5f && otherRenders == 2);
    CHECK(a.getNotes()[0].getMidiNote() == 60 && b.getNotes()[0].getMidiNote() == 60);
    CHECK(history.redo() && an.getMidiNote() == 65.5f && otherRenders == 3);
    CHECK(roll.keyPressed(octaveDown));
    CHECK(an.getMidiNote() == 53.5f && b.getNotes()[1].getMidiNote() == 53.5f);
    // A removed track is not dereferenced or scheduled during undo/redo.
    alive = false;
    CHECK(history.undo() && an.getMidiNote() == 65.5f && otherRenders == 4);
    CHECK(history.redo() && an.getMidiNote() == 53.5f && otherRenders == 4);
    // No history entry on a clamped move, or on a locked track.
    a.getNotes()[1].setMidiNote(MAX_MIDI_NOTE);
    CHECK(!roll.keyPressed(up));
    roll.setOwnTrackEditable(false);
    CHECK(!roll.keyPressed(octaveDown));
}

int main() {
  juce::ScopedJuceInitialiser_GUI gui;
  recordOwnsReRecord();
  keyboardHistoryAcrossTracks();
  {
    Project project;
    project.addNote(Note(2, 19, 60.0f));
    auto& notes = project.getNotes();
    bool valid = true;
    MultiNoteMidiNudgeAction action(project, {&notes.front()}, {60}, {61}, {}, [&] { return valid; });
    action.redo();
    notes.reserve(notes.capacity() + 1);
    action.undo();
    CHECK(notes.front().getMidiNote() == 60.0f);
    action.redo();
    CHECK(notes.front().getMidiNote() == 61.0f);
    valid = false;
    action.undo();
    CHECK(notes.front().getMidiNote() == 61.0f);
  }
  dragSurvivesSplit(false);
  dragSurvivesSplit(true);
  undoKeepsTheSungPitch();
  mergeRemovesTheRightNote();
  mutedNoteRemembersItsLevel();
  Project a, b;
  for (auto* project : {&a, &b}) {
    project->getAudioData().sampleRate = SAMPLE_RATE;
    project->getAudioData().f0.assign(50, 440.0f);
    project->getAudioData().basePitch.assign(50, 88.0f);
    project->getAudioData().deltaPitch.assign(50, 0.0f);
    project->addNote(Note(3, 20, 88));
  }
  PianoRollComponent roll;
  PitchUndoManager history;
  roll.setSize(800, 400);
  roll.setProject(&a);
  roll.setUndoManager(&history);
  roll.setTrackViewMode(true);
  a.getNotes()[0].setSelected(true);
  roll.setEnabled(false);
  CHECK(!roll.transposeSelected(2));
  CHECK(a.getNotes()[0].getMidiNote() == 88.0f);
  roll.setEnabled(true);
  a.getNotes()[0].setSelected(false);
  roll.setScrollX(0); roll.setScrollY(0);
  auto regions = std::make_shared<std::vector<MainViewRegionPreview>>();
  MainViewRegionPreview first;
  first.active = true; first.sourceProject = &a; first.startSeconds = 0; first.endSeconds = 0.5;
  regions->push_back(first);
  MainViewRegionPreview second;
  second.project = std::make_shared<Project>(b);
  second.sourceProject = &b; second.startSeconds = 1; second.endSeconds = 1.5;
  second.projectHostOffsetSeconds = 1;
  regions->push_back(second);
  roll.setRegionPreviews(regions);
  bool bAlive = true;
  int aRenders = 0, bRenders = 0;
  roll.onPitchEditFinished = [&] { ++aRenders; };
  roll.getTrackEditTargets = [&] {
    return std::vector<TrackPitchMacroTarget>{
        {&a, {{0, 50}}, [] { return true; }, {}},
        {&b, {{0, 50}}, [&] { return bAlive; }, [&](bool render) { if (render) ++bRenders; }}};
  };
  const float h = roll.getPixelsPerSemitone();
  const float header = PianoRollComponent::headerHeight;
  // A newly focused region can be published before its analysis completes.
  // Its canvas then gains notes, but selection must also receive the new
  // source binding without recreating the component/editor.
  (*regions)[0].sourceProject = nullptr;
  roll.setRegionPreviews(regions);
  CHECK(roll.beginTrackGesture(event(roll, {31, header + 1})));
  roll.updateTrackGesture(event(roll, {220, header + 3*h}));
  roll.finishTrackGesture();
  CHECK(!a.getNotes()[0].isSelected());
  a.getNotes()[0].setSelected(false);
  b.getNotes()[0].setSelected(false);
  auto analyzedRegions = std::make_shared<std::vector<MainViewRegionPreview>>(*regions);
  (*analyzedRegions)[0].sourceProject = &a;
  roll.setRegionPreviews(analyzedRegions);
  CHECK(roll.beginTrackGesture(event(roll, {31, header + 1})));
  roll.updateTrackGesture(event(roll, {220, header + 3*h}));
  roll.finishTrackGesture();
  CHECK(a.getNotes()[0].isSelected() && b.getNotes()[0].isSelected());
  CHECK(second.project->getNotes()[0].isSelected());
  CHECK(!history.canUndo());
  const float x = PianoRollComponent::pianoKeysWidth + framesToSeconds(10) * roll.getPixelsPerSecond();
  CHECK(roll.beginTrackGesture(event(roll, {x, header + 1.5f*h})));
  roll.updateTrackGesture(event(roll, {x, header + 0.5f*h}));
  roll.finishTrackGesture();
  CHECK(a.getNotes()[0].getMidiNote() == 89 && b.getNotes()[0].getMidiNote() == 89);
  CHECK(history.getUndoName() == "Drag Track Notes");
  CHECK(aRenders == 1 && bRenders == 1);
  NoteSplitter splitter;
  splitter.setProject(&a);
  splitter.setUndoManager(&history);
  CHECK(splitter.splitNoteAtFrame(&a.getNotes().front(), 10));
  a.getNotes().reserve(a.getNotes().capacity() + 1);
  b.getNotes().reserve(b.getNotes().capacity() + 1);
  history.undo();
  CHECK(a.getNotes().size() == 1 && history.getUndoName() == "Drag Track Notes");
  bAlive = false;
  history.undo();
  CHECK(a.getNotes()[0].getMidiNote() == 88 && b.getNotes()[0].getMidiNote() == 89);
  CHECK(bRenders == 1);
  history.redo();
  CHECK(a.getNotes()[0].getMidiNote() == 89);
  // A note in an overlapping peer region must get hover/tools even when
  // the bound region covers that same timeline position at another pitch.
  bAlive = true;
  a.getNotes()[0].setMidiNote(88);
  b.getNotes()[0].setMidiNote(86);
  auto peers = std::make_shared<std::vector<MainViewRegionPreview>>(*analyzedRegions);
  (*peers)[0].key = "a";
  (*peers)[0].active = true;
  (*peers)[0].project = std::make_shared<Project>(a);
  (*peers)[1].key = "b";
  (*peers)[1].active = false;
  (*peers)[1].startSeconds = 0;
  (*peers)[1].endSeconds = 0.5;
  (*peers)[1].projectHostOffsetSeconds = 0;
  (*peers)[1].project = std::make_shared<Project>(b);
  roll.setRegionPreviews(peers);
  juce::String routed;
  roll.onInactiveRegionClicked = [&](const juce::String& key) {
    routed = key;
    roll.setProject(key == "a" ? &a : &b);
    roll.setTimelineDisplayOffset(0);
    (*peers)[0].active = key == "a";
    (*peers)[1].active = key == "b";
    roll.setRegionPreviews(peers);
  };
  roll.mouseMove(event(roll, {x, header + 3.5f*h}, 0));
  CHECK(routed == "b" && roll.getProject() == &b);
  // Hover returns to A without a selection/activation click.
  roll.mouseMove(event(roll, {x, header + 1.5f*h}, 0));
  CHECK(routed == "a" && roll.getProject() == &a);
  // Flags affect only routing metadata, not which overlapping note can be hit.
  (*peers)[0].active = false;
  (*peers)[1].active = true;
  roll.setRegionPreviews(peers);
  routed.clear();
  roll.mouseMove(event(roll, {x, header + 3.5f*h}, 0));
  CHECK(routed == "b");
  // Clip Mode retains its existing local hover behavior.
  roll.setTrackViewMode(false);
  roll.setProject(&a);
  routed.clear();
  roll.mouseMove(event(roll, {x, header + 3.5f*h}, 0));
  CHECK(routed.isEmpty() && roll.getProject() == &a);
  std::cout << "Track gesture tests passed\n";
}
