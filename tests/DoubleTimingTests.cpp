// Sibilants, a note's time map, and timing alignment of doubles.

#include "../Source/Models/ProjectSerializer.h"
#include "../Source/Undo/DoubleNoteAction.h"
#include "../Source/Undo/DragActions.h"
#include "../Source/Undo/PitchDrawingAction.h"
#include "../Source/Undo/TimingAction.h"
#if defined(PITCHNET_TEST_PLUGIN_UNISON)
#include "../Source/Plugin/UnisonCoordinator.h"
#endif
#include "../Source/Utils/DoubleTuning.h"
#include "../Source/Utils/LeadProjection.h"
#include "../Source/Utils/NoteTimeMap.h"
#include "../Source/Utils/SibilantDetector.h"
#include "../Source/Utils/TimingAligner.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>

namespace
{
AudioData voicing(int frames, std::initializer_list<std::pair<int, int>> voicedRuns)
{
    AudioData audio;
    audio.voicedMask.assign(static_cast<size_t>(frames), false);
    for (const auto &[a, b] : voicedRuns)
        for (int f = a; f < b; ++f)
            audio.voicedMask[static_cast<size_t>(f)] = true;
    return audio;
}

Note noteAt(int srcStart, int srcEnd, int start, int end)
{
    Note note;
    note.setSrcStartFrame(srcStart);
    note.setSrcEndFrame(srcEnd);
    note.setStartFrame(start);
    note.setEndFrame(end);
    return note;
}

// A fingerprint-friendly fake mel: smooth spectral movement plus a clear
// onset every 17 frames, so every moment looks a little different.
std::vector<std::vector<float>> fakeMel(int frames, int delay)
{
    std::vector<std::vector<float>> mel(static_cast<size_t>(frames), std::vector<float>(32, 0.0f));
    for (int t = 0; t < frames; ++t)
    {
        const int u = t - delay;
        for (int b = 0; b < 32; ++b)
        {
            float v = std::sin(u * 0.21f + b * 0.37f) + 0.6f * std::sin(u * 0.047f * (1 + b % 5));
            if (((u % 17) + 17) % 17 < 2)
                v += 3.0f;
            mel[static_cast<size_t>(t)][static_cast<size_t>(b)] = v;
        }
    }
    return mel;
}

Project voice(float midi, int delay = 0)
{
    Project p;
    auto& audio = p.getAudioData();
    audio.melSpectrogram = fakeMel(180, delay);
    audio.voicedMask.assign(180, true);
    Note note(30, 150, midi);
    note.setOriginalDeltaPitch(std::vector<float>(120, 0.0f));
    p.addNote(note);
    PitchCurveProcessor::rebuildBaseFromNotes(p);
    return p;
}

void testReferenceHistoryAcrossAlignment()
{
    auto project = voice(60.0f);
    auto& notes = project.getNotes();
    auto& note = notes.front();
    note.setStartFrame(33);
    note.setEndFrame(148);
    note.setUnisonSourceMidi(60.0f);
    note.setUnisonTarget(61.0f, {});
    note.setMidiNoteFromPitchCorrection(61.25f);
    const auto before = TransformParams::fromNote(note);
    auto after = before;
    after.pitchDrift = 0.4f;
    PitchToolAction slope(&project, {&note}, {before}, {after});
    slope.redo();
    ReferencePitchAction pitch(project);
    pitch.add(note, 61.75f);
    CHECK(!pitch.empty() && pitch.requiresAudioResynthesis());
    pitch.redo();
    const auto onset = NoteTimingState::capture(note);
    auto moved = onset;
    moved.startFrame += 2;
    moved.endFrame -= 1;
    TimingAction timing(project, {onset}, {moved});
    timing.redo();

    // Timing starts after the user retimed a note and aligned its pitch.
    // A lead change and vector reallocation are outside this undo history.
    note.setAlignSource(30, 150, {});
    note.setAlignTarget(24, 144, {});
    note.setStartFrame(29);
    note.setEndFrame(141);
    note.setUnisonTarget(62.0f, {});
    note.setMidiNoteFromPitchCorrection(62.75f);
    notes.reserve(notes.capacity() + 1);
    timing.undo();
    CHECK(notes[0].getStartFrame() == 27 && notes[0].getEndFrame() == 142);
    pitch.undo();
    CHECK(notes[0].getMidiNote() == 62.25f && notes[0].getLastNonMacroMidiNote() == 60.0f);
    slope.undo();
    CHECK(notes[0].getPitchDrift() == 1.0f && notes[0].getMidiNote() == 62.25f);
    slope.redo();
    pitch.redo();
    timing.redo();
    CHECK(notes[0].getPitchDrift() == 0.4f && notes[0].getMidiNote() == 62.75f);
    CHECK(notes[0].getStartFrame() == 29 && notes[0].getEndFrame() == 141);
    CHECK(notes[0].isSynthDirty() && project.hasF0DirtyRange());
}

void testLocalDoubleHistory()
{
    auto p = voice(60.0f);
    auto& n = p.getNotes().front();
    const std::vector<float> automatic(120, 0.0f);
    n.setUnisonSourceMidi(60.0f);
    n.setUnisonSourceDelta(automatic, false);
    n.setUnisonTarget(61.0f, automatic);
    n.setMidiNoteFromPitchCorrection(61.0f);
    n.setBakedDeltaPitch(automatic);
    n.setAlignSource(30, 150, {});
    n.setAlignTarget(30, 150, {});
    const auto beforeTime = NoteTimingState::capture(n);
    auto editedTime = beforeTime;
    editedTime.startFrame += 3;
    editedTime.endFrame -= 4;
    TimingAction timing(p, {beforeTime}, {editedTime});
    NotePitchDragAction drag(p, &n, 61.0f, 61.2f, {}, n.getLastNonMacroMidiNote());
    PitchDrawingNoteState before{&n, TransformParams::fromNote(n), automatic, n.getLastNonMacroMidiNote()};
    auto after = before;
    after.bakedDeltaPitch[50] = 0.4f;
    after.params.midiNote = 61.25f;
    after.lastNonMacroMidiNote = 61.25f;
    PitchDrawingAction draw(&p, {before}, {after});
    auto next = automatic;
    next[50] = -0.1f;
    n.setUnisonTarget(62.0f, next);
    n.setAlignTarget(25, 145, {});
    timing.redo();
    CHECK(n.getStartFrame() == 28 && n.getEndFrame() == 141);
    timing.undo();
    CHECK(n.getStartFrame() == 25 && n.getEndFrame() == 145);
    drag.redo();
    CHECK(std::abs(n.getMidiNote() - 62.2f) < 0.0001f);
    drag.undo();
    CHECK(n.getMidiNote() == 62.0f);
    draw.redo();
    CHECK(std::abs(n.getBakedDeltaPitch()[50] - 0.3f) < 0.0001f && n.getMidiNote() == 62.25f);
    draw.undo();
    CHECK(n.getBakedDeltaPitch() == next && n.getMidiNote() == 62.0f);
    timing.redo();
    draw.redo();
    n.setVolumeDb(-3.0f);
    n.setFormantShift(0.4f);
    n.setTiltLeft(0.15f);
    n.setVibrato(0.67f);
    n.setPitchCenterMacro(77.0f);
    n.rememberPitchCenterSource({}, true);
    DoubleNoteAction pin(p, n, DoubleNoteAction::Mode::Lock, "Lock");
    pin.redo();
    CHECK(n.isDoubleLocked());
    pin.undo();
    CHECK(!n.isDoubleLocked());
    pin.redo();
    juce::MemoryBlock archive;
    CHECK(ProjectSerializer::toBinaryArchive(p, archive));
    Project restored;
    CHECK(ProjectSerializer::fromBinaryArchive(restored, archive.getData(), archive.getSize()));
    const auto& saved = restored.getNotes().front();
    CHECK(saved.isDoubleLocked() && saved.hasAlignTarget() && saved.hasUnisonTarget());
    CHECK(saved.getStartFrame() == 28 && saved.getAlignTargetStart() == 25);
    CHECK(saved.getEndFrame() == 141 && saved.getAlignTargetEnd() == 145);
    CHECK(!saved.hasLegacyUnisonTarget());
    DoubleNoteAction reset(p, n, DoubleNoteAction::Mode::Reset, "Reset");
    reset.redo();
    CHECK(!n.isDoubleLocked() && n.getMidiNote() == 62.0f && n.getBakedDeltaPitch() == next);
    CHECK(n.getStartFrame() == 25 && n.getEndFrame() == 145);
    CHECK(n.getTiltLeft() == 0.0f && n.getVibrato() == 1.0f);
    CHECK(n.getVolumeDb() == -3.0f && n.getFormantShift() == 0.4f);
    CHECK(n.getPitchCenterMacro() < 0 && !n.getPitchCenterLayer());
    reset.undo();
    CHECK(n.isDoubleLocked() && n.getMidiNote() == 62.25f && n.getTiltLeft() == 0.15f);
    CHECK(n.getPitchCenterLayer() && n.getPitchCenterMacro() == 77.0f);
    reset.redo();
    CHECK(n.getStartFrame() == 25 && n.getBakedDeltaPitch() == next);
}

#if defined(PITCHNET_TEST_PLUGIN_UNISON)
void testCoordinator()
{
    auto lead = voice(60.0f), dub = voice(60.04f), other = voice(59.96f), harmony = voice(64.5f);
    const auto follow = [&](Project& track) {
        return UnisonCoordinator::applyToDouble(track, &lead, true, 1.0f, false, 0.0f);
    };
    auto& n = dub.getNotes().front();
    CHECK(follow(dub) && follow(other));
    CHECK(!follow(harmony) && !harmony.getNotes().front().hasUnisonSource());
    const float residual = 0.06f * std::tanh(0.04f / 0.06f);
    CHECK(std::abs(n.getMidiNote() - 60.0f - residual) < 0.0001f);
    CHECK(std::abs(other.getNotes().front().getMidiNote() - 60.0f + residual) < 0.0001f);
    CHECK(!follow(dub));
    const auto moveLead = [&](float midi) {
        lead.getNotes().front().setMidiNote(midi);
        PitchCurveProcessor::rebuildBaseFromNotes(lead);
    };
    // A tilt gesture moves the centre by half the edge movement. The lead
    // must neither cancel that shift nor reinterpret it as sung detuning.
    n.setTiltLeft(0.2f);
    n.setPitchOffset(0.03f);
    n.setMidiNote(n.getMidiNote() + 0.1f);
    auto hand = n.getBakedDeltaPitch();
    hand[40] += 0.3f;
    n.setBakedDeltaPitch(hand);
    PitchCurveProcessor::rebuildBaseFromNotes(dub);
    const float sounded = dub.getAudioData().basePitch[70] + dub.getAudioData().deltaPitch[70];
    CHECK(!follow(dub));
    for (const float centre : {60.01f, 59.97f, 61.0f, 60.25f})
    {
        moveLead(centre);
        CHECK(follow(dub) && follow(other));
        CHECK(!follow(dub) && !follow(harmony));
        CHECK(std::abs(n.getMidiNote() - centre - residual - 0.1f) < 0.0002f);
        CHECK(std::abs(n.getBakedDeltaPitch()[40] - n.getUnisonTargetDelta()[40] - 0.3f) < 0.0001f);
        CHECK(std::abs(dub.getAudioData().basePitch[70] + dub.getAudioData().deltaPitch[70] -
                       sounded - (centre - 60.0f)) < 0.0002f);
        CHECK(std::abs(other.getNotes().front().getMidiNote() - centre + residual) < 0.0001f);
    }
    DoubleNoteAction lock(dub, n, DoubleNoteAction::Mode::Lock, "Lock");
    lock.redo();
    const float heldMidi = n.getMidiNote();
    moveLead(61.5f);
    CHECK(!follow(dub) && follow(other) && n.getMidiNote() == heldMidi);
    DoubleNoteAction reset(dub, n, DoubleNoteAction::Mode::Reset, "Reset");
    reset.redo();
    CHECK(follow(dub));
    CHECK(std::abs(n.getMidiNote() - 61.5f - residual) < 0.0001f);
    CHECK(n.getBakedDeltaPitch() == n.getUnisonTargetDelta());
    reset.undo();
    CHECK(!follow(dub) && n.isDoubleLocked() && n.getMidiNote() == heldMidi);
    lock.undo();
    CHECK(follow(dub));
    CHECK(std::abs(n.getMidiNote() - 61.5f - residual - 0.1f) < 0.0002f);

    // An old saved render remains authoritative until the lead is edited.
    auto old = voice(60.04f);
    auto& saved = old.getNotes().front();
    moveLead(60.0f);
    const auto original = saved.getOriginalDeltaPitch();
    saved.setUnisonSourceMidi(saved.getMidiNote());
    saved.setUnisonSourceDelta(original, false);
    saved.setMidiNoteFromPitchCorrection(60.0f + 0.06f * std::tanh(0.02f / 0.06f));
    saved.setUnisonTarget(saved.getMidiNote(), original, true);
    saved.setBakedDeltaPitch(original);
    // A host restore can publish the double and its saved audible edits before
    // the lead, or temporarily hand us an empty guide. Neither means Off.
    const auto savedMidi = saved.getMidiNote();
    const auto savedContour = saved.getBakedDeltaPitch();
    CHECK(!UnisonCoordinator::applyToDouble(old, nullptr, true, 1.0f, false, 0.0f));
    Project pendingGuide;
    CHECK(!UnisonCoordinator::applyToDouble(old, &pendingGuide, true, 1.0f, false, 0.0f));
    CHECK(saved.hasLegacyUnisonTarget() && saved.hasUnisonSource());
    CHECK(saved.getMidiNote() == savedMidi && saved.getBakedDeltaPitch() == savedContour);
    // Timing can be loading independently of pitch.
    auto waitingTiming = voice(60.0f);
    auto& waitingNote = waitingTiming.getNotes().front();
    waitingNote.setAlignSource(waitingNote.getStartFrame(),waitingNote.getEndFrame(),{});
    waitingNote.setStartFrame(waitingNote.getStartFrame()+2);
    const int heldStart = waitingNote.getStartFrame();
    CHECK(!UnisonCoordinator::applyToDouble(waitingTiming, &pendingGuide, false, 0.f, true, 1.f));
    CHECK(waitingNote.hasAlignSource() && waitingNote.getStartFrame() == heldStart);
    CHECK(!follow(old) && saved.hasLegacyUnisonTarget());
    moveLead(60.1f);
    CHECK(follow(old) && !saved.hasLegacyUnisonTarget());
    CHECK(std::abs(saved.getMidiNote() - 60.1f - residual) < 0.0002f);

    // A preview can run several follower passes before Apply/Cancel. The
    // exact archived performance (including local pitch and contour) must
    // come back on Cancel and each Undo, without migrating separate phrases.
    moveLead(60.0f);
    CHECK(follow(old) && saved.hasLegacyUnisonTarget());
    CHECK(saved.getMidiNote() == savedMidi && saved.getBakedDeltaPitch() == savedContour);
    const float manualMidi = savedMidi + 0.12f;
    auto manualContour = savedContour;
    manualContour[51] += 0.129234f;
    manualContour[43] += 0.000042f; // full-precision baked vs four-decimal archive target
    saved.setMidiNote(manualMidi);
    saved.setBakedDeltaPitch(manualContour);
    auto otherPhrase = saved;
    otherPhrase.setSrcStartFrame(230); otherPhrase.setSrcEndFrame(350);
    otherPhrase.setStartFrame(230); otherPhrase.setEndFrame(350);
    old.addNote(otherPhrase); // invalidates 'saved'
    auto guidePhrase = lead.getNotes().front();
    guidePhrase.setSrcStartFrame(230); guidePhrase.setSrcEndFrame(350);
    guidePhrase.setStartFrame(230); guidePhrase.setEndFrame(350);
    lead.addNote(guidePhrase);
    for (Project* part : {&old, &lead}) {
        auto& a = part->getAudioData();
        a.voicedMask.resize(370, true);
        a.melSpectrogram = fakeMel(370, 0);
        PitchCurveProcessor::rebuildBaseFromNotes(*part);
    }
    auto& edited = old.getNotes()[0];
    auto& untouched = old.getNotes()[1];
    for (int cycle = 0; cycle < 2; ++cycle) {
        moveLead(60.25f);
        CHECK(follow(old) && !edited.hasLegacyUnisonTarget());
        moveLead(60.5f);
        CHECK(follow(old));
        CHECK(untouched.hasLegacyUnisonTarget() && untouched.getMidiNote() == manualMidi);
        CHECK(untouched.getBakedDeltaPitch() == manualContour);
        moveLead(60.0f);
        CHECK(follow(old) && edited.hasLegacyUnisonTarget());
        CHECK(edited.getMidiNote() == manualMidi && edited.getBakedDeltaPitch() == manualContour);
        CHECK(edited.getUnisonTargetMidi() == savedMidi && edited.getUnisonTargetDelta() == savedContour);
        CHECK(!follow(old));
    }
    // Restore A while B still has a deliberate edit; the two note histories
    // must not fight or revert one another, in either order.
    moveLead(60.25f);
    CHECK(follow(old));
    lead.getNotes()[1].setMidiNote(60.5f);
    PitchCurveProcessor::rebuildBaseFromNotes(lead);
    CHECK(follow(old));
    const float keptB = untouched.getMidiNote();
    const auto keptCurveB = untouched.getBakedDeltaPitch();
    moveLead(60.0f);
    CHECK(follow(old) && edited.hasLegacyUnisonTarget() && !untouched.hasLegacyUnisonTarget());
    CHECK(edited.getMidiNote() == manualMidi && edited.getBakedDeltaPitch() == manualContour);
    CHECK(untouched.getMidiNote() == keptB && untouched.getBakedDeltaPitch() == keptCurveB);
    lead.getNotes()[1].setMidiNote(60.0f);
    PitchCurveProcessor::rebuildBaseFromNotes(lead);
    CHECK(follow(old) && untouched.hasLegacyUnisonTarget());
    CHECK(untouched.getMidiNote() == manualMidi && untouched.getBakedDeltaPitch() == manualContour);
    // A manual edit made after the lead preview also survives that preview's cancellation.
    moveLead(60.25f);
    CHECK(follow(old));
    edited.setMidiNote(edited.getMidiNote() - 0.24f);
    auto drawnDuring = edited.getBakedDeltaPitch();
    drawnDuring[68] += 0.34f;
    edited.setBakedDeltaPitch(drawnDuring);
    moveLead(60.0f);
    CHECK(follow(old) && edited.hasLegacyUnisonTarget());
    CHECK(std::abs(edited.getMidiNote() - (manualMidi - 0.24f)) < 0.00001f);
    CHECK(std::abs(edited.getBakedDeltaPitch()[68] - manualContour[68] - 0.34f) < 0.00001f);

    // A new local curve can use a different frame grid from the last target.
    Note shape;
    shape.setUnisonTarget(60.0f, {1.0f, 2.0f, 3.0f}, true);
    shape.setBakedDeltaPitch({1.0f, 2.0f, 3.0f});
    shape.rememberLegacyUnison();
    shape.followUnisonTarget(61.0f, {3.0f, 5.0f, 7.0f});
    shape.setBakedDeltaPitch({3.0f, 4.25f, 5.0f, 6.0f, 7.0f});
    shape.restoreLegacyUnison();
    CHECK(shape.getUnisonTargetDelta() == std::vector<float>({1.0f, 2.0f, 3.0f}));
    CHECK(shape.getBakedDeltaPitch() == std::vector<float>({1.0f, 1.75f, 2.0f, 2.5f, 3.0f}));

    // A deliberate Off still restores the non-following source, unlike the
    // temporary absence of the guide above.
    CHECK(UnisonCoordinator::applyToDouble(old, nullptr, false, 1.0f, false, 0.0f));
    CHECK(!edited.hasUnisonSource());
    for (float sign : {-1.0f, 1.0f}) {
        auto handTrack = voice(60.04f), control = voice(60.04f);
        CHECK(follow(handTrack) && follow(control));
        auto& handNote = handTrack.getNotes().front();
        handNote.setMidiNote(handNote.getMidiNote() + sign * 0.12f);
        for (float next : {60.4f, 59.8f, 60.2f}) {
            moveLead(next);
            follow(handTrack); follow(control);
            CHECK(std::abs(handNote.getMidiNote() - control.getNotes().front().getMidiNote()
                           - sign * 0.12f) < 0.0002f);
            CHECK(!follow(handTrack));
        }
    }
    // Timing and pitch locks are shared, while local edits to the left and
    // right edge survive a fresh alignment, disabling timing, and redo.
    auto timed = voice(60.0f, 6);
    auto& beat = timed.getNotes().front();
    auto& guide = lead.getAudioData();
    guide.alignFeatures = TimingAligner::fromMel(guide.melSpectrogram, guide.voicedMask).data;
    const auto align = [&](float strength) {
        return UnisonCoordinator::applyToDouble(timed, &lead, false, 0.0f, true, strength);
    };
    CHECK(align(1.0f) && beat.hasAlignTarget());
    beat.setStartFrame(beat.getStartFrame() + 3);
    beat.setEndFrame(beat.getEndFrame() - 2);
    CHECK(!align(1.0f));
    beat.setDoubleLocked(true);
    CHECK(!align(0.0f));
    beat.setDoubleLocked(false);
    CHECK(align(0.0f));
    CHECK(beat.getStartFrame() == 33 && beat.getEndFrame() == 148);
    CHECK(align(1.0f));
    CHECK(beat.getStartFrame() - beat.getAlignTargetStart() == 3);
    CHECK(beat.getEndFrame() - beat.getAlignTargetEnd() == -2);
    CHECK(UnisonCoordinator::applyToDouble(timed, nullptr, false, 0.0f, false, 0.0f));
    CHECK(beat.getStartFrame() == 33 && beat.getEndFrame() == 148 && !beat.hasAlignTarget());
    std::printf("UnisonCoordinator pitch, edit, lock and timing integration passed\n");
}
#endif
} // namespace

int main()
{
    testReferenceHistoryAcrossAlignment();
    testLocalDoubleHistory();
#if defined(PITCHNET_TEST_PLUGIN_UNISON)
    testCoordinator();
#endif
    {
        TimingAligner::Features flat{100, std::vector<float>(100 * TimingAligner::kDims)};
        const auto match = TimingAligner::matchPhrase(flat, flat, 35, 65, {});
        for (int i = 0; i < static_cast<int>(match.size()); ++i)
            CHECK(match[static_cast<size_t>(i)] == 35 + i);
    }

    // --- Sibilant detection: unpitched frames at the ends of a note.
    {
        const auto audio = voicing(60, {{15, 36}});
        const auto r = SibilantDetector::detect(audio, 10, 40);
        CHECK(r.head == 5 && r.tail == 4);
    }
    {
        // A lone voiced frame inside an "s" does not end it.
        const auto audio = voicing(60, {{12, 13}, {15, 36}});
        CHECK(SibilantDetector::detect(audio, 10, 40).head == 5);
    }
    {
        // One unvoiced frame is not a sibilant; a breath is all sibilant.
        const auto audio = voicing(60, {{11, 40}});
        CHECK(SibilantDetector::detect(audio, 10, 40).head == 0);
        const auto breath = voicing(60, {});
        CHECK(SibilantDetector::detect(breath, 10, 40).head == 30);
    }
    {
        Note note = noteAt(10, 40, 10, 40);
        note.setSibilants(5, 4, false);
        CHECK(note.hasSibilantInfo() && note.getSibilantHead() == 5 && note.getSibilantTail() == 4);
        note.setSrcStartFrame(12); // cut from other frames: found again later
        CHECK(!note.hasSibilantInfo());
        note.setSibilants(3, 0, true);
        note.setSrcEndFrame(38); // set by hand: kept
        CHECK(note.getSibilantHead() == 3 && note.getSibilantsSetByHand());
    }

    // --- Time map: sibilants keep their length when a note stretches.
    {
        Note note = noteAt(100, 140, 200, 260);
        note.setSibilants(5, 4, false);
        const auto k = NoteTimeMap::knots(note);
        CHECK(k.size() == 4);
        CHECK(std::abs(k[1].src - 105) < 1e-9 && std::abs(k[1].dst - 205) < 1e-9);
        CHECK(std::abs(k[2].src - 136) < 1e-9 && std::abs(k[2].dst - 256) < 1e-9);
        // The "s": one source frame per output frame, just moved.
        CHECK(std::abs(NoteTimeMap::sourceFrameFor(k, 202) - 102.0) < 1e-9);
        CHECK(std::abs(NoteTimeMap::sourceFrameFor(k, 258) - 138.0) < 1e-9);
        const auto b = NoteTimeMap::sibilantBounds(note);
        CHECK(std::abs(b.headEnd - 205) < 1e-9 && std::abs(b.tailStart - 256) < 1e-9);
    }
    {
        // No sibilants, no anchors: the even stretch, exactly as before.
        Note note = noteAt(100, 140, 200, 260);
        const auto k = NoteTimeMap::knots(note);
        CHECK(k.size() == 2);
        for (int f = 200; f < 260; ++f)
        {
            const double old = 100.0 + (f - 200 + 0.5) / 60.0 * 40.0 - 0.5;
            CHECK(std::abs(NoteTimeMap::sourceFrameFor(k, f) - old) < 1e-9);
        }
    }
    {
        // Squeezed too far: the whole note squeezes, sibilants too.
        Note note = noteAt(100, 140, 200, 211);
        note.setSibilants(5, 4, false);
        CHECK(NoteTimeMap::knots(note).size() == 2);
    }
    {
        // A warp anchor pins a moment inside the note.
        Note note = noteAt(100, 140, 100, 140);
        note.setWarpAnchors({{0.5f, 0.25f}}); // source middle plays a quarter in
        const auto k = NoteTimeMap::knots(note);
        CHECK(k.size() == 3);
        CHECK(std::abs(NoteTimeMap::sourceAt(k, 110.0) - 120.0) < 1e-9);
        // A curve recorded over the source frames follows the map.
        std::vector<float> curve(40);
        for (int i = 0; i < 40; ++i)
            curve[static_cast<size_t>(i)] = static_cast<float>(i);
        const auto out = NoteTimeMap::toOutput(curve, note, 40);
        CHECK(std::abs(out[10] - (NoteTimeMap::sourceFrameFor(k, 110) - 100.0)) < 1e-4);
        CHECK(out[10] > 15.0f); // ahead of an even stretch
    }

    // --- Alignment: a double sung 6 frames late is moved back.
    {
        const auto guideMel = fakeMel(300, 0);
        const auto dubMel = fakeMel(300, 6);
        const std::vector<bool> voiced(300, true);
        const auto guide = TimingAligner::fromMel(guideMel, voiced);
        const auto dub = TimingAligner::fromMel(dubMel, voiced);
        TimingAligner::Options options;
        options.toleranceFrames = 0;
        auto off = TimingAligner::offsets(dub, guide, {{40, 260}}, options);
        double mean = 0.0;
        for (int f = 80; f < 220; ++f)
            mean += off[static_cast<size_t>(f)];
        mean /= 140.0;
        std::printf("full strength: %.2f frames\n", mean);
        CHECK(std::abs(mean + 6.0) < 1.0);

        options.strength = 0.5;
        off = TimingAligner::offsets(dub, guide, {{40, 260}}, options);
        mean = 0.0;
        for (int f = 80; f < 220; ++f)
            mean += off[static_cast<size_t>(f)];
        mean /= 140.0;
        std::printf("half strength: %.2f frames\n", mean);
        CHECK(std::abs(mean + 3.0) < 1.0);

        // Beyond twice the tolerance a difference is taken whole.
        options.strength = 1.0;
        options.toleranceFrames = 2;
        off = TimingAligner::offsets(dub, guide, {{40, 260}}, options);
        mean = 0.0;
        for (int f = 80; f < 220; ++f)
            mean += off[static_cast<size_t>(f)];
        mean /= 140.0;
        std::printf("with tolerance: %.2f frames\n", mean);
        CHECK(std::abs(mean + 6.0) < 1.0);

        // Within the tolerance nothing moves.
        options.toleranceFrames = 8;
        off = TimingAligner::offsets(dub, guide, {{40, 260}}, options);
        for (int f = 80; f < 220; ++f)
            CHECK(std::abs(off[static_cast<size_t>(f)]) < 0.5);
        // Outside the phrases nothing moves either.
        CHECK(off[10] == 0.0 && off[290] == 0.0);
    }
    {
        // SmartAlign: notes join into phrases across short gaps only.
        const auto phrases = TimingAligner::phrasesFrom({{0, 10}, {12, 20}, {80, 90}});
        CHECK(phrases.size() == 2 && phrases[0].second == 20 && phrases[1].first == 80);
    }

    // --- ARA: the lead laid out in a double clip's frames by the timeline.
    {
        Project lead;
        auto &la = lead.getAudioData();
        la.sampleRate = 44100;
        la.basePitch.assign(300, 0.0f);
        la.deltaPitch.assign(300, 0.0f);
        for (int f = 100; f < 150; ++f)
            la.basePitch[static_cast<size_t>(f)] = 62.0f;
        Note n = noteAt(100, 150, 100, 150);
        n.setMidiNote(62.0f);
        n.setSibilants(3, 2, false);
        lead.addNote(n);
        Project dub;
        dub.getAudioData().sampleRate = 44100;
        dub.getAudioData().basePitch.assign(400, 0.0f);
        auto out = LeadProjection::makeEmpty(dub);
        CHECK(out.getAudioData().basePitch.size() == 400);
        // Lead clip: its audio from 0 s plays at 1.0 s; the double's from 0 s at 0.5 s.
        LeadProjection::addClip(out, lead, {}, {1.0, 1.0, 4.0}, {0.5, 0.5, 4.0});
        const int shift = static_cast<int>(std::lround(0.5 / (512.0 / 44100.0)));
        CHECK(out.getNotes().size() == 1);
        CHECK(out.getNotes()[0].getStartFrame() == 100 + shift);
        CHECK(out.getNotes()[0].getSrcEndFrame() == 150 + shift);
        CHECK(out.getNotes()[0].getSibilantHead() == 3);
        CHECK(out.getAudioData().basePitch[static_cast<size_t>(120 + shift)] == 62.0f);
        CHECK(out.getAudioData().basePitch[static_cast<size_t>(90 + shift)] == 0.0f);
        // Only what the lead clip plays: a clip ending at 1.5 s leaves the note out.
        auto cut = LeadProjection::makeEmpty(dub);
        LeadProjection::addClip(cut, lead, {}, {1.0, 1.0, 1.5}, {0.5, 0.5, 4.0});
        CHECK(cut.getNotes().empty());
    }

    // The original soft tolerance for sung differences. Deliberate changes
    // on the lead must pass through fully, even inside the six-cent band.
    {
        const std::vector<int> noteOf(40, 0);
        const std::vector<float> own(40, 60.0f);
        for (float pitch : {59.96f, 60.04f, 61.2f, 58.7f})
        {
            const auto offset = DoubleTuning::unisonOffsets(own, std::vector<float>(40, pitch), noteOf);
            const float diff = pitch - own[20];
            const float residual = diff - offset[20];
            CHECK(std::abs(residual - 0.06f * std::tanh(diff / 0.06f)) < 0.00001f);
            const auto moved = DoubleTuning::unisonOffsets(
                own, std::vector<float>(40, pitch), noteOf, {}, std::vector<float>(40, diff));
            CHECK(std::abs(moved[20] - diff) < 0.00001f);
            CHECK(residual * diff > 0.0f);
            CHECK(std::abs(residual) <= 0.0601f);
            if (std::abs(diff) > 1.0f)
                CHECK(std::abs(residual) > 0.059f);
        }
    }
    // Opposite bends leave the note centre unchanged. Even at 100% the
    // double follows the slow bend while retaining its own fast variation.
    {
        const std::vector<int> noteOf(100, 0);
        std::vector<float> own(100), lead(100);
        for (size_t t = 0; t < own.size(); ++t)
        {
            own[t] = t % 2 == 0 ? 0.08f : -0.08f;
            lead[t] = t < 50 ? 0.04f : -0.04f;
        }
        const auto slow = DoubleTuning::slowWithinNotes(own, noteOf);
        for (int pass = 0; pass < 2; ++pass)
        {
            const auto slowLead = DoubleTuning::slowWithinNotes(lead, noteOf);
            const auto offset = DoubleTuning::unisonOffsets(slow, slowLead, noteOf, {}, slowLead);
            CHECK(offset[24] / lead[24] > 0.49f && offset[74] / lead[74] > 0.49f);
            CHECK(std::abs(offset[24] + offset[74]) < 0.001f);
            CHECK(own[24] + offset[24] - own[25] - offset[25] > 0.15f);
            for (auto& v : lead)
                v = -v;
        }
    }
    {
        auto note = noteAt(4, 7, 4, 7);
        note.setUnisonSourceMidi(60.0f);
        note.setUnisonTarget(61.0f, {0.0f, 0.1f, 0.2f});
        note.setMidiNote(61.25f);
        note.setBakedDeltaPitch({0.0f, 0.4f, 0.2f});
        for (float target : {59.0f, 62.0f, 60.0f})
        {
            const auto midi = note.withUnisonMidiEdit(target);
            std::vector<float> next{0.1f, -0.2f, 0.0f};
            const auto automatic = next;
            CHECK(DoubleTuning::carryContourEdits(next, note.getBakedDeltaPitch(), note.getUnisonTargetDelta()));
            CHECK(std::abs(next[1] - 0.1f) < 1.0e-5f);
            CHECK(next.front() == automatic.front() && next.back() == automatic.back());
            CHECK(midi == target + 0.25f);
            note.setUnisonTarget(target, automatic);
            note.setMidiNoteFromPitchCorrection(midi);
            note.setBakedDeltaPitch(next);
        }
        CHECK(note.getStartFrame() == 4 && note.getEndFrame() == 7);
        Project saved, restored;
        saved.getNotes().push_back(note);
        CHECK(ProjectSerializer::fromJson(restored, ProjectSerializer::toJson(saved)));
        CHECK(restored.getNotes().size() == 1);
        const auto& loaded = restored.getNotes().front();
        CHECK(loaded.hasUnisonTarget() && loaded.withUnisonMidiEdit(63.0f) == 63.25f);
        // Publishing the same automatic target again must not compound
        // the hand edit or cross the coordinator's render threshold.
        auto repeated = loaded.getUnisonTargetDelta();
        CHECK(DoubleTuning::carryContourEdits(repeated, loaded.getBakedDeltaPitch(), loaded.getUnisonTargetDelta()));
        for (size_t i = 0; i < repeated.size(); ++i)
            CHECK(std::abs(repeated[i] - loaded.getBakedDeltaPitch()[i]) < 1.0e-4f);
        std::vector<float> stretched(5, 0.0f);
        CHECK(DoubleTuning::carryContourEdits(stretched, loaded.getBakedDeltaPitch(), loaded.getUnisonTargetDelta()));
        CHECK(std::abs(stretched[2] - 0.3f) < 1.0e-4f);
        CHECK(std::abs(stretched[1] - 0.15f) < 1.0e-4f);
        std::vector<float> fresh(3, 0.0f);
        CHECK(DoubleTuning::carryContourEdits(fresh, loaded.getBakedDeltaPitch(), loaded.getUnisonTargetDelta()));
        CHECK(std::abs(fresh[1] - 0.3f) < 1.0e-4f);
        note.clearUnisonSource();
        CHECK(!note.hasUnisonTarget() && note.getUnisonTargetDelta().empty());
    }

    // DAW reopen: the old render check failed on the last frame of a
    // double. Its baked sample is a float, its automatic target rounds to
    // 0.2695 in the archive. A manual bend elsewhere must also survive.
    {
        Project saved, restored;
        auto note = noteAt(0, 3, 0, 3);
        const std::vector<float> automatic{0.0f, 0.1f, 0.2695274353f};
        const std::vector<float> baked{0.0f, 0.4f, 0.2694255114f};
        note.setMidiNote(61.25f);
        note.setUnisonSourceMidi(60.0f);
        note.setUnisonTarget(61.0f, automatic);
        note.setBakedDeltaPitch(baked);
        saved.addNote(note);
        juce::MemoryBlock archive;
        CHECK(ProjectSerializer::toBinaryArchive(saved, archive));
        CHECK(ProjectSerializer::fromBinaryArchive(restored, archive.getData(), archive.getSize()));
        CHECK(restored.getNotes().size() == 1);
        const auto& loaded = restored.getNotes().front();
        const auto& current = loaded.getBakedDeltaPitch();
        const auto& previous = loaded.getUnisonTargetDelta();
        CHECK(current == baked && previous.size() == automatic.size());
        CHECK(std::abs(automatic.back() - current.back()) > 1.0e-4f);
        CHECK(!DoubleTuning::unisonContourChanged(automatic, current, previous));
        CHECK(loaded.withUnisonMidiEdit(61.0f) == loaded.getMidiNote());

        auto next = automatic;
        next[1] -= 0.002f;
        CHECK(DoubleTuning::unisonContourChanged(next, current, previous));
        CHECK(DoubleTuning::carryContourEdits(next, current, previous));
        CHECK(std::abs(next[1] - 0.398f) < 1.0e-5f);
        CHECK(DoubleTuning::unisonContourChanged(automatic, {}, previous));
        CHECK(DoubleTuning::unisonContourChanged({0.0f, 0.1f}, current, previous));
        CHECK(!DoubleTuning::unisonContourChanged(baked, current, {}));
    }

    // --- Natural unison: the lead's note centres, the double's own life.
    {
        const int n = 200;
        const float pi = 3.14159265f;
        std::vector<float> own(n), lead(n);
        std::vector<int> noteOf(n, -1);
        for (int t = 0; t < n; ++t)
        {
            // Two notes; the double sings 40 cents flat on the first and 70
            // cents sharp on the second, with its own vibrato; the lead has a
            // different vibrato.
            const bool second = t >= 100;
            noteOf[static_cast<size_t>(t)] = second ? 1 : 0;
            const float ownVib = 0.3f * std::sin(2.0f * pi * t / 16.0f);
            const float leadVib = 0.25f * std::sin(2.0f * pi * t / 13.0f + 1.0f);
            own[static_cast<size_t>(t)] = (second ? 62.7f : 59.6f) + ownVib;
            lead[static_cast<size_t>(t)] = (second ? 62.0f : 60.0f) + leadVib;
        }
        // Slow parts (notes and drift), as the coordinator passes them.
        const auto offset = DoubleTuning::unisonOffsets(DoubleTuning::slowWithinNotes(own, noteOf),
                                                        DoubleTuning::slowWithinNotes(lead, noteOf), noteOf);
        // Mean centres stay close to the lead despite the different vibratos.
        double c0 = 0.0, c1 = 0.0;
        for (int t = 20; t < 80; ++t)
            c0 += own[static_cast<size_t>(t)] + offset[static_cast<size_t>(t)] - 60.0f;
        for (int t = 120; t < 180; ++t)
            c1 += own[static_cast<size_t>(t)] + offset[static_cast<size_t>(t)] - 62.0f;
        c0 /= 60.0;
        c1 /= 60.0;
        std::printf("unison centres off by %.3f / %.3f st\n", c0, c1);
        CHECK(std::abs(c0) < 0.08 && std::abs(c1) < 0.08);
        // The double's own vibrato stays; the lead's is not copied.
        double ownCorr = 0.0, leadCorr = 0.0, energy = 0.0;
        for (int t = 20; t < 80; ++t)
        {
            const double v = own[static_cast<size_t>(t)] + offset[static_cast<size_t>(t)];
            const double ownVib = 0.3 * std::sin(2.0 * pi * t / 16.0);
            const double leadVib = 0.25 * std::sin(2.0 * pi * t / 13.0 + 1.0);
            ownCorr += (v - 60.0) * ownVib;
            leadCorr += (v - 60.0) * leadVib;
            energy += ownVib * ownVib;
        }
        std::printf("vibrato kept %.2f, lead's copied %.2f\n", ownCorr / energy, leadCorr / energy);
        // Vibrato is faster than the slow part, but not by much: most of
        // the double's stays, little of the lead's comes in.
        CHECK(ownCorr / energy > 0.55);
        CHECK(std::abs(leadCorr / energy) < 0.25);
        // No jumps: the offset moves at most a little per frame.
        float worst = 0.0f;
        for (int t = 1; t < n; ++t)
            worst = std::max(worst, std::abs(offset[static_cast<size_t>(t)] - offset[static_cast<size_t>(t - 1)]));
        std::printf("largest offset step %.3f st/frame\n", worst);
        CHECK(worst < 0.3f);
    }
    {
        // An octave double stays an octave down; silence stays untouched.
        const int n = 60;
        std::vector<float> own(n, 47.8f), lead(n, 60.0f);
        std::vector<int> noteOf(n, 0);
        for (int t = 50; t < n; ++t)
            noteOf[static_cast<size_t>(t)] = -1;
        const auto offset = DoubleTuning::unisonOffsets(own, lead, noteOf);
        CHECK(std::abs(offset[25] - 0.2f) < 0.08f);
        CHECK(offset[55] == 0.0f);
    }
    {
        // A note sung without the lead (a consonant before it) moves with
        // the note it leads into; unpitched frames get the note's offset.
        const int n = 80;
        const float nan = std::nanf("");
        std::vector<float> own(n, 60.5f), lead(n, nan);
        std::vector<int> noteOf(n, -1);
        for (int t = 10; t < 16; ++t)
            noteOf[static_cast<size_t>(t)] = 0;
        for (int t = 16; t < 70; ++t)
        {
            noteOf[static_cast<size_t>(t)] = 1;
            lead[static_cast<size_t>(t)] = 60.0f;
        }
        own[30] = own[31] = nan; // unpitched inside the note
        const auto offset = DoubleTuning::unisonOffsets(own, lead, noteOf);
        CHECK(offset[12] < -0.3f);
        CHECK(std::abs(offset[30] - offset[40]) < 0.02f);
    }

    std::printf("DoubleTimingTests passed\n");
    return 0;
}
