#include "../Source/Utils/PitchToolOperations.h"
#include "../Source/Utils/Constants.h"
#include "../Source/Utils/TransformParams.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/Undo/NoteActions.h"
#include "../Source/Undo/PitchToolAction.h"
#include "../Source/Undo/DoubleNoteAction.h"
#include "../Source/UI/PianoRoll/NoteSplitter.h"
#include "../Source/UI/PianoRollComponent.h"
#include "../Source/UI/PianoRoll/PitchToolController.h"
#include "TestAssert.h"
#include <cmath>
#include <iostream>
#include <numeric>

static void testBoundaryControls() {
    Project project;
    auto& audio = project.getAudioData();
    audio.waveform.setSize(1, 101 * HOP_SIZE);
    audio.waveform.clear();
    audio.melSpectrogram.assign(101, std::vector<float>(1, 0.0f));
    audio.f0.assign(101, 220.0f);
    audio.voicedMask.assign(101, true);
    project.addNote(Note(0, 101, 86));
    auto& note = project.getNotes().front();
    note.setSelected(true);
    note.setSynthDirty(false);
    note.setOriginalDeltaPitch(std::vector<float>(101, 0.5f));
    PitchCurveProcessor::rebuildBaseFromNotes(project);
    const auto original = note.getEdgePitch();
    const auto f0 = audio.f0;
    const auto delta = audio.deltaPitch;
    PitchUndoManager history;
    PianoRollComponent roll;
    roll.setSize(800, 400);
    roll.setProject(&project);
    roll.setUndoManager(&history);
    roll.setScrollX(0);
    roll.setScrollY(0);
    int renders = 0, commits = 0;
    roll.onPitchEditFinished = [&] { ++renders; };
    roll.onPitchEditCommitted = [&] { ++commits; };
    const auto checkClean = [&] {
        CHECK(!note.isDirty() && !note.isSynthDirty() && !project.hasF0DirtyRange());
        CHECK(note.isNeutralForOriginalWaveform() && !note.hasRenderedEdit());
        CHECK(audio.f0 == f0 && audio.deltaPitch == delta && renders == 0);
    };

    // Exercise the actual Shift+wheel dispatch and its two undo directions.
    roll.hoverSelectedNote(0, 6);
    CHECK(roll.probeShiftWheel(0.25f));
    CHECK(std::abs(note.getEdgePitch().leftFade - 0.20f) < 1.e-6f);
    CHECK(note.getEdgePitch().rightFade == original.rightFade);
    CHECK(project.isModified() && commits == 1 && history.canUndo());
    checkClean();
    project.setModified(false);
    CHECK(!history.undo() && note.getEdgePitch() == original);
    CHECK(project.isModified() && commits == 2 && history.canRedo());
    CHECK(!history.redo() && commits == 3);
    roll.hoverSelectedNote(0, 7);
    CHECK(roll.probeShiftWheel(-0.25f));
    CHECK(std::abs(note.getEdgePitch().rightFade - 0.12f) < 1.e-6f);
    CHECK(roll.resetHoveredControl(7));
    CHECK(note.getEdgePitch().rightFade == original.rightFade && commits == 5);
    checkClean();

    // A held wheel and a horizontal move form one undoable gesture.
    CoordinateMapper mapper;
    PitchToolHandles handles;
    handles.updateHandles({&note}, mapper);
    const auto left = handles.getHandle(6);
    const auto start = left.bounds.getCentre();
    PitchToolController controller;
    controller.setProject(&project);
    controller.onPitchEditFinished = roll.onPitchEditFinished;
    controller.onEdgeLayoutEdited = roll.onPitchEditCommitted;
    const auto before = note.getEdgePitch();
    CHECK(controller.mouseDown(start, handles, {&note}));
    CHECK(controller.mouseDrag(start.translated(5, 0), false, mapper));
    const auto moved = note.getEdgePitch();
    CHECK(moved.leftBoundary > before.leftBoundary && moved.rightBoundary == before.rightBoundary);
    CHECK(controller.mouseDrag(start.translated(8, 0), true, mapper));
    CHECK(controller.adjustFade(left, 0.04f, &history));
    CHECK(note.getEdgePitch().leftBoundary == moved.leftBoundary && commits == 5);
    checkClean();
    CHECK(controller.mouseUp(&history));
    const auto after = note.getEdgePitch();
    CHECK(after.leftFade > before.leftFade && commits == 6);
    CHECK(!history.undo() && note.getEdgePitch() == before);
    CHECK(!history.redo() && note.getEdgePitch() == after && commits == 8);
    checkClean();

    juce::MemoryBlock archive;
    Project reopened;
    CHECK(ProjectSerializer::toBinaryArchive(project, archive));
    CHECK(ProjectSerializer::fromBinaryArchive(reopened, archive.getData(), archive.getSize()));
    CHECK(reopened.getNotes().size() == 1 && reopened.getNotes().front().getEdgePitch() == after);
    CHECK(!reopened.markEditedNotesForResynthesis());

    // An active control must still ignore clicks, clamped ticks and gestures
    // that return to the starting value, even while a render is pending.
    auto active = after;
    active.leftScale = 0.0f;
    active.leftFade = 0.01f;
    note.setEdgePitch(active);
    PitchCurveProcessor::rebuildBaseFromNotes(project);
    const auto shaped = audio.deltaPitch;
    history.clear();
    project.setModified(false);
    handles.updateHandles({&note}, mapper);
    CHECK(controller.mouseDown(handles.getHandle(6).bounds.getCentre(), handles, {&note}));
    CHECK(controller.mouseUp(&history));
    CHECK(controller.adjustFade(left, -0.04f, &history));
    const auto slope = handles.getHandle(0).bounds.getCentre();
    CHECK(controller.mouseDown(slope, handles, {&note}));
    CHECK(controller.mouseDrag(slope.translated(0, 3), false, mapper));
    CHECK(audio.deltaPitch != shaped);
    CHECK(controller.mouseDrag(slope, false, mapper));
    CHECK(controller.mouseUp(&history));
    CHECK(note.getEdgePitch() == active && audio.deltaPitch == shaped);
    CHECK(!project.hasF0DirtyRange() && !note.isDirty() && !note.isSynthDirty());
    CHECK(!project.isModified() && !history.canUndo() && renders == 0 && commits == 8);
    project.setF0DirtyRange(27, 29);
    note.markDirty();
    note.markSynthDirty();
    CHECK(controller.adjustFade(left, -0.04f, &history));
    CHECK(project.getF0DirtyRange() == std::make_pair(27, 29));
    CHECK(note.isDirty() && note.isSynthDirty() && renders == 0 && !history.canUndo());
    project.clearAllDirty();
    note.setSynthDirty(false);

    // An audible slope still changes the curve and requests rendering on undo.
    CHECK(controller.adjustFade(left, 0.04f, &history));
    CHECK(renders == 1 && commits == 8 && audio.deltaPitch != shaped);
    CHECK(note.isDirty() && note.isSynthDirty() && project.hasF0DirtyRange());
    CHECK(history.undo() && note.getEdgePitch() == active && audio.deltaPitch == shaped);
}

static void testCoincidentBoundaryHistory() {
    Project project;
    project.addNote(Note(10, 20, 60));
    project.addNote(Note(10, 20, 63));
    auto& notes = project.getNotes();
    PitchToolController controller;
    controller.setProject(&project);
    PitchUndoManager history;
    int commits = 0;
    controller.onEdgeLayoutEdited = [&] { ++commits; };
    const PitchToolHandles::Handle right{PitchToolHandles::HandleType::BoundaryRight, {}, &notes[1]};
    CHECK(controller.adjustFade(right, -0.04f, &history));
    const auto edit = notes[1].getEdgePitch();
    CHECK(edit != EdgePitch{} && notes[0].getEdgePitch() == EdgePitch{});
    notes.reserve(notes.capacity() + 1);
    CHECK(!history.undo() && notes[1].getEdgePitch() == EdgePitch{});
    CHECK(!history.redo() && notes[1].getEdgePitch() == edit);
    CHECK(notes[0].getEdgePitch() == EdgePitch{} && commits == 3);

    // The lead's automatic timing is outside the double's own undo stack.
    notes[1].setAlignSource(10, 20, {});
    notes[1].setStartFrame(12);
    notes[1].setEndFrame(22);
    CHECK(!history.undo() && notes[1].getEdgePitch() == EdgePitch{});
    CHECK(notes[1].getStartFrame() == 12 && notes[1].getEndFrame() == 22);
    CHECK(!history.redo() && notes[1].getEdgePitch() == edit);
    PitchUndoTarget aligned(&project, &notes[1]);
    notes[1].setStartFrame(10);
    notes[1].setEndFrame(20);
    notes[1].clearAlignSource();
    CHECK(aligned.resolve(project) == &notes[1]);
    notes[1].setSrcStartFrame(9);
    CHECK(aligned.resolve(project) == nullptr);
    notes[1].setSrcStartFrame(10);
    CHECK(commits == 5);

    // A changed or missing slot cannot fall back to another coincident note.
    notes[1].setEndFrame(21);
    CHECK(!history.undo() && notes[1].getEdgePitch() == edit);
    notes.pop_back();
    CHECK(!history.redo() && notes[0].getEdgePitch() == EdgePitch{} && commits == 5);
}

static void testSplitLinkedNote() {
    Project project;
    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(100, std::vector<float>(1, 0.0f));
    audio.voicedMask.assign(100, true);
    Note note(10, 50, 60.0f);
    note.setStartFrame(20);
    note.setEndFrame(80);
    note.setAlignSource(10, 50, {});
    note.setAlignTarget(18, 78, {{0.5f, 0.25f}});
    note.setWarpAnchors({{0.5f, 0.25f}});
    note.setUnisonSourceMidi(60.0f);
    std::vector<float> source(40), automatic(60);
    for (size_t i = 0; i < source.size(); ++i) source[i] = i * 0.001f;
    for (size_t i = 0; i < automatic.size(); ++i) automatic[i] = i * 0.002f;
    auto baked = automatic;
    baked[22] += 0.25f;
    note.setOriginalDeltaPitch(source);
    note.setUnisonSourceDelta(source, true);
    note.setUnisonTarget(61.0f, automatic, true);
    note.setBakedDeltaPitch(baked);
    note.setMidiNote(61.15f);
    note.setDoubleLocked(true);
    project.addNote(note);
    PitchUndoManager history;
    NoteSplitter splitter;
    splitter.setProject(&project);
    splitter.setUndoManager(&history);
    auto& notes = project.getNotes();
    CHECK(splitter.splitNoteAtFrame(&notes[0], 35));
    CHECK(notes.size() == 2);
    CHECK(notes[0].getSrcEndFrame() == 30 && notes[1].getSrcStartFrame() == 30);
    CHECK(notes[0].getAlignSourceEnd() == 30 && notes[1].getAlignSourceStart() == 30);
    CHECK(notes[0].getAlignTargetEnd() == 33 && notes[1].getAlignTargetStart() == 33);
    CHECK(notes[0].getUnisonTargetDelta().size() == 15 && notes[1].getUnisonTargetDelta().size() == 45);
    CHECK(notes[1].getUnisonTargetDelta().front() == automatic[15]);
    CHECK(notes[1].getBakedDeltaPitch()[7] == baked[22]);
    CHECK(notes[1].getUnisonSourceDelta().front() == source[20]);
    for (const auto& part : notes) {
        CHECK(part.isDoubleLocked() && part.hasUnisonSource() && part.hasLegacyUnisonTarget());
        CHECK(part.getUnisonSourceWasBaked() && part.getUnisonSourceDelta().size() == 20);
        CHECK(part.getMidiNote() == 61.15f && part.getUnisonTargetMidi() == 61.0f);
        CHECK(part.getWarpAnchors().empty() && part.getAlignTargetAnchors().empty());
    }
    DoubleNoteAction reset(project, notes[1], DoubleNoteAction::Mode::Reset, "Reset");
    reset.redo();
    CHECK(notes[0].isDoubleLocked() && !notes[1].isDoubleLocked());
    CHECK(notes[0].getMidiNote() == 61.15f && notes[1].getMidiNote() == 61.0f);
    CHECK(notes[1].getBakedDeltaPitch() == notes[1].getUnisonTargetDelta());
    CHECK(notes[1].getStartFrame() == 33 && notes[1].getEndFrame() == 78);
    reset.undo();
    CHECK(notes[1].isDoubleLocked() && notes[1].getStartFrame() == 35);
    CHECK(notes[1].getBakedDeltaPitch()[7] == baked[22]);
    history.undo();
    CHECK(notes.size() == 1 && notes.front().isDoubleLocked());
    CHECK(notes.front().getUnisonTargetDelta() == automatic && notes.front().getBakedDeltaPitch() == baked);
    history.redo();
    CHECK(notes.size() == 2 && notes[1].isDoubleLocked() && notes[1].getBakedDeltaPitch()[7] == baked[22]);
    CHECK(splitter.mergeNotes(&notes[0], &notes[1]));
    CHECK(notes.size() == 1 && notes.front().isDoubleLocked());
    CHECK(notes[0].getUnisonSourceDelta() == source && notes[0].getUnisonTargetDelta() == automatic);
    CHECK(notes[0].getBakedDeltaPitch() == baked && notes[0].getWarpAnchors() == note.getWarpAnchors());
    CHECK(notes[0].getAlignTargetAnchors() == note.getAlignTargetAnchors());
    history.undo();
    CHECK(notes.size() == 2);
    notes[1].setDoubleLocked(false);
    notes[1].setStartFrame(37);
    notes[1].setAlignTarget(35, 78, {});
    history.redo();
    CHECK(notes.size() == 1 && notes[0].getUnisonTargetDelta() == automatic);
}

static void testPitchHistoryAfterSplit() {
    Project project;
    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(30, std::vector<float>(1, 0));
    audio.f0.assign(30, 440);
    audio.voicedMask.assign(30, true);
    project.addNote(Note(0, 10, 60));
    project.addNote(Note(10, 30, 62));
    project.addNote(Note(10, 30, 64));
    auto& notes = project.getNotes();
    Note foreign(0, 30, 65);
    const auto before = TransformParams::fromNote(notes[2]);
    auto after = before;
    after.pitchDrift = 0.25f;
    after.edgePitch.leftScale = 0.5f;
    int changes = 0;
    PitchToolAction action(&project, {nullptr, &foreign, &notes[2]},
                           {{}, {}, before}, {{}, {}, after}, [&](int start, int end) {
        CHECK(start == 10 && end == 30);
        ++changes;
    });
    action.redo();
    CHECK(TransformParams::fromNote(notes[2]) == after);

    NoteSplitAction split(&project, notes[0], Note(0, 5, 60), Note(5, 10, 60));
    notes.reserve(notes.capacity() + 1);
    split.redo();
    split.undo();
    CHECK(notes.size() == 3);
    project.clearAllDirty();
    notes[2].setSynthDirty(false);
    action.undo();
    CHECK(TransformParams::fromNote(notes[2]) == before && changes == 2);
    CHECK(notes[2].isDirty() && notes[2].isSynthDirty() && project.hasF0DirtyRange());
    notes.reserve(notes.capacity() + 1);
    action.redo();
    CHECK(TransformParams::fromNote(notes[2]) == after && changes == 3);
    CHECK(!notes[1].isDirty() && notes[1].getMidiNote() == 62);
    CHECK(!foreign.isDirty() && foreign.getMidiNote() == 65);

    project.clearAllDirty();
    notes[2].setStartFrame(11);
    action.undo();
    CHECK(TransformParams::fromNote(notes[2]) == after && !project.hasDirtyNotes());
    notes.pop_back();
    action.redo();
    CHECK(!project.hasDirtyNotes() && !project.hasF0DirtyRange() && changes == 3);
}

static void testBoundaryHits() {
    Note note(0, 10, 70);
    CoordinateMapper mapper;
    PitchToolHandles handles;
    const juce::Rectangle<float> area(0, 80, 98, 24);
    for (float width : {4.0f, 34.0f, 120.0f}) {
        mapper.setPixelsPerSecond(width / mapper.framesToSeconds(note.getDurationFrames()));
        handles.updateHandles({&note}, mapper, area);
        const auto left = handles.getHandle(6).bounds;
        const auto right = handles.getHandle(7).bounds;
        CHECK(handles.hitTest(left.getCentreX(), left.getCentreY()) == 6);
        CHECK(handles.hitTest(right.getCentreX(), right.getCentreY()) == 7);
        CHECK(handles.hitTest(width * 0.5f, area.getCentreY()) == -1);
        // Button tolerance must not take a point inside the diamond's target.
        CHECK(handles.hitTest(left.getCentreX(), left.getY() + 0.5f) == 6);
        if (width == 4.0f) CHECK(left.getCentreY() < right.getCentreY());
        if (width == 34.0f) {
            // The two tolerance margins overlap. Right is closer here.
            CHECK(left.getCentreY() == right.getCentreY());
            CHECK(handles.hitTest(width * 0.5f + 0.5f, right.getCentreY()) == 7);
        }
    }
}

static void testCompactControls() {
    Note note(0, 100, 65);
    CoordinateMapper mapper;
    PitchToolHandles handles;
    Project bends;
    auto& audio = bends.getAudioData();
    audio.basePitch.assign(100, 65.0f);
    audio.deltaPitch.assign(100, 0.0f);
    mapper.setPixelsPerSemitone(20.0f);
    mapper.setPixelsPerSecond(130 / mapper.framesToSeconds(100));
    const float centre = mapper.midiToY(65) + 10.0f;
    const juce::Rectangle<float> row(0, centre - 13, 130, 26);
    audio.deltaPitch[35] = 1.6f;
    audio.deltaPitch[70] = -1.5f;
    handles.updateHandles({&note}, mapper, row, {0, 500}, {}, &bends);
    CHECK(handles.getHandle(0).bounds.getBottom() <= centre - 35.0f);
    CHECK(handles.getHandle(3).bounds.getY() >= centre + 33.0f);
    // Pin positions still describe the waveform, even with an extreme bend.
    audio.deltaPitch[40] = 12.0f;
    handles.updateHandles({&note}, mapper, row, {0, 500}, {}, &bends);
    CHECK(handles.getHandle(0).bounds.getBottom() >= row.getY() - 38.0f);
    CHECK(handles.getHandle(6).bounds.getCentreY() == row.getY() - 3);
    for (float length : {5.0f, 130.0f, 440.0f}) {
        mapper.setPixelsPerSecond(length / mapper.framesToSeconds(note.getDurationFrames()));
        for (float viewWidth : {190.0f, 780.0f}) {
            for (float top : {3.0f, 125.0f, 247.0f, 265.0f}) {
                const juce::Rectangle<float> area(0, top, length, 26);
                handles.updateHandles({&note}, mapper, area, {0, viewWidth}, {0, 300});
                CHECK(handles.getHandles().size() == 8);
                const auto upper = handles.getHandle(0).bounds;
                const auto lower = handles.getHandle(3).bounds;
                CHECK(upper.getBottom() <= lower.getY());
                CHECK(handles.getHandle(2).bounds.getRight() - upper.getX() <= 249.0f);
                if (top == 125.0f) {
                    CHECK(area.getY() - upper.getBottom() <= 14.0f);
                    CHECK(lower.getY() - area.getBottom() <= (length < 10.0f ? 14.0f : 4.0f));
                }
                for (int i = 0; i < 6; ++i) {
                    const auto box = handles.getHandle(i).bounds;
                    CHECK(box.getX() >= 3.9f && box.getRight() <= viewWidth - 3.9f);
                    CHECK(box.getY() >= 0.0f && box.getBottom() <= 300.0f);
                    CHECK(!box.intersects(area));
                    CHECK(handles.hitTest(box.getCentreX(), box.getCentreY()) == i);
                    for (int j = i + 1; j < 8; ++j)
                        CHECK(!box.intersects(handles.getHandle(j).bounds));
                    const auto pos = handles.previewPosition(60, 28);
                    const juce::Rectangle<float> preview(pos.x, pos.y, 60, 28);
                    CHECK(preview.getY() >= 0 && preview.getBottom() <= 300);
                    CHECK(!preview.intersects(box) && !preview.intersects(area));
                    CHECK(!preview.intersects(handles.getHandle(6).bounds));
                    CHECK(!preview.intersects(handles.getHandle(7).bounds));
                }
            }
        }
    }
}

static void testEdgePitch() {
    Project project;
    auto& audio = project.getAudioData();
    audio.waveform.setSize(1, 101 * HOP_SIZE);
    audio.waveform.clear();
    audio.melSpectrogram.assign(101, std::vector<float>(1, 0.0f));
    audio.f0.assign(101, 220.0f);
    audio.voicedMask.assign(101, true);
    Note note(0, 101, 57);
    note.setOriginalDeltaPitch(std::vector<float>(101, 0.5f));
    project.addNote(note);
    auto& target = project.getNotes().front();
    target.setLastNonMacroMidiNote(56.75f);
    const auto neutral = TransformParams::fromNote(target);
    PitchCurveProcessor::rebuildBaseFromNotes(project);
    const auto baseline = audio.deltaPitch;
    CHECK(baseline.size() == 101);
    EdgePitch edge{0.0f, -1.5f, 0.25f, 0.75f, 0.2f, 0.2f};
    target.setEdgePitch(edge);
    CHECK(!target.isNeutralForOriginalWaveform());
    PitchCurveProcessor::rebuildDeltaForNotes(project, {&target});
    const auto preview = audio.deltaPitch;
    CHECK(preview.front() == baseline.front() && preview.back() == baseline.back());
    CHECK(preview[12] == 0.0f && preview[50] == baseline[50]);
    CHECK(std::abs(preview[25] - 0.25f) < 1.e-5f);
    CHECK(std::abs(preview[90] + 0.75f) < 1.e-5f);
    PitchCurveProcessor::rebuildBaseFromNotes(project);
    CHECK(audio.deltaPitch == preview);
    PitchCurveProcessor::rebuildBaseFromNotesForDrag(project, {&target});
    CHECK(audio.deltaPitch == preview);
    neutral.applyToNote(target);
    CHECK(target.getLastNonMacroMidiNote() == 56.75f);
    PitchCurveProcessor::rebuildBaseFromNotes(project);
    CHECK(audio.deltaPitch == baseline);
    CHECK(target.getStartFrame() == 0 && target.getEndFrame() == 101);
    edge.leftScale = 16.0f;
    edge.rightScale = -21.0f;
    edge.leftFade = edge.rightFade = 4.0f;
    edge.normalize();
    CHECK(edge.leftFade + edge.rightFade <= 2 * (edge.rightBoundary - edge.leftBoundary));
    CHECK(edge.leftScale == 16 && edge.rightScale == -21);
    std::vector<float> tiny{0.2f, 0.3f};
    edge.apply(tiny);
    CHECK(tiny.front() == 0.2f && tiny.back() == 0.3f);
}

int main() {
    juce::ScopedJuceInitialiser_GUI gui;
    testBoundaryHits();
    testCompactControls();
    testBoundaryControls();
    testCoincidentBoundaryHistory();
    testSplitLinkedNote();
    testPitchHistoryAfterSplit();
    testEdgePitch();
    using namespace PitchToolOperations;
    CHECK(scalePitchDrift({}, 0).empty());
    CHECK(scalePitchDrift({0.7f}, 0) == std::vector<float>{0.7f});
    const std::vector<float> constant(100, 0.5f);
    CHECK(scalePitchDrift(constant, 0) == constant);
    std::vector<float> curve(344), wobble(curve.size());
    for (size_t i = 0; i < curve.size(); ++i) {
        const double t = double(i) * HOP_SIZE / SAMPLE_RATE;
        wobble[i] = 0.2f * std::sin(2 * 3.141592653589793 * 6 * t);
        curve[i] = 0.3f + 0.4f * (t - 2) + wobble[i];
    }
    CHECK(scalePitchDrift(curve, 1) == curve);
    const auto flat = scalePitchDrift(curve, 0);
    const auto inverted = scalePitchDrift(curve, -1);
    const auto amplified = scalePitchDrift(curve, 2);
    CHECK(std::abs(computeMean(curve) - computeMean(flat)) < 1e-5f);
    double residual = 0;
    const float center = computeMean(curve);
    for (size_t i = 30; i < curve.size() - 30; ++i) {
        residual += std::pow(flat[i] - center - wobble[i], 2);
        CHECK(std::abs(inverted[i] - (2 * flat[i] - curve[i])) < 1e-6f);
        CHECK(std::abs(amplified[i] - (2 * curve[i] - flat[i])) < 1e-6f);
    }
    // Remove the ramp while retaining the 6 Hz vibrato (under 2 cents RMS error).
    CHECK(std::sqrt(residual / (curve.size() - 60)) < 0.02);
    const auto composed = applyAllTransformations(curve, 0, 0, 1, 0, 0, {}, 0);
    CHECK(composed == flat);
    // Modulation 0% and drift 0%: flat at the note's centre (edges eased).
    const auto zeroVibrato = applyAllTransformations(curve, 0, 0, 0, 0, 0, {}, 0);
    for (size_t i = 30; i < curve.size() - 30; ++i) CHECK(std::abs(zeroVibrato[i] - center) < 0.02f);
    // Modulation 0% alone removes the vibrato but keeps the drift (Melodyne).
    const auto noVibrato = applyAllTransformations(curve, 0, 0, 0, 0, 0, {}, 1);
    double kept = 0, left = 0;
    for (size_t i = 30; i < curve.size() - 30; ++i) {
        const double ramp = curve[i] - wobble[i];
        kept += std::pow(noVibrato[i] - ramp, 2);
        left += noVibrato[i] * wobble[i];
    }
    CHECK(std::sqrt(kept / (curve.size() - 60)) < 0.02);
    CHECK(std::abs(left / (curve.size() - 60)) < 0.002);
    // Modulation 200% doubles the vibrato, not the drift.
    const auto doubled = applyAllTransformations(curve, 0, 0, 2, 0, 0, {}, 1);
    for (size_t i = 30; i < curve.size() - 30; ++i)
        CHECK(std::abs((doubled[i] - (curve[i] - wobble[i])) - 2 * wobble[i]) < 0.03f);
    // The note's ends keep their pitch: no step against a neighbour.
    CHECK(std::abs(doubled.front() - curve.front()) < 1e-6f && std::abs(doubled.back() - curve.back()) < 1e-6f);
    // Live macro previews cache a drift response. Verify that combining it
    // remains accurate with tilt, vibrato, and both boundary fades enabled.
    AdjacentNoteContext context{true, true, -0.2f, 0.6f};
    const auto zero = applyAllTransformations(curve, 0.3f, -0.4f, 0.8f, 20, 25, context, 0);
    const auto one = applyAllTransformations(curve, 0.3f, -0.4f, 0.8f, 20, 25, context, 1);
    for (float drift : {0.0f, 0.25f, 0.7f, 1.0f}) {
        const auto exact = applyAllTransformations(curve, 0.3f, -0.4f, 0.8f, 20, 25, context, drift);
        for (size_t i = 0; i < curve.size(); ++i)
            if (std::abs(exact[i] - (zero[i] + drift * (one[i] - zero[i]))) > 1e-5f)
                return 1;
    }
    std::cout << "Pitch drift tests passed\n";
}
