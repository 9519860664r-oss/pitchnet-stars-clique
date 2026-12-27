#include "UnisonCoordinator.h"

#include "InstanceRegistry.h"
#include "PluginProcessor.h"
#include "../Models/ProjectSerializer.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../UI/IMainView.h"
#include "../Utils/DoubleTuning.h"
#include "../Utils/CurveResampler.h"
#include "../Utils/BasePitchCurve.h"
#include "../Utils/PerfTrace.h"
#include "../Utils/NoteTimeMap.h"
#include "../Utils/TimingAligner.h"

#include <algorithm>
#include <cmath>

#include <limits>

namespace
{
UnisonCoordinator *instance = nullptr;
int users = 0;

bool hasUnisonNotes(const Project *project)
{
  if (project == nullptr)
    return false;
  for (const auto &note : project->getNotes())
    if (note.hasUnisonSource())
      return true;
  return false;
}

// Published projects keep the source fingerprints instead of the mel.
// Use them for the timing probe as well as for pitch alignment.
TimingAligner::Features sourceFeatures(const AudioData &audio)
{
  if (!audio.alignFeatures.empty())
    return {static_cast<int>(audio.alignFeatures.size()) / TimingAligner::kDims, audio.alignFeatures};
  return TimingAligner::fromMel(audio.melSpectrogram, audio.voicedMask);
}

/** A project's fingerprints along its output timeline: retimed notes read
    their source frames through their time maps. */
TimingAligner::Features outputFeatures(const Project &project)
{
  auto features = sourceFeatures(project.getAudioData());
  constexpr int dims = TimingAligner::kDims;
  const int frames = features.frames;
  if (frames <= 0)
    return features;
  std::vector<float> source;
  for (const auto &note : project.getNotes())
  {
    if (note.isRest() || (note.getStartFrame() == note.getSrcStartFrame() &&
                          note.getEndFrame() == note.getSrcEndFrame() &&
                          note.getWarpAnchors().empty()))
      continue;
    if (source.empty())
      source = features.data;
    const auto knots = NoteTimeMap::knots(note);
    for (int t = std::max(0, note.getStartFrame()); t < std::min(frames, note.getEndFrame()); ++t)
    {
      const int s = std::clamp(static_cast<int>(std::lround(NoteTimeMap::sourceFrameFor(knots, t))), 0,
                               frames - 1);
      std::copy(source.begin() + static_cast<std::ptrdiff_t>(s) * dims,
                source.begin() + static_cast<std::ptrdiff_t>(s + 1) * dims,
                features.data.begin() + static_cast<std::ptrdiff_t>(t) * dims);
    }
  }
  return features;
}

/** The lead's fingerprints along its output timeline (it publishes them). */
TimingAligner::Features guideFeatures(const Project &lead)
{
  if (lead.getAudioData().alignFeatures.empty())
    return {};
  return outputFeatures(lead);
}

/** True where a note sounds pitched: voiced, and not in its sibilants. */
bool pitchedAt(const std::vector<NoteTimeMap::Knot> &knots, const NoteTimeMap::SibilantBounds &bounds,
               const std::vector<bool> &voiced, int frame)
{
  if (frame + 0.5 < bounds.headEnd || frame + 0.5 >= bounds.tailStart)
    return false;
  if (voiced.empty())
    return true;
  const int s = static_cast<int>(std::lround(NoteTimeMap::sourceFrameFor(knots, frame)));
  return s >= 0 && s < static_cast<int>(voiced.size()) && voiced[static_cast<size_t>(s)];
}

/** The base curve rendering builds for notes at these pitches (the same
    segments PitchCurveProcessor makes from them). */
template <typename NoteType>
std::vector<float> baseCurveFor(const std::vector<NoteType *> &notes, const std::vector<float> &midi,
                                int totalFrames, bool includeLocalEdits = false)
{
  std::vector<BasePitchCurve::NoteSegment> segments;
  segments.reserve(notes.size());
  for (size_t i = 0; i < notes.size(); ++i)
    segments.push_back({notes[i]->getStartFrame(), notes[i]->getEndFrame(),
                        includeLocalEdits ? midi[i] + notes[i]->getPitchOffset() -
                            (notes[i]->getTiltLeft() + notes[i]->getTiltRight()) / 2.0f : midi[i]});
  std::sort(segments.begin(), segments.end(),
            [](const auto &a, const auto &b) { return a.startFrame < b.startFrame; });
  auto base = BasePitchCurve::generateForNotes(segments, totalFrames);
  base.resize(static_cast<size_t>(std::max(0, totalFrames)), 0.0f);
  return base;
}

/** Applies (or undoes) unison on `project`. Returns true when a note moved.
    With `dryRun` nothing is changed: it only tells whether anything would
    (so a track is copied and re-rendered only when it has to be).
    Natural unison (DoubleTuning::unisonOffsets): the double keeps its own
    vibrato, jitter and transitions and takes the lead's note centres and
    drift, compared at the moments both sing the same sound. */
bool applyUnison(Project &project, const Project *lead, bool on, float strength,
                 UnisonDetail::Alignment &alignment, bool dryRun, std::vector<bool> *legacyMatches = nullptr)
{
  const bool legacyProbe = legacyMatches != nullptr;
  std::vector<Note *> notes;
  for (auto &note : project.getNotes())
    if (!note.isRest() && note.getEndFrame() > note.getStartFrame())
      notes.push_back(&note);
  std::sort(notes.begin(), notes.end(),
            [](const Note *a, const Note *b) { return a->getStartFrame() < b->getStartFrame(); });

  int first = std::numeric_limits<int>::max(), last = -1;
  auto touched = [&](const Note &note) {
    first = std::min(first, note.getStartFrame());
    last = std::max(last, note.getEndFrame());
  };
  auto finish = [&]() {
    if (dryRun || last < first)
      return false;
    PitchCurveProcessor::rebuildBaseFromNotes(project);
    project.markNoteEditDirtyRange(first, last);
    project.setModified(true);
    return true;
  };

  const auto &audio = project.getAudioData();
  int totalFrames = audio.getNumFrames();
  if (totalFrames <= 0)
    totalFrames = static_cast<int>(audio.basePitch.size());
  if (on && (lead == nullptr || totalFrames <= 0 || lead->getAudioData().basePitch.empty()))
    return false;
  const bool active = on && lead != nullptr && !notes.empty() && totalFrames > 0 &&
                      !lead->getAudioData().basePitch.empty();

  if (!active)
  {
    // Back to its own pitch and contour.
    for (auto *note : notes)
    {
      if (!note->hasUnisonSource() || note->isDoubleLocked())
        continue;
      if (dryRun)
        return true;
      note->setMidiNoteFromPitchCorrection(note->withUnisonMidiEdit(note->getUnisonSourceMidi()));
      auto restored = note->getUnisonSourceDelta();
      if (restored.empty())
        restored.resize(note->getBakedDeltaPitch().size());
      const bool edited = DoubleTuning::carryContourEdits(restored, note->getBakedDeltaPitch(),
                                                          note->getUnisonTargetDelta());
      if (edited || note->getUnisonSourceWasBaked())
        note->setBakedDeltaPitch(std::move(restored));
      else
        note->clearBakedDeltaPitch();
      note->clearUnisonSource();
      note->markDirty();
      note->markSynthDirty();
      touched(*note);
    }
    return finish();
  }

  // Compare the old follower per note; a temporary edit in one phrase must
  // not migrate the rest of a saved performance. A match can also bring a
  // note back to its exact archived target when its lead edit is cancelled.
  std::vector<bool> keepSaved;
  if (!legacyProbe && std::any_of(notes.begin(), notes.end(), [](const Note *note) {
        return !note->isDoubleLocked() &&
               (note->hasLegacyUnisonTarget() || note->getSavedLegacyUnison());
      }))
  {
    keepSaved.resize(notes.size());
    applyUnison(project, lead, on, strength, alignment, true, &keepSaved);
    bool unchanged = true;
    for (size_t i = 0; i < notes.size(); ++i)
      if (!notes[i]->isDoubleLocked() && !(keepSaved[i] && notes[i]->hasLegacyUnisonTarget()))
      {
        unchanged = false;
        break;
      }
    if (unchanged)
      return false;
  }

  // The double as sung: each note's own pitch and contour.
  std::vector<float> sourceMidi(notes.size());
  std::vector<std::vector<float>> sourceDelta(notes.size());
  std::vector<char> sourceBaked(notes.size());
  for (size_t i = 0; i < notes.size(); ++i)
  {
    const auto *note = notes[i];
    const bool had = note->hasUnisonSource() && !note->isDoubleLocked();
    sourceMidi[i] = had ? note->getUnisonSourceMidi() : note->getMidiNote();
    sourceDelta[i] = had ? note->getUnisonSourceDelta() : note->getActiveDeltaPitch();
    sourceBaked[i] = had ? note->getUnisonSourceWasBaked() : note->hasBakedDeltaPitch();
  }
  // The renderer applies the double's tilt and offset *after* following.
  // Feeding those controls back into the comparison would cancel the edit.
  const auto ownBase = baseCurveFor(notes, sourceMidi, totalFrames, legacyProbe);
  const float nan = std::nanf("");
  std::vector<float> ownPitch(static_cast<size_t>(totalFrames), nan);   // every note frame
  std::vector<float> ownPitched(static_cast<size_t>(totalFrames), nan); // pitched frames only
  std::vector<int> noteOf(static_cast<size_t>(totalFrames), -1);
  for (size_t i = 0; i < notes.size(); ++i)
  {
    const auto &note = *notes[i];
    if (note.isDoubleLocked())
      continue;
    const int frames = note.getEndFrame() - note.getStartFrame();
    const auto delta = sourceDelta[i].empty()
                           ? std::vector<float>(static_cast<size_t>(frames), 0.0f)
                           : NoteTimeMap::toOutput(sourceDelta[i], note, frames);
    const auto knots = NoteTimeMap::knots(note);
    const auto bounds = NoteTimeMap::sibilantBounds(note);
    for (int t = std::max(0, note.getStartFrame()); t < std::min(totalFrames, note.getEndFrame()); ++t)
    {
      const float pitch =
          ownBase[static_cast<size_t>(t)] + delta[static_cast<size_t>(t - note.getStartFrame())];
      ownPitch[static_cast<size_t>(t)] = pitch;
      noteOf[static_cast<size_t>(t)] = static_cast<int>(i);
      if (pitchedAt(knots, bounds, audio.voicedMask, t))
        ownPitched[static_cast<size_t>(t)] = pitch;
    }
  }

  // The lead's pitch wherever it sings pitched, and its slow part: its
  // note pitches (base curve) plus the slow movement inside each note.
  const auto &leadAudio = lead->getAudioData();
  const int leadFrames =
      static_cast<int>(std::min(leadAudio.basePitch.size(), leadAudio.deltaPitch.size()));
  std::vector<float> leadDelta(static_cast<size_t>(leadFrames), nan);
  std::vector<float> recordedDelta(legacyProbe ? 0 : static_cast<size_t>(leadFrames), nan);
  std::vector<float> recordedBase;
  std::vector<int> leadNoteOf(static_cast<size_t>(leadFrames), -1);
  {
    std::vector<const Note *> leadNotes;
    for (const auto &note : lead->getNotes())
      if (!note.isRest() && note.getEndFrame() > note.getStartFrame())
        leadNotes.push_back(&note);
    std::sort(leadNotes.begin(), leadNotes.end(),
              [](const Note *a, const Note *b) { return a->getStartFrame() < b->getStartFrame(); });
    if (!legacyProbe)
    {
      std::vector<float> recordedMidi;
      recordedMidi.reserve(leadNotes.size());
      for (const auto *note : leadNotes)
        recordedMidi.push_back(note->getOriginalMidiNote());
      recordedBase = baseCurveFor(leadNotes, recordedMidi, leadFrames);
    }
    for (size_t i = 0; i < leadNotes.size(); ++i)
    {
      const auto &note = *leadNotes[i];
      const auto original = !legacyProbe && note.hasOriginalDeltaPitch()
          ? NoteTimeMap::toOutput(note.getOriginalDeltaPitch(), note, note.getDurationFrames())
          : std::vector<float>{};
      const auto knots = NoteTimeMap::knots(note);
      const auto bounds = NoteTimeMap::sibilantBounds(note);
      for (int t = std::max(0, note.getStartFrame()); t < std::min(leadFrames, note.getEndFrame()); ++t)
      {
        leadNoteOf[static_cast<size_t>(t)] = static_cast<int>(i);
        const float base = leadAudio.basePitch[static_cast<size_t>(t)];
        const float delta = leadAudio.deltaPitch[static_cast<size_t>(t)];
        if (base > 0.0f && std::isfinite(delta) && pitchedAt(knots, bounds, leadAudio.voicedMask, t))
        {
          leadDelta[static_cast<size_t>(t)] = delta;
          if (!legacyProbe)
            recordedDelta[static_cast<size_t>(t)] = original.empty()
                ? delta : original[static_cast<size_t>(t - note.getStartFrame())];
        }
      }
    }
  }
  const auto leadSlow = DoubleTuning::slowWithinNotes(leadDelta, leadNoteOf);
  const auto recordedSlow = legacyProbe ? std::vector<float>{}
                                       : DoubleTuning::slowWithinNotes(recordedDelta, leadNoteOf);
  std::vector<float> leadRef(static_cast<size_t>(leadFrames), nan);
  for (int t = 0; t < leadFrames; ++t)
    if (std::isfinite(leadDelta[static_cast<size_t>(t)]) && std::isfinite(leadSlow[static_cast<size_t>(t)]))
      leadRef[static_cast<size_t>(t)] = leadAudio.basePitch[static_cast<size_t>(t)] + leadSlow[static_cast<size_t>(t)];

  // Which lead moment each double frame sings (the same sound, found the
  // way Timing finds it); the same frame when either has no fingerprints.
  std::vector<std::pair<int, int>> spans;
  spans.reserve(notes.size());
  for (const auto *note : notes)
    spans.emplace_back(note->getStartFrame(), note->getEndFrame());
  TimingAligner::Options options;
  options.strength = 1.0;
  options.toleranceFrames = 0;
  const auto &shift = alignment.offsets(outputFeatures(project), guideFeatures(*lead),
                                         TimingAligner::phrasesFrom(std::move(spans)), options);
  std::vector<float> leadAt(static_cast<size_t>(totalFrames), nan);
  std::vector<float> leadEdits(legacyProbe ? 0 : static_cast<size_t>(totalFrames), 0.0f);
  for (int t = 0; t < totalFrames; ++t)
  {
    if (noteOf[static_cast<size_t>(t)] < 0)
      continue;
    const double move = t < static_cast<int>(shift.size()) ? shift[static_cast<size_t>(t)] : 0.0;
    const int g = static_cast<int>(std::lround(t + move));
    if (g >= 0 && g < leadFrames)
    {
      leadAt[static_cast<size_t>(t)] = leadRef[static_cast<size_t>(g)];
      const auto frame = static_cast<size_t>(g);
      if (!legacyProbe && std::isfinite(leadRef[frame]) && std::isfinite(recordedSlow[frame]))
        leadEdits[static_cast<size_t>(t)] = leadRef[frame] - (recordedBase[frame] + recordedSlow[frame]);
    }
  }

  // The double's slow part the same way: its note pitches plus the slow
  // movement inside each note. What is left of its pitch is its own life.
  std::vector<float> ownDelta(static_cast<size_t>(totalFrames), nan);
  for (int t = 0; t < totalFrames; ++t)
    if (std::isfinite(ownPitched[static_cast<size_t>(t)]))
      ownDelta[static_cast<size_t>(t)] = ownPitched[static_cast<size_t>(t)] - ownBase[static_cast<size_t>(t)];
  const auto ownSlow = DoubleTuning::slowWithinNotes(ownDelta, noteOf);
  std::vector<float> ownRef(static_cast<size_t>(totalFrames), nan);
  for (int t = 0; t < totalFrames; ++t)
    if (std::isfinite(ownDelta[static_cast<size_t>(t)]) && std::isfinite(ownSlow[static_cast<size_t>(t)]))
      ownRef[static_cast<size_t>(t)] = ownBase[static_cast<size_t>(t)] + ownSlow[static_cast<size_t>(t)];

  DoubleTuning::NaturalOptions response;
  response.legacyResponse = legacyProbe;
  std::vector<bool> matchedNotes(notes.size(), false);
  const auto offset = DoubleTuning::unisonOffsets(ownRef, leadAt, noteOf, response, leadEdits, &matchedNotes);
  const float s = std::clamp(strength, 0.0f, 1.0f);

  // New note pitches (their centres moved by the offset), then contours
  // that make base + contour the double's own pitch plus the offset.
  std::vector<float> targetMidi(notes.size());
  for (size_t i = 0; i < notes.size(); ++i)
  {
    const auto &note = *notes[i];
    double sum = 0.0;
    int count = 0;
    for (int t = std::max(0, note.getStartFrame()); t < std::min(totalFrames, note.getEndFrame()); ++t)
    {
      sum += offset[static_cast<size_t>(t)];
      ++count;
    }
    targetMidi[i] = sourceMidi[i] + s * static_cast<float>(count > 0 ? sum / count : 0.0);
  }
  const auto targetBase = baseCurveFor(notes, targetMidi, totalFrames, legacyProbe);

  for (size_t i = 0; i < notes.size(); ++i)
  {
    auto *note = notes[i];
    if (note->isDoubleLocked() || (!matchedNotes[i] && !legacyProbe && !note->hasUnisonSource()))
      continue;
    const auto &saved = note->getSavedLegacyUnison();
    if (legacyProbe && !saved && !note->hasLegacyUnisonTarget())
      continue;
    if (!keepSaved.empty() && keepSaved[i] && !saved)
      continue;
    const int frames = note->getEndFrame() - note->getStartFrame();
    std::vector<float> contour(static_cast<size_t>(frames), 0.0f);
    for (int k = 0; k < frames; ++k)
    {
      const int t = note->getStartFrame() + k;
      if (t >= 0 && t < totalFrames && std::isfinite(ownPitch[static_cast<size_t>(t)]))
        contour[static_cast<size_t>(k)] = ownPitch[static_cast<size_t>(t)] +
                                          s * offset[static_cast<size_t>(t)] -
                                          targetBase[static_cast<size_t>(t)];
    }
    contour = NoteTimeMap::storedContour(*note, std::move(contour));
    if (legacyMatches)
    {
      const float reference = saved ? saved->midi : note->getUnisonTargetMidi();
      const auto &referenceDelta = saved ? saved->delta : note->getUnisonTargetDelta();
      (*legacyMatches)[i] = std::abs(targetMidi[i] - reference) <= 1.0e-4f &&
          !DoubleTuning::unisonContourChanged(contour, referenceDelta, referenceDelta);
      continue; // probe only, and visit every note
    }
    const bool restore = !keepSaved.empty() && keepSaved[i] && saved;
    if (restore)
    {
      if (dryRun)
        return true;
      // Keep manual changes made before or during the lead edit. In the
      // common case of no new manual edit, restore the original bits.
      note->restoreLegacyUnison();
      note->markDirty();
      note->markSynthDirty();
      touched(*note);
      continue;
    }
    const float editedMidi = note->withUnisonMidiEdit(targetMidi[i]);
    const bool moveMidi = std::abs(note->getMidiNote() - editedMidi) > 1.0e-4f;
    const auto &current = note->getBakedDeltaPitch();
    const auto &previous = note->getUnisonTargetDelta();
    const bool moveContour = DoubleTuning::unisonContourChanged(contour, current, previous);
    if (note->hasUnisonTarget() && !moveMidi && !moveContour)
      continue;
    if (dryRun)
      return true;
    if (!note->hasUnisonSource())
    {
      note->setUnisonSourceMidi(sourceMidi[i]);
      note->setUnisonSourceDelta(sourceDelta[i], sourceBaked[i] != 0);
    }
    note->rememberLegacyUnison();
    if (moveMidi)
      note->setMidiNoteFromPitchCorrection(editedMidi);
    if (moveContour)
    {
      auto edited = contour;
      DoubleTuning::carryContourEdits(edited, current, previous);
      note->setBakedDeltaPitch(std::move(edited));
    }
    // Keep the baseline for each unchanged component. Otherwise repeated
    // sub-threshold changes could accumulate as a fictitious manual edit.
    if (!moveContour && !previous.empty())
      contour = previous;
    note->followUnisonTarget(!moveMidi && note->hasUnisonTarget() ? note->getUnisonTargetMidi() : targetMidi[i],
                          std::move(contour));
    note->markDirty();
    note->markSynthDirty();
    touched(*note);
  }
  return finish();
}

struct NoteTiming
{
  int start = 0;
  int end = 0;
  std::vector<Note::WarpAnchor> anchors;
  bool operator==(const NoteTiming &o) const
  {
    return start == o.start && end == o.end && anchors == o.anchors;
  }
};

/**
 * Applies (or undoes) timing alignment on a double: its
 * sound is matched to the lead's frame by frame, and each note moves (and
 * warps inside) toward where the lead sings the same syllable, by the
 * strength. Its sibilants move without stretching. Switching off puts every
 * note back on its own timing. Returns true when a note moved.
 */
bool applyTiming(Project &project, const Project *lead, bool on, float strength,
                 UnisonDetail::Alignment &alignment, bool dryRun)
{
  std::vector<Note *> notes;
  for (auto &note : project.getNotes())
    if (!note.isRest() && note.getSrcDurationFrames() > 0)
      notes.push_back(&note);
  std::sort(notes.begin(), notes.end(),
            [](const Note *a, const Note *b) { return a->getSrcStartFrame() < b->getSrcStartFrame(); });

  auto ownOf = [](const Note &note) {
    return note.hasAlignSource()
               ? NoteTiming{note.getAlignSourceStart(), note.getAlignSourceEnd(), note.getAlignSourceAnchors()}
               : NoteTiming{note.getStartFrame(), note.getEndFrame(), note.getWarpAnchors()};
  };

  const auto &audio = project.getAudioData();
  // Missing fingerprints during load are not a Timing Off command either.
  if (on && (lead == nullptr || lead->getAudioData().alignFeatures.empty() ||
             (audio.melSpectrogram.empty() && audio.alignFeatures.empty())))
    return false;
  const bool active = on && lead != nullptr && !lead->getAudioData().alignFeatures.empty() &&
                      (!audio.melSpectrogram.empty() || !audio.alignFeatures.empty()) && !notes.empty();
  std::vector<NoteTiming> targets;
  targets.reserve(notes.size());
  if (active)
  {
    std::vector<std::pair<int, int>> spans;
    spans.reserve(notes.size());
    for (const auto *note : notes)
      spans.emplace_back(note->getSrcStartFrame(), note->getSrcEndFrame());
    TimingAligner::Options options;
    options.strength = juce::jlimit(0.0f, 1.0f, strength);
    const auto &offsets = alignment.offsets(sourceFeatures(audio), guideFeatures(*lead),
                                             TimingAligner::phrasesFrom(std::move(spans)), options);
    auto offAt = [&](double src) {
      if (offsets.empty())
        return 0.0;
      const int i = std::clamp(static_cast<int>(std::lround(src)), 0,
                               static_cast<int>(offsets.size()) - 1);
      return offsets[static_cast<size_t>(i)];
    };
    int previousEnd = std::numeric_limits<int>::min();
    for (const auto *note : notes)
    {
      const int s0 = note->getSrcStartFrame(), s1 = note->getSrcEndFrame();
      const int length = s1 - s0;
      int head = std::max(0, note->getSibilantHead());
      int tail = std::max(0, note->getSibilantTail());
      if (note->isAllSibilant() || head + tail >= length)
        head = tail = 0;
      // The musical start and end: after / before the sibilants, which
      // move with them unstretched.
      const double musicalStart = s0 + head, musicalEnd = s1 - tail;
      const double newMusicalStart = musicalStart + offAt(musicalStart);
      const double newMusicalEnd = musicalEnd + offAt(musicalEnd - 1.0);
      NoteTiming t;
      t.start = static_cast<int>(std::lround(newMusicalStart)) - head;
      t.end = static_cast<int>(std::lround(newMusicalEnd)) + tail;
      t.start = std::max(t.start, previousEnd);
      t.end = std::max(t.end, t.start + std::max(2, length / 4));
      // Inside the note: pin the moments that do not follow a straight
      // stretch (a syllable longer or shorter than the lead's).
      const double span = musicalEnd - musicalStart;
      const double newSpan = newMusicalEnd - newMusicalStart;
      if (span > 8.0 && newSpan > 1.0)
        for (double p = musicalStart + 6.0; p < musicalEnd - 3.0; p += 6.0)
        {
          const double dst = p + offAt(p);
          const double straight = newMusicalStart + (p - musicalStart) * newSpan / span;
          if (std::abs(dst - straight) < 0.6)
            continue;
          Note::WarpAnchor anchor;
          anchor.src = static_cast<float>((p - s0) / length);
          anchor.dst = static_cast<float>((dst - t.start) / static_cast<double>(t.end - t.start));
          if (anchor.dst > 0.0f && anchor.dst < 1.0f &&
              (t.anchors.empty() || (anchor.src > t.anchors.back().src && anchor.dst > t.anchors.back().dst)))
            t.anchors.push_back(anchor);
        }
      previousEnd = t.end;
      targets.push_back(std::move(t));
    }
  }

  // Follow the automatic shift, retaining independent edits to either edge
  // and any hand-adjusted warp. Pinned notes bound the space available to
  // their neighbours. Resolve conflicts before modifying any of the notes.
  std::vector<NoteTiming> edited;
  edited.reserve(notes.size());
  auto fixed = [active](const Note &note) {
    return note.isDoubleLocked() || (!active && !note.hasAlignSource());
  };
  for (size_t i = 0; i < notes.size(); ++i)
  {
    const auto &note = *notes[i];
    if (fixed(note))
    {
      edited.push_back({note.getStartFrame(), note.getEndFrame(), note.getWarpAnchors()});
      continue;
    }
    auto next = active ? targets[i] : ownOf(note);
    next.start += note.getStartFrame() - (note.hasAlignTarget() ? note.getAlignTargetStart() : note.getSrcStartFrame());
    next.end += note.getEndFrame() - (note.hasAlignTarget() ? note.getAlignTargetEnd() : note.getSrcEndFrame());
    if (note.hasAlignTarget() ? note.getWarpAnchors() != note.getAlignTargetAnchors()
                              : !note.getWarpAnchors().empty())
      next.anchors = note.getWarpAnchors();
    edited.push_back(std::move(next));
  }
  int limit = std::numeric_limits<int>::max();
  for (size_t i = notes.size(); i-- > 0;)
  {
    auto &next = edited[i];
    if (fixed(*notes[i]))
      limit = next.start;
    else if (limit != std::numeric_limits<int>::max())
    {
      next.end = std::min(next.end, limit);
      next.start = std::min(next.start, next.end - 1);
      --limit; // reserve at least one frame per note ahead of a pin
    }
  }
  int first = std::numeric_limits<int>::max(), last = -1;
  int previousEnd = std::numeric_limits<int>::min();
  for (size_t i = 0; i < notes.size(); ++i)
  {
    auto *note = notes[i];
    auto &next = edited[i];
    if (fixed(*note))
    {
      previousEnd = next.end;
      continue;
    }
    next.start = std::max(next.start, previousEnd);
    next.end = std::max(next.end, next.start + 1);
    previousEnd = next.end;
    const NoteTiming current{note->getStartFrame(), note->getEndFrame(), note->getWarpAnchors()};
    const bool moves = !(next == current);
    if (!moves && active)
      continue;
    if (dryRun)
      return true;
    if (active)
    {
      if (!note->hasAlignSource())
        note->setAlignSource(note->getSrcStartFrame(), note->getSrcEndFrame(), current.anchors);
      note->setAlignTarget(targets[i].start, targets[i].end, std::move(targets[i].anchors));
    }
    first = std::min({first, current.start, next.start});
    last = std::max({last, current.end, next.end});
    note->setStartFrame(next.start);
    note->setEndFrame(next.end);
    note->setWarpAnchors(next.anchors);
    if (!active)
      note->clearAlignSource();
    note->markDirty();
    note->markSynthDirty();
  }
  if (dryRun || last < first)
    return false;
  PitchCurveProcessor::rebuildBaseFromNotes(project);
  project.markNoteEditDirtyRange(first, last);
  project.setModified(true);
  return true;
}

bool hasAlignedNotes(const Project *project)
{
  if (project == nullptr)
    return false;
  for (const auto &note : project->getNotes())
    if (note.hasAlignSource())
      return true;
  return false;
}

/** Timing first (the doubles' syllables to the lead's), then pitch. */
bool applyDoubles(Project &project, const Project *lead, bool unisonOn, float unisonStrength,
                  bool timingOn, float timingStrength, UnisonDetail::FollowState &state,
                  bool dryRun = false)
{
  // The host can restore a double before its guide. Missing analysis is
  // not an Off gesture; keep the saved curves and warp anchors untouched.
  if ((unisonOn || timingOn) && lead == nullptr)
    return false;
  const bool timed = (timingOn || hasAlignedNotes(&project)) &&
                     applyTiming(project, lead, timingOn, timingStrength, state.timing, dryRun);
  if (dryRun && timed)
    return true;
  const bool tuned = (unisonOn || hasUnisonNotes(&project)) &&
                     applyUnison(project, lead, unisonOn, unisonStrength, state.pitch, dryRun);
  return timed || tuned;
}
} // namespace

void UnisonCoordinator::retain()
{
  if (users++ == 0 && instance == nullptr)
    instance = new UnisonCoordinator();
}

void UnisonCoordinator::release()
{
  if (--users <= 0)
  {
    users = 0;
    delete instance;
    instance = nullptr;
  }
}

bool UnisonCoordinator::applyToDouble(Project &project, const Project *lead, bool unisonOn,
                                      float unisonStrength, bool timingOn, float timingStrength)
{
  UnisonDetail::FollowState state;
  return applyDoubles(project, (unisonOn || timingOn) ? lead : nullptr, unisonOn, unisonStrength,
                      timingOn, timingStrength, state);
}

void UnisonCoordinator::poke()
{
  if (instance != nullptr)
    instance->update();
}

// A lead edit reaches its doubles this long after the last change (a burst
// of changes, such as a macro preview, is followed once it stops).
constexpr int kFollowDelayMs = 90;

bool UnisonCoordinator::deferRenderForDouble(std::uint64_t trackId)
{
  if (instance == nullptr)
    return false;
  const auto entries = InstanceRegistry::get().list();
  const auto track = std::find_if(entries.begin(), entries.end(), [trackId](const auto &entry) {
    return entry.id == trackId && entry.role == InstanceRegistry::Double &&
           entry.groupId.isNotEmpty();
  });
  if (track == entries.end())
    return false;
  const bool followsLead = std::any_of(entries.begin(), entries.end(), [&](const auto &entry) {
    return entry.role == InstanceRegistry::Lead && entry.groupId == track->groupId &&
           (entry.unisonOn || entry.timingOn);
  });
  if (!followsLead)
    return false;

  instance->pendingRenders.insert(trackId);
  if (!instance->passRunning && !instance->isTimerRunning())
    instance->startTimer(kFollowDelayMs);
  return true;
}

UnisonCoordinator::UnisonCoordinator()
{
  InstanceRegistry::get().addChangeListener(this);
  cleanup.startTimer(250);
}

UnisonCoordinator::~UnisonCoordinator()
{
  cleanup.stopTimer();
  stopTimer();
  InstanceRegistry::get().removeChangeListener(this);
}

void UnisonCoordinator::CacheCleanup::timerCallback()
{
  InstanceRegistry::get().visitOwners([](void *owner) {
    static_cast<PitchNetAudioProcessor *>(owner)->getRealtimeProcessor().collectRetiredCaches();
  });
}

void UnisonCoordinator::changeListenerCallback(juce::ChangeBroadcaster *)
{
  // Restarts the wait on every change; a pass already running picks the
  // change up on its next step instead.
  if (!passRunning)
    startTimer(kFollowDelayMs);
}

void UnisonCoordinator::timerCallback()
{
  stopTimer();
  update();
}

bool UnisonCoordinator::prepareAlignment(std::uint64_t id,
                                          const std::shared_ptr<const Project> &playback,
                                          const std::shared_ptr<const Project> &guide)
{
  if (!playback || !guide || !playback->getAudioData().deferredMel ||
      !guide->getAudioData().alignFeatures.empty() || guide->getNotes().empty())
    return false;
  auto &pending = preparingAlignment[id];
  if (const auto job = pending.lock(); job && job->playback.lock() == playback && job->guide.lock() == guide)
    return true;
  // Neither the queue nor the coordinator owns a retired take. A dismissed
  // job expires even if the snapshot changed without a new note revision.
  auto job = std::make_shared<AlignmentJob>(AlignmentJob{playback, guide});
  pending = job;
  if (!alignmentWorkers)
    alignmentWorkers = PitchNetAudioProcessor::acquireHeadlessWorkers();
  alignmentWorkers->addJob([id, job] {
    const auto source = job->playback.lock();
    const auto current = job->guide.lock();
    if (!source || !current)
      return;
    const auto &data = source->getAudioData();
    auto features = TimingAligner::fromMel(ProjectSerializer::computeSourceMel(data), data.voicedMask);
    InstanceRegistry::get().publishAlignment(id, source, current, std::move(features.data));
  });
  return true;
}

void UnisonCoordinator::update()
{
  for (auto it = preparingAlignment.begin(); it != preparingAlignment.end();)
    if (it->second.expired())
      it = preparingAlignment.erase(it);
    else
      ++it;
  const auto entries = InstanceRegistry::get().list();
  // Drop the fingerprints when a processor is removed from the host.
  for (auto it = applied.begin(); it != applied.end();)
    if (std::none_of(entries.begin(), entries.end(),
                     [&](const auto &entry) { return entry.id == it->first; }))
      it = applied.erase(it);
    else
      ++it;
  std::map<juce::String, const InstanceRegistry::Entry *> leads;
  for (const auto &entry : entries)
    if (entry.role == InstanceRegistry::Lead && entry.groupId.isNotEmpty())
      leads[entry.groupId] = &entry;

  // The notes each track has now (published as soon as they are edited,
  // before rendering), else its last rendered snapshot.
  auto notesOf = [](const InstanceRegistry::Entry &entry) -> const Project * {
    return entry.notes != nullptr ? entry.notes.get() : entry.snapshot.get();
  };

  bool needsRetry = false;
  std::set<std::uint64_t> awaitingAlignment;
  for (const auto &entry : entries)
  {
    const InstanceRegistry::Entry *lead = nullptr;
    if (entry.role == InstanceRegistry::Double)
      if (auto it = leads.find(entry.groupId); it != leads.end())
        lead = it->second;
    const Project *leadNotes = lead != nullptr ? notesOf(*lead) : nullptr;
    // Assignment was restored, but the host may not have published the lead
    // yet. Explicitly removing the assignment (role None) still restores.
    if (entry.role == InstanceRegistry::Double && entry.groupId.isNotEmpty() &&
        (lead == nullptr || leadNotes == nullptr))
      continue;
    const bool on = lead != nullptr && lead->unisonOn && leadNotes != nullptr;
    const bool timingOn = lead != nullptr && lead->timingOn && leadNotes != nullptr;
    if (on || timingOn)
    {
      // A closed insert can play before its analysis is needed. Never let a
      // partially prepared pair fall back to a different alignment algorithm.
      const bool leadPending = prepareAlignment(lead->id, lead->snapshot, lead->notes);
      const bool doublePending = prepareAlignment(entry.id, entry.snapshot, entry.notes);
      if (leadPending || doublePending)
      {
        awaitingAlignment.insert(entry.id);
        needsRetry = true;
        continue;
      }
    }

    // Nothing to do for tracks that neither follow a lead nor still carry
    // notes that did.
    if (!on && !timingOn && !hasUnisonNotes(notesOf(entry)) && !hasAlignedNotes(notesOf(entry)))
    {
      applied.erase(entry.id);
      continue;
    }

    // Include staged double edits before flushing their render. Waiting for
    // the audio revision would realign a retimed double only after it rendered.
    const juce::String settings =
        (on || timingOn)
            ? juce::String(static_cast<juce::int64>(lead->id)) + ":" +
                  juce::String(static_cast<juce::int64>(lead->notesRevision)) + ":" +
                  (on ? juce::String(lead->unisonStrength, 4) : juce::String("-")) + ":" +
                  (timingOn ? juce::String(lead->timingStrength, 4) : juce::String("-")) + ":"
            : juce::String("off:");
    const auto signature = settings + juce::String(static_cast<juce::int64>(entry.notesRevision));
    auto &state = applied[entry.id];
    if (state.signature == signature)
      continue;
    auto *owner = static_cast<PitchNetAudioProcessor *>(entry.owner);
    if (owner == nullptr)
      continue;
    // The lead publishes again on commit. Revisiting a busy double just to
    // compare its notes would cancel the render that is producing its audio.
    if (owner->isPluginRenderBusy()) {
      needsRetry = true;
      continue;
    }
    state.signature = signature;
    if (!on)
      state.pitch = {};
    if (!timingOn)
      state.timing = {};
    const float strength = on ? lead->unisonStrength : 0.0f;
    const float timingStrength = timingOn ? lead->timingStrength : 0.0f;
    // Arm the next tick after the expensive work. Arming before it can
    // leave the next timer already due and block user input for two tracks.
    passRunning = true;
    PerfTrace::Scope scope("unison apply #" + juce::String(static_cast<juce::int64>(entry.id)));
    bool changed = false;
    auto apply = [&](Project &project) {
      changed = applyDoubles(project, (on || timingOn) ? leadNotes : nullptr, on, strength,
                             timingOn, timingStrength, state);
      return changed;
    };
    if (auto *view = owner->getMainComponent())
    {
      // Its window is open: edit that window's project; it redraws and renders.
      if (auto *project = view->getProject())
        if (apply(*project))
          view->notifyProjectEditedExternally(true);
    }
    else if (owner->getHeadlessProject() != nullptr)
    {
      // Window closed: edit the project it plays in place (its render
      // backend, kept current, so nothing is copied) and render it when a
      // note moved. One pass: aligning a whole song costs tens of ms.
      // A freshly loaded insert has no writable backend yet. Check the
      // lightweight guide before copying all its audio for an unchanged group.
      bool needsEdit = true;
      if (owner->needsHeadlessBackend() && entry.notes) {
        auto probe = entry.notes->makeLightCopy(false, false);
        needsEdit = applyDoubles(*probe, (on || timingOn) ? leadNotes : nullptr,
                                 on, strength, timingOn, timingStrength, state, true);
      }
      if (needsEdit && owner->needsHeadlessBackend() && owner->prepareHeadlessBackendAsync()) {
        // Re-evaluate the latest lead and group once the writable copy exists.
        applied.erase(entry.id);
        startTimer(5);
        return;
      }
      if (needsEdit)
        owner->editAndRenderHeadless(apply);
    }
    // Publishing our own edit stages the render synchronously. Only skip
    // that single revision; a new edit or a committed render still gets
    // checked against the latest lead.
    if (changed && pendingRenders.count(entry.id) != 0)
    {
      for (const auto &staged : InstanceRegistry::get().list())
        if (staged.id == entry.id && staged.revision == entry.revision &&
            staged.notesRevision == entry.notesRevision + 1)
          applied[entry.id].signature = settings + juce::String(static_cast<juce::int64>(staged.notesRevision));
    }
    startTimer(5);
    return;
  }
  // Restoring a rendered undo can finish synchronously. Flushing every
  // double here would keep the message thread busy for an entire group.
  for (auto it = pendingRenders.begin(); it != pendingRenders.end();)
  {
    auto *owner = static_cast<PitchNetAudioProcessor *>(InstanceRegistry::get().ownerOf(*it));
    if (owner && (awaitingAlignment.count(*it) || owner->isPluginRenderBusy()))
    {
      ++it;
      continue;
    }
    it = pendingRenders.erase(it);
    if (!owner)
      continue;
    passRunning = true;
    owner->flushDeferredPluginRender();
    startTimer(5);
    return;
  }
  passRunning = false;
  if (needsRetry || !pendingRenders.empty())
    startTimer(kFollowDelayMs);
}
