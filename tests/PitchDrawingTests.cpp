#include "../Source/Models/ProjectSerializer.h"
#include "../Source/Undo/NoteActions.h"
#include "../Source/Undo/PitchDrawingAction.h"
#include "../Source/Utils/Constants.h"
#include "../Source/Models/ProjectTimelineOffset.h"
#include "../Source/Utils/NoteTimeMap.h"
#include "TestAssert.h"
#include "../Source/Plugin/RenderedPitchHistory.h"
#include <cmath>
#include <iostream>

// A capture away from host zero, with a syllable already moved inside
// the note. A drawn peak at output frame 30 must stay there on each render.
static void drawingKeepsCapturePosition() {
    Project project;
    auto& audio = project.getAudioData();
    audio.sampleRate = SAMPLE_RATE;
    audio.waveform.setSize(1, 40 * HOP_SIZE);
    audio.waveform.clear();
    audio.waveform.setSample(0, 10 * HOP_SIZE, 0.75f);
    audio.originalWaveform.makeCopyOf(audio.waveform);
    audio.melSpectrogram.assign(40, std::vector<float>(1, 0));
    audio.f0.assign(40, 440);
    audio.voicedMask.assign(40, true);
    project.addNote(Note(0, 40, 69));
    const double offset = 7.0 * HOP_SIZE / SAMPLE_RATE;
    CHECK(ProjectTimelineOffset::apply(project, offset));
    auto& note = project.getNotes()[0];
    note.setOriginalDeltaPitch(std::vector<float>(40, 0));
    note.setSibilants(2, 2, true);
    note.setWarpAnchors({{0.5f, 0.75f}});
    note.setLastNonMacroMidiNote(68);
    const auto originalMap = NoteTimeMap::knots(note);
    const auto params = TransformParams::fromNote(note);
    std::vector<float> drawn(40);
    for (int i = 0; i < 40; ++i)
        drawn[i] = std::max(0.0f, 1.0f - std::abs(i - 30) / 8.0f);
    const auto stored = NoteTimeMap::storedContour(note, drawn);
    CHECK(stored[20] > 0.9f);
    PitchDrawingAction action(&project, {{&note, params, {}, 68}},
                              {{&note, params, stored, 69}});
    for (int pass = 0; pass < 2; ++pass) {
        action.redo();
        CHECK(audio.deltaPitch[37] > 0.9f);
        CHECK(audio.deltaPitch[27] < 0.01f);
        CHECK(note.getLastNonMacroMidiNote() == 69);
        CHECK(note.getStartFrame() == 7 && note.getEndFrame() == 47);
        CHECK(note.getSrcStartFrame() == 7 && note.getSrcEndFrame() == 47);
        CHECK(audio.timelineOffsetSeconds == offset);
        CHECK(audio.waveform.getNumSamples() == 47 * HOP_SIZE);
        CHECK(audio.waveform.getSample(0, 17 * HOP_SIZE) == 0.75f);
        CHECK(audio.originalWaveform.getSample(0, 17 * HOP_SIZE) == 0.75f);
        for (int i = 7; i < 47; ++i)
            CHECK(NoteTimeMap::sourceFrameFor(originalMap, i) ==
                  NoteTimeMap::sourceFrameFor(NoteTimeMap::knots(note), i));
        action.undo();
        CHECK(note.getLastNonMacroMidiNote() == 68);
        CHECK(audio.deltaPitch[37] == 0.0f);
    }
    note.setEndFrame(57);
    drawn.resize(50);
    CHECK(NoteTimeMap::storedContour(note, drawn) == drawn);
    CHECK(NoteTimeMap::toOutput(drawn, note, 50) == drawn);
}

// Undo keeps an independent manual baseline; redo follows a rebound
// automatic target only when the saved baseline matched the saved pitch.
static void drawingRebasesOnlyThePitchLinkedBaseline() {
    Project project;
    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(10, std::vector<float>(1, 0.0f));
    audio.f0.assign(10, 440.0f);
    audio.voicedMask.assign(10, true);
    project.addNote(Note(0, 10, 60.0f));
    auto& note = project.getNotes()[0];
    note.setUnisonTarget(60.0f, {});
    note.setLastNonMacroMidiNote(58.0f);
    const auto params = TransformParams::fromNote(note);
    PitchDrawingAction action(&project, {{&note, params, {}, 58.0f}},
                              {{&note, params, std::vector<float>(10, 0.25f), 60.0f}});
    note.setUnisonTarget(60.5f, {});
    action.redo();
    CHECK(note.getMidiNote() == 60.5f && note.getLastNonMacroMidiNote() == 60.5f);
    action.undo();
    CHECK(note.getMidiNote() == 60.5f && note.getLastNonMacroMidiNote() == 58.0f);
}

static void drawingHistoryAfterSplit() {
    Project project;
    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(30, std::vector<float>(1, 0));
    audio.f0.assign(30, 440);
    audio.voicedMask.assign(30, true);
    project.addNote(Note(0, 10, 60));
    project.addNote(Note(10, 30, 62));
    project.addNote(Note(10, 30, 64));
    auto& notes = project.getNotes();
    const auto params = TransformParams::fromNote(notes[2]);
    const std::vector<float> contour(20, 0.5f);
    PitchDrawingAction action(&project, {{&notes[2], params, {}, 63}},
                              {{&notes[2], params, contour, 64}});
    action.redo();
    CHECK(notes[2].getBakedDeltaPitch() == contour);

    NoteSplitAction split(&project, notes[0], Note(0, 5, 60), Note(5, 10, 60));
    notes.reserve(notes.capacity() + 1);
    split.redo();
    split.undo();
    CHECK(notes.size() == 3);
    project.clearAllDirty();
    notes[2].setSynthDirty(false);
    action.undo();
    CHECK(!notes[2].hasBakedDeltaPitch() && notes[2].getLastNonMacroMidiNote() == 63);
    CHECK(notes[2].isDirty() && notes[2].isSynthDirty() && project.hasF0DirtyRange());
    notes.reserve(notes.capacity() + 1);
    action.redo();
    CHECK(notes[2].getBakedDeltaPitch() == contour && notes[2].getLastNonMacroMidiNote() == 64);
    CHECK(!notes[1].isDirty() && !notes[1].hasBakedDeltaPitch() && notes[1].getMidiNote() == 62);

    project.clearAllDirty();
    notes[2].setEndFrame(29);
    action.undo();
    CHECK(notes[2].getBakedDeltaPitch() == contour && !project.hasDirtyNotes());
    notes.pop_back();
    action.redo();
    CHECK(!notes[1].hasBakedDeltaPitch() && !project.hasDirtyNotes() && !project.hasF0DirtyRange());
}

static void deferredPitchRestore() {
    auto saved = std::make_shared<Project>();
    auto& source = saved->getAudioData();
    source.waveform.setSize(1, 8192);
    source.waveform.clear();
    source.originalWaveform.makeCopyOf(source.waveform);
    source.waveform.setSample(0, 1536, 0.125f);
    source.deferredMel = std::make_shared<AudioData::DeferredMel>(17);
    source.basePitch.assign(17, 60.f);
    source.deltaPitch.assign(17, 0.f);
    saved->addNote(Note(1, 14, 60));
    saved->clearAllDirty();
    Project edited(*saved);
    auto& audio = edited.getAudioData();
    ProjectSerializer::restoreMel(audio);
    CHECK(!audio.deferredMel && audio.melSpectrogram.size() == 17);
    CHECK(source.melSpectrogram.empty() && source.deferredMel);
    const auto* first = ProjectSerializer::sourceMel(source).data();
    RenderedPitchHistory history;
    history.remember(saved, SynthesisEngineType::Vocoder);
    for (int i = 0; i < 3; ++i) {
        audio.waveform.clear();
        CHECK(history.restore(edited, SynthesisEngineType::Vocoder));
        CHECK(audio.waveform.getSample(0, 1536) == 0.125f);
        CHECK(first == ProjectSerializer::sourceMel(source).data());
    }
    audio.melSpectrogram[0][0] += 1.0f;
    CHECK(!history.restore(edited, SynthesisEngineType::Vocoder));
}

static void exactPitchRestore() {
    deferredPitchRestore();
    RenderedPitchHistory history;
    auto saved = std::make_shared<Project>();
    auto& audio = saved->getAudioData();
    audio.waveform.setSize(2, 128);
    audio.waveform.clear();
    audio.originalWaveform.makeCopyOf(audio.waveform);
    audio.waveform.setSample(1, 88, 0.271f);
    audio.basePitch = {69};
    audio.deltaPitch = {0.125f};
    saved->addNote(Note(0, 1, 69));
    saved->clearAllDirty();
    saved->getNotes()[0].setRenderedEdit(true);
    history.remember(saved, SynthesisEngineType::Psola);
    Project current(*saved);
    auto& note = current.getNotes()[0];
    note.setRenderedEdit(false);
    note.markDirty();
    auto& edited = current.getAudioData();
    edited.waveform.clear();
    edited.deltaPitch[0] = 0.126f;
    CHECK(!history.restore(current, SynthesisEngineType::Psola));
    edited.deltaPitch = audio.deltaPitch;
    edited.basePitch[0] += 1;
    CHECK(!history.restore(current, SynthesisEngineType::Psola));
    edited.basePitch = audio.basePitch;
    CHECK(!history.restore(current, SynthesisEngineType::Vocoder));
    edited.originalWaveform.setSample(0, 0, 1);
    CHECK(!history.restore(current, SynthesisEngineType::Psola));
    edited.originalWaveform.setSample(0, 0, 0);
    CHECK(history.restore(current, SynthesisEngineType::Psola));
    CHECK(edited.waveform.getSample(1, 88) == 0.271f);
    CHECK(note.hasRenderedEdit() && !current.hasDirtyNotes());
    auto preview = std::make_shared<Project>(*saved);
    preview->getAudioData().waveform.setSample(1, 88, -0.125f);
    preview->getAudioData().deltaPitch[0] = 0.5f;
    history.remember(preview, SynthesisEngineType::Psola);
    edited.deltaPitch[0] = 0.5f;
    CHECK(history.restore(current, SynthesisEngineType::Psola));
    CHECK(edited.waveform.getSample(1, 88) == -0.125f);
    edited.deltaPitch[0] = 0.12501f;
    CHECK(history.restore(current, SynthesisEngineType::Psola));
    CHECK(edited.waveform.getSample(1, 88) == 0.271f);
}

int main() {
    exactPitchRestore();
    drawingKeepsCapturePosition();
    drawingRebasesOnlyThePitchLinkedBaseline();
    drawingHistoryAfterSplit();
    Project project;
    Note original(0, 20, 69);
    original.setOriginalDeltaPitch(std::vector<float>(20, 0));
    original.setDeltaPitch(original.getOriginalDeltaPitch());
    project.addNote(original);
    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(20, std::vector<float>(1, 0));
    audio.f0.assign(20, 440);
    audio.basePitch.assign(20, 69);
    audio.deltaPitch.assign(20, 0);
    audio.voicedMask.assign(20, true);
    auto& note = project.getNotes()[0];
    const auto params = TransformParams::fromNote(note);
    const std::vector<float> contour(20, 1.0f);
    PitchDrawingAction action(&project, {{&note, params, {}}},
                            {{&note, params, contour}});
    action.redo();
    CHECK(note.getBakedDeltaPitch() == contour);
    CHECK(!note.isNeutralForOriginalWaveform());
    CHECK(project.hasF0DirtyRange());
    CHECK(std::abs(audio.f0[10] - midiToFreq(70)) < 0.01f);
    action.undo();
    CHECK(note.isNeutralForOriginalWaveform());
    CHECK(note.getOriginalDeltaPitch() == original.getOriginalDeltaPitch());
    CHECK(std::abs(audio.f0[10] - 440) < 0.01f);
    action.redo();
    CHECK(!note.isNeutralForOriginalWaveform());

    Project jsonRestored;
    CHECK(ProjectSerializer::fromJson(jsonRestored,
                                       ProjectSerializer::toJson(project)));
    CHECK(jsonRestored.getNotes()[0].getBakedDeltaPitch() == contour);
    CHECK(!jsonRestored.getNotes()[0].isNeutralForOriginalWaveform());
    for (auto mode : {ProjectSerializer::BinaryArchiveMode::selfContained,
                      ProjectSerializer::BinaryArchiveMode::hostBackedARA}) {
        juce::MemoryBlock archive;
        CHECK(ProjectSerializer::toBinaryArchive(project, archive, mode));
        Project restored;
        CHECK(ProjectSerializer::fromBinaryArchive(restored, archive.getData(), archive.getSize()));
        CHECK(restored.getNotes()[0].getBakedDeltaPitch() == contour);
        CHECK(!restored.getNotes()[0].isNeutralForOriginalWaveform());
    }
    std::cout << "Pitch drawing undo/redo, neutrality and persistence passed\n";
}
