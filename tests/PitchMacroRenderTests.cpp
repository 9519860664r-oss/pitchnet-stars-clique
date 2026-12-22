#include "../Source/UI/PianoRollWorkspaceView.h"
#include "../Source/UI/Dialogs/QuantizePitchDialog.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Models/ProjectSerializer.h"
#include "TestAssert.h"
#include "../Source/Utils/NaturalPitch.h"
#include <cmath>
#include <iostream>

struct Fixture {
  Project a, b;
  PianoRollComponent roll;
  PianoRollWorkspaceView workspace{roll};
  PitchUndoManager history;
  int renders = 0, commits = 0;
  juce::Component* popup = nullptr;
  explicit Fixture(bool track = true, std::function<void(Note&, Note&)> setup = {}) {
    for (auto* project : {&a, &b}) {
      project->setPitchCenter(0);
      auto& audio = project->getAudioData();
      audio.sampleRate = SAMPLE_RATE;
      audio.f0.assign(50, 440.0f);
      audio.basePitch.assign(50, 60.0f);
      audio.deltaPitch.assign(50, 0.0f);
      audio.melSpectrogram.resize(50);
      audio.voicedMask.assign(50, true);
    }
    a.addNote(Note(5, 25, 60.4f));
    b.addNote(Note(5, 25, 60.7f));
    if (setup) setup(a.getNotes().front(), b.getNotes().front());
    for (auto* project : {&a, &b}) PitchCurveProcessor::rebuildBaseFromNotes(*project);
    roll.setProject(&a);
    roll.setUndoManager(&history);
    workspace.setSize(800, 400);
    workspace.setTrackViewModeAvailable(true);
    workspace.setTrackViewMode(track);
    roll.onPitchPreviewRenderRequested = [&] { ++renders; };
    roll.onPitchEditFinished = [&] { ++renders; };
    roll.onPitchEditCommitted = [&] { ++commits; };
    workspace.getTrackPitchMacroTargets = [&] {
      return std::vector<TrackPitchMacroTarget>{
          {&a, {{0, 50}}, [] { return true; }, {}},
          {&b, {{0, 50}}, [] { return true; },
           [&](bool render) { if (render) ++renders; }, [&] { ++commits; }}};
    };
    open();
  }
  void open() {
    delete popup;
    popup = nullptr;
    workspace.showPitchCenterPopup();
    for (auto* child : workspace.getChildren()) {
      int sliders = 0, buttons = 0;
      for (auto* control : child->getChildren()) {
        sliders += dynamic_cast<juce::Slider*>(control) != nullptr;
        buttons += dynamic_cast<juce::TextButton*>(control) != nullptr;
      }
      if (sliders == 3 && buttons == 2) popup = child;
    }
    CHECK(popup);
  }
  ~Fixture() { delete popup; }
  juce::Slider& slider(const juce::String& title) {
    for (auto* child : popup->getChildren())
      if (auto* s = dynamic_cast<juce::Slider*>(child))
        if (s->getTitle() == title) return *s;
    std::abort();
  }
  juce::Slider& center() { return slider(TR("quantize.pitch_center")); }
  juce::Slider& naturalness() { return slider(TR("quantize.naturalness")); }
  void includeManual(bool include) {
    for (auto* child : popup->getChildren())
      if (auto* toggle = dynamic_cast<juce::ToggleButton*>(child))
        if (toggle->getButtonText() == TR("quantize.include_manual")) {
          toggle->setToggleState(include, juce::dontSendNotification);
          toggle->onClick();
          return;
        }
    CHECK(false);
  }
  void press(bool ok) {
    const auto label = ok ? TR("dialog.ok") : TR("dialog.cancel");
    for (auto* child : popup->getChildren())
      if (auto* button = dynamic_cast<juce::TextButton*>(child))
        if (button->getButtonText() == label) { button->onClick(); return; }
    CHECK(false);
  }
  void drag(float value) {
    center().onDragStart();
    center().setValue(value, juce::sendNotificationSync);
    center().onDragEnd();
  }
};

int main() {
  juce::ScopedJuceInitialiser_GUI gui;
  {
    Fixture f;
    f.center().onDragStart();
    f.center().setValue(100, juce::sendNotificationSync);
    CHECK(f.renders == 0); // Lightweight note/curve preview while held.
    f.center().onDragEnd();
    CHECK(f.renders == 2); // Active and peer regions each render once.
    f.press(true);
    CHECK(f.renders == 2 && f.commits == 2);
    CHECK(f.a.getPitchCenter() == 100 && f.b.getPitchCenter() == 100);
    CHECK(f.history.canUndo());
    f.history.undo();
    CHECK(f.renders == 4);
    CHECK(std::abs(f.a.getNotes()[0].getMidiNote() - 60.4f) < 1e-4f);
    CHECK(std::abs(f.b.getNotes()[0].getMidiNote() - 60.7f) < 1e-4f);
    f.history.redo();
    CHECK(f.renders == 6);
  }
  {
    Fixture f;
    f.drag(100);
    CHECK(f.renders == 2);
    f.press(false);
    CHECK(f.renders == 4 && !f.history.canUndo());
    CHECK(std::abs(f.a.getNotes()[0].getMidiNote() - 60.4f) < 1e-4f);
  }
  {
    Fixture f;
    f.drag(100);
    f.drag(100); // No changed value: no duplicate request.
    CHECK(f.renders == 2);
    f.drag(0); // Returning to the original sound must still render.
    CHECK(f.renders == 4);
    f.press(true);
    CHECK(f.renders == 4 && !f.history.canUndo());
  }
  {
    Fixture f;
    f.center().onDragStart();
    f.center().setValue(100, juce::sendNotificationSync);
    f.press(false); // Cancel an unrendered drag without synthesizing.
    CHECK(f.renders == 0 && !f.history.canUndo());
  }
  {
    Fixture f(false); // Clip Mode renders only its own project on release.
    f.drag(100);
    CHECK(f.renders == 1);
    f.press(true);
    CHECK(f.renders == 1 && f.commits == 1);
    CHECK(std::abs(f.b.getNotes()[0].getMidiNote() - 60.7f) < 1e-4f);
  }
  {
    Fixture f(false, [](Note& a, Note&) {
      a = Note(5, 45, 60.4f);
      a.setOriginalDeltaPitch(std::vector<float>(40, 0.24f));
    });
    f.center().setValue(100, juce::sendNotificationSync);
    CHECK(std::abs(freqToMidi(f.a.getAudioData().f0[25]) - 61.0f) < 0.002f);
    CHECK(std::abs(f.a.getNotes()[0].getBakedDeltaPitch().front() + 0.36f) < 0.002f);
    f.press(false);
  }
  {
    Fixture f(false, [](Note& a, Note&) { a.setDeltaOffset(0.24f); });
    f.center().setValue(100, juce::sendNotificationSync);
    CHECK(f.a.getNotes()[0].getMidiNote() == 60.4f && f.renders == 0);
    f.press(false);
  }
  {
    Fixture f(false, [](Note& a, Note&) {
      a = Note(5, 45, 60.4f);
      a.setOriginalDeltaPitch(std::vector<float>(40, 0.24f));
      EdgePitch edge;
      edge.leftScale = 0;
      a.setEdgePitch(edge);
    });
    const auto original = f.a.getAudioData().f0[9];
    f.drag(100);
    CHECK(std::abs(f.a.getAudioData().f0[9] - original) < 0.002f);
    CHECK(std::abs(freqToMidi(f.a.getAudioData().f0[25]) - 61.0f) < 0.002f);
    f.press(false);
    auto& audio = f.a.getAudioData();
    audio.voicedMask.assign(50, false);
    audio.voicedMask[24] = audio.voicedMask[25] = true;
    CHECK(!NaturalPitch::analyse(f.a.getNotes()[0], audio, std::vector<float>(40)).voiced);
  }
  const auto detuned = [](Note& a, Note& b) {
    a = Note(5, 45, 60.0f);
    b = Note(5, 45, 64.0f);
    a.setOriginalDeltaPitch(std::vector<float>(40, 0.24f));
    b.setOriginalDeltaPitch(std::vector<float>(40, -0.27f));
  };
  {
    // MIDI already centred on both tracks. The audible correction alone
    // must invalidate the audio, with no render while the slider is held.
    Fixture f(true, detuned);
    const auto original = f.a.getAudioData().f0;
    f.center().onDragStart();
    f.center().setValue(100, juce::sendNotificationSync);
    CHECK(f.renders == 0 && f.a.getAudioData().f0 == original);
    f.center().onDragEnd();
    CHECK(f.renders == 2);
    CHECK(std::abs(freqToMidi(f.a.getAudioData().f0[25]) - 60.0f) < 0.002f);
    CHECK(std::abs(freqToMidi(f.b.getAudioData().f0[25]) - 64.0f) < 0.002f);
    CHECK(f.a.getNotes()[0].getOriginalDeltaPitch()[20] == 0.24f);
    f.naturalness().setValue(25, juce::sendNotificationSync);
    CHECK(f.renders == 4);
    const auto preview = f.a.getAudioData().f0;
    CHECK(f.a.getNotes()[0].getPitchNaturalness() == 25);
    f.press(true);
    CHECK(f.commits == 2 && f.renders == 4);
    // Undo remains valid when a split/undo has reallocated the note vector.
    f.a.getNotes().reserve(f.a.getNotes().capacity() + 3);
    f.history.undo();
    CHECK(f.a.getAudioData().f0 == original && !f.a.getNotes()[0].hasBakedDeltaPitch());
    CHECK(f.a.getNotes()[0].getPitchNaturalness() == Note::defaultPitchNaturalness);
    f.history.redo();
    CHECK(f.a.getAudioData().f0 == preview && f.a.getNotes()[0].hasActivePitchCenterLayer());
    CHECK(f.renders == 8);
    f.open();
    CHECK(f.center().getValue() == 100 && f.naturalness().getValue() == 25);
    f.drag(0);
    CHECK(f.a.getAudioData().f0 == original);
    f.drag(100);
    CHECK(f.a.getAudioData().f0 == preview);
    f.press(false);
    CHECK(f.renders == 12 && f.a.getAudioData().f0 == preview);

    juce::MemoryBlock archive;
    CHECK(ProjectSerializer::toBinaryArchive(f.a, archive));
    Project restored;
    CHECK(ProjectSerializer::fromBinaryArchive(restored, archive.getData(), archive.getSize()));
    CHECK(restored.getNotes()[0].hasActivePitchCenterLayer());
    CHECK(restored.getNotes()[0].getPitchNaturalness() == 25);
    CHECK(restored.getNotes()[0].getPitchCenterLayer()->sourceBaked.empty());
    CHECK(restored.getAudioData().f0 == preview);
  }
  {
    Fixture f(false, [detuned](Note& a, Note& b) {
      detuned(a, b);
      a.setBakedDeltaPitch(std::vector<float>(40, 0.19f));
    });
    const auto drawing = f.a.getNotes()[0].getBakedDeltaPitch();
    f.drag(100);
    CHECK(f.renders == 0 && f.a.getNotes()[0].getBakedDeltaPitch() == drawing);
    f.includeManual(true);
    CHECK(f.renders == 1 && f.a.getNotes()[0].hasActivePitchCenterLayer());
    f.includeManual(false);
    CHECK(f.renders == 2 && f.a.getNotes()[0].getPitchCenterMacro() < 0.0f);
    CHECK(f.a.getNotes()[0].getBakedDeltaPitch() == drawing);
    f.includeManual(true);
    f.press(true);
    Project restored;
    CHECK(ProjectSerializer::fromJson(restored, ProjectSerializer::toJson(f.a)));
    CHECK(restored.getNotes()[0].hasActivePitchCenterLayer());
    CHECK(restored.getNotes()[0].getPitchCenterLayer()->sourceBaked == drawing);
    f.open();
    f.drag(0);
    CHECK(f.a.getNotes()[0].getBakedDeltaPitch() == drawing);
    f.press(true);
    CHECK(!f.a.getNotes()[0].hasActivePitchCenterLayer());
  }
  {
    Fixture f(false, [detuned](Note& a, Note& b) {
      detuned(a, b);
      a.setUnisonSourceMidi(61.2f);
      a.setUnisonSourceDelta(a.getOriginalDeltaPitch(), false);
      a.setMidiNoteFromPitchCorrection(60.25f);
      a.setUnisonTarget(60.25f, std::vector<float>(40, 0.1f));
      a.setBakedDeltaPitch(a.getUnisonTargetDelta());
    });
    f.drag(100);
    f.press(true);
    auto& note = f.a.getNotes()[0];
    CHECK(note.hasActivePitchCenterLayer() && note.getPitchCenterLayer()->linked);
    CHECK(std::abs(note.getMidiNote() - 60.0f) < 0.0001f);
    CHECK(note.getUnisonSourceMidi() == 61.2f && note.getUnisonTargetMidi() == 60.25f);
    // The lead changes between our edit and our undo.
    auto moved = note.getBakedDeltaPitch();
    for (auto& value : moved) value += 0.05f;
    note.setUnisonTarget(61.25f, std::vector<float>(40, 0.15f));
    note.setMidiNoteFromPitchCorrection(61.0f);
    note.setBakedDeltaPitch(moved);
    CHECK(note.hasActivePitchCenterLayer());
    f.history.undo();
    CHECK(note.getMidiNote() == 61.25f && note.getBakedDeltaPitch() == note.getUnisonTargetDelta());
    f.history.redo();
    CHECK(note.getMidiNote() == 61.0f && note.hasActivePitchCenterLayer());
    CHECK(std::abs(note.getBakedDeltaPitch()[20] - moved[20]) < 0.0001f);
  }
  {
    Fixture f(false, [](Note& a, Note&) { a = Note(5, 45, 60.0f); });
    f.drag(100);
    f.press(true);
    CHECK(f.renders == 0 && !f.a.getNotes()[0].hasBakedDeltaPitch());
    f.history.undo();
    CHECK(f.renders == 0);
  }
  std::cout << "Pitch macro render tests passed\n";
}
