#include "IncrementalSynthesizer.h"
#include "FormantShifter.h"
#include "LocalPitchMask.h"
#include "OriginalWaveformRestore.h"
#include "RenderTransaction.h"
#include "PitchDrawSplices.h"
#include "../../Utils/NoteGainCurve.h"
#include "../../Utils/AnalysisChannel.h"
#include "../../Utils/StereoRender.h"
#include "../../Utils/AppLogger.h"
#include "../../Utils/Constants.h"
#include "../../Utils/Localization.h"
#include "../../Utils/TimingRegionUtils.h"
#include "../../Utils/NoteTimeMap.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {
constexpr int kAdjacentFrameTolerance = 1;
constexpr int kTimingClearFadeSamples = 128;

struct EditedClusterSelection {
  std::vector<uint8_t> members;
  int startFrame = -1;
  int endFrame = -1;
};

struct PreservedTimingSpan {
  int sourceStart = 0;
  int sourceEnd = 0;
  int destinationStart = 0;
  int destinationEnd = 0;
  bool leading = false;
};

struct AudioMovePatch {
  int destinationStartSample = 0;
  juce::AudioBuffer<float> samples;
  int clearStartSample = -1;
  int clearEndSample = -1;
  bool releaseBeforeClear = false;
  bool attackAfterClear = false;
};

struct CommitFrameRange {
  int start = 0;
  int end = 0;
};

bool hasTimingEdit(const Note &note) {
  return note.getStartFrame() != note.getSrcStartFrame() ||
         note.getEndFrame() != note.getSrcEndFrame() ||
         !note.getWarpAnchors().empty();
}

// A timing edit needs a broad waveform commit only while its output position
// differs from the position already represented in the composite waveform.
// A note can remain timing-edited after that render, so comparing against the
// immutable source bounds here would incorrectly broaden later pitch commits.
bool hasPendingTimingPositionChange(const Note &note) {
  // Which position this note's audio currently occupies in the composite.
  //
  // The rendered frames only mean anything once something has actually been
  // rendered: they are stamped at construction and are not maintained by
  // setStartFrame, so on a note that has never been rendered they are a
  // stale snapshot of wherever the note was first created. Measured on a
  // freshly detected take: cur=[12,41) src=[12,41) rendered=[14,41) - two
  // frames of drift, no timing edit anywhere, yet the naive comparison
  // reported a pending move. That false positive sets needsF0RangeCommit,
  // which replaces the commit range for one note with the entire F0 dirty
  // range: a single pitch edit rewriting 1.74 s of a 2.4 s region.
  //
  // Before the first render the note's audio is still sitting at its source
  // position, so that is what a move has to be measured against. This keeps
  // the case the expansion exists for - a note retimed but not yet rendered
  // still reports the move, and both its old and new positions get
  // committed - while a pitch-only edit correctly reports none.
  const bool rendered = note.hasRenderedEdit();
  const int occupiedStart =
      rendered ? note.getRenderedStartFrame() : note.getSrcStartFrame();
  const int occupiedEnd =
      rendered ? note.getRenderedEndFrame() : note.getSrcEndFrame();

  return note.getStartFrame() != occupiedStart ||
         note.getEndFrame() != occupiedEnd;
}

std::vector<PreservedTimingSpan>
getPreservedTimingSpans(const Project &project, const Note &note) {
  std::vector<PreservedTimingSpan> spans;
  if (note.isRest())
    return spans;

  const auto region = timingRegions::getSourceRegion(project, note);
  if (note.getStartFrame() != note.getSrcStartFrame() &&
      timingRegions::isFirstNote(project, note)) {
    const int offset = note.getStartFrame() - note.getSrcStartFrame();
    if (region.start < note.getSrcStartFrame())
      spans.push_back({region.start, note.getSrcStartFrame(),
                       region.start + offset, note.getStartFrame(), true});
  }
  if (note.getEndFrame() != note.getSrcEndFrame() &&
      timingRegions::isLastNote(project, note)) {
    const int offset = note.getEndFrame() - note.getSrcEndFrame();
    if (note.getSrcEndFrame() < region.end)
      spans.push_back({note.getSrcEndFrame(), region.end, note.getEndFrame(),
                       region.end + offset, false});
  }
  return spans;
}

std::vector<float> interpolateMelFrame(
    const std::vector<std::vector<float>> &mel, double sourceFrame) {
  if (mel.empty())
    return {};

  sourceFrame = std::clamp(sourceFrame, 0.0,
                           static_cast<double>(mel.size() - 1));
  const int left = static_cast<int>(std::floor(sourceFrame));
  const int right = std::min(left + 1, static_cast<int>(mel.size()) - 1);
  const float amount = static_cast<float>(sourceFrame - left);
  const auto &before = mel[static_cast<size_t>(left)];
  const auto &after = mel[static_cast<size_t>(right)];
  const auto bins = before.empty() || after.empty() ?
      std::max(before.size(), after.size()) : std::min(before.size(), after.size());
  std::vector<float> frame(bins, 0.0f);
  for (size_t bin = 0; bin < bins; ++bin)
    frame[bin] = (before.empty() ? 0.0f : before[bin]) * (1.0f - amount) +
                 (after.empty() ? 0.0f : after[bin]) * amount;
  return frame;
}

void retimeMelInterval(const std::vector<std::vector<float>> &sourceMel,
                       int sourceStart, int sourceEnd, int destinationStart,
                       int destinationEnd, int rangeStart, int rangeEnd,
                       std::vector<std::vector<float>> &melRange) {
  const int sourceLength = sourceEnd - sourceStart;
  const int destinationLength = destinationEnd - destinationStart;
  if (sourceLength <= 0 || destinationLength <= 0)
    return;

  const int overlapStart = std::max(rangeStart, destinationStart);
  const int overlapEnd = std::min(rangeEnd, destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame) {
    const double normalized =
        (static_cast<double>(frame - destinationStart) + 0.5) /
        static_cast<double>(destinationLength);
    const double sourceFrame = static_cast<double>(sourceStart) +
                               normalized * sourceLength - 0.5;
    melRange[static_cast<size_t>(frame - rangeStart)] =
        interpolateMelFrame(sourceMel, sourceFrame);
  }
}

void moveMelInterval(const std::vector<std::vector<float>> &sourceMel,
                     const PreservedTimingSpan &span, int rangeStart,
                     int rangeEnd,
                     std::vector<std::vector<float>> &melRange) {
  const int overlapStart = std::max(rangeStart, span.destinationStart);
  const int overlapEnd = std::min(rangeEnd, span.destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame) {
    const int sourceFrame = span.sourceStart + frame - span.destinationStart;
    if (sourceFrame >= 0 && sourceFrame < static_cast<int>(sourceMel.size()))
      melRange[static_cast<size_t>(frame - rangeStart)] =
          sourceMel[static_cast<size_t>(sourceFrame)];
  }
}

void applyNoteTimingToMel(const Project &project, int rangeStart,
                          int rangeEnd,
                          std::vector<std::vector<float>> &melRange) {
  const auto &sourceMel = project.getAudioData().melSpectrogram;
  for (const auto &note : project.getNotes()) {
    if (note.isRest() || !hasTimingEdit(note))
      continue;

    for (const auto &span : getPreservedTimingSpans(project, note))
      moveMelInterval(sourceMel, span, rangeStart, rangeEnd, melRange);

    // Along the note's time map: sibilants keep their length, warp anchors
    // pin moments inside the note (an even stretch when it has neither).
    if (note.getSrcDurationFrames() <= 0 || note.getDurationFrames() <= 0)
      continue;
    const auto knots = NoteTimeMap::knots(note);
    const int overlapStart = std::max(rangeStart, note.getStartFrame());
    const int overlapEnd = std::min(rangeEnd, note.getEndFrame());
    for (int frame = overlapStart; frame < overlapEnd; ++frame)
      melRange[static_cast<size_t>(frame - rangeStart)] = interpolateMelFrame(
          sourceMel, NoteTimeMap::sourceFrameFor(knots, frame));
  }
}

void moveSourceFrameInterval(const PreservedTimingSpan &span, int rangeStart,
                             int rangeEnd,
                             std::vector<double> &sourceFrameMap) {
  const int overlapStart = std::max(rangeStart, span.destinationStart);
  const int overlapEnd = std::min(rangeEnd, span.destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame)
    sourceFrameMap[static_cast<size_t>(frame - rangeStart)] =
        static_cast<double>(span.sourceStart + frame - span.destinationStart);
}

void retimeSourceFrameInterval(int sourceStart, int sourceEnd,
                               int destinationStart, int destinationEnd,
                               int rangeStart, int rangeEnd,
                               std::vector<double> &sourceFrameMap) {
  const int sourceLength = sourceEnd - sourceStart;
  const int destinationLength = destinationEnd - destinationStart;
  if (sourceLength <= 0 || destinationLength <= 0)
    return;

  const int overlapStart = std::max(rangeStart, destinationStart);
  const int overlapEnd = std::min(rangeEnd, destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame) {
    const double normalized =
        (static_cast<double>(frame - destinationStart) + 0.5) /
        static_cast<double>(destinationLength);
    sourceFrameMap[static_cast<size_t>(frame - rangeStart)] =
        static_cast<double>(sourceStart) + normalized * sourceLength - 0.5;
  }
}

// The phase-vocoder counterpart of applyNoteTimingToMel(): the vocoder path
// retimes the mel it feeds the model, this path retimes where the analysis
// window reads from. Same spans, same order, so both engines place a
// retimed note identically.
void applyNoteTimingToSourceFrames(const Project &project, int rangeStart,
                                   int rangeEnd,
                                   std::vector<double> &sourceFrameMap) {
  for (const auto &note : project.getNotes()) {
    if (note.isRest() || !hasTimingEdit(note))
      continue;

    for (const auto &span : getPreservedTimingSpans(project, note))
      moveSourceFrameInterval(span, rangeStart, rangeEnd, sourceFrameMap);

    if (note.getSrcDurationFrames() <= 0 || note.getDurationFrames() <= 0)
      continue;
    const auto knots = NoteTimeMap::knots(note);
    const int overlapStart = std::max(rangeStart, note.getStartFrame());
    const int overlapEnd = std::min(rangeEnd, note.getEndFrame());
    for (int frame = overlapStart; frame < overlapEnd; ++frame)
      sourceFrameMap[static_cast<size_t>(frame - rangeStart)] =
          NoteTimeMap::sourceFrameFor(knots, frame);
  }
}

float interpolateF0(const std::vector<float> &f0, double frame) {
  if (f0.empty())
    return 0.0f;

  frame = std::clamp(frame, 0.0, static_cast<double>(f0.size() - 1));
  const int left = static_cast<int>(std::floor(frame));
  const int right = std::min(left + 1, static_cast<int>(f0.size()) - 1);
  const float leftValue = f0[static_cast<size_t>(left)];
  const float rightValue = f0[static_cast<size_t>(right)];

  // Never interpolate across an unvoiced gap: averaging a real pitch with a
  // zero would halve it and swing the ratio wildly for one frame.
  if (leftValue <= 0.0f)
    return rightValue;
  if (rightValue <= 0.0f)
    return leftValue;

  const float amount = static_cast<float>(frame - left);
  return leftValue * (1.0f - amount) + rightValue * amount;
}

// Legacy files can lack original dense pitch. Their cleaned curve still
// provides a stable baseline for subsequent edits, unlike the mutable f0.
// This fallback is for synthesis only, never for proving a frame neutral.
const std::vector<float> &synthesisSourceF0(const AudioData &audio) {
  if (!audio.denseF0.empty() && audio.denseF0.size() >= audio.f0.size())
    return audio.denseF0;
  if (!audio.cleanedF0.empty() && audio.cleanedF0.size() >= audio.f0.size())
    return audio.cleanedF0;
  return audio.f0;
}

void applyPreservedTimingToF0(const Project &project, int rangeStart,
                              int rangeEnd,
                              std::vector<float> &adjustedF0Range) {
  const auto &audioData = project.getAudioData();
  const auto &sourceF0 = synthesisSourceF0(audioData);
  if (sourceF0.empty() || adjustedF0Range.empty())
    return;

  for (const auto &note : project.getNotes()) {
    for (const auto &span : getPreservedTimingSpans(project, note)) {
      const int overlapStart = std::max(rangeStart, span.destinationStart);
      const int overlapEnd = std::min(rangeEnd, span.destinationEnd);
      for (int frame = overlapStart; frame < overlapEnd; ++frame) {
        const int sourceFrame =
            span.sourceStart + frame - span.destinationStart;
        if (sourceFrame >= 0 &&
            sourceFrame < static_cast<int>(sourceF0.size()))
          adjustedF0Range[static_cast<size_t>(frame - rangeStart)] =
              sourceF0[static_cast<size_t>(sourceFrame)];
      }
    }
  }
}

std::vector<CommitFrameRange>
collectCommitFrameRanges(const Project &project, bool hasDirtyNoteAnchors,
                         int f0DirtyStart, int f0DirtyEnd) {
  std::vector<CommitFrameRange> ranges;
  bool needsF0RangeCommit = !hasDirtyNoteAnchors;

  if (hasDirtyNoteAnchors) {
    for (const auto &note : project.getNotes()) {
      if (note.isRest() || !note.isDirty())
        continue;

      int start = note.getStartFrame();
      int end = note.getEndFrame();

      // Timing moves need their old and new output positions committed. A
      // previously rendered timing edit is not a pending move, so a later
      // pitch edit on that note keeps its waveform commit local.
      if (hasPendingTimingPositionChange(note)) {
        needsF0RangeCommit = true;
        start = std::min(
            {start, note.getSrcStartFrame(), note.getRenderedStartFrame()});
        end = std::max(
            {end, note.getSrcEndFrame(), note.getRenderedEndFrame()});
        for (const auto &span : getPreservedTimingSpans(project, note)) {
          start = std::min({start, span.sourceStart, span.destinationStart});
          end = std::max({end, span.sourceEnd, span.destinationEnd});
        }
      }

      if (end > start)
        ranges.push_back({start, end});
    }
  }

  // F0-only tools have no dirty-note anchor, so their edited curve range is
  // the commit range. Timing undo/reset also needs it to restore a vacated
  // destination. Ordinary pitch drags use this range only as render context;
  // committing it would replace neighboring notes' waveform.
  if (needsF0RangeCommit && f0DirtyStart >= 0 &&
      f0DirtyEnd > f0DirtyStart) {
    ranges.push_back({f0DirtyStart, f0DirtyEnd});
  }

  std::sort(ranges.begin(), ranges.end(),
            [](const CommitFrameRange &a, const CommitFrameRange &b) {
              return a.start < b.start;
            });

  std::vector<CommitFrameRange> merged;
  for (const auto &range : ranges) {
    if (merged.empty() || range.start > merged.back().end) {
      merged.push_back(range);
    } else {
      merged.back().end = std::max(merged.back().end, range.end);
    }
  }
  return merged;
}

int findBestSpliceCenter(const float *existing,
                         const std::vector<float> &rendered,
                         int nominalCenter, int searchRadius,
                         int analysisHalfSamples) {
  const int sampleCount = static_cast<int>(rendered.size());
  if (existing == nullptr || sampleCount <= 0)
    return std::clamp(nominalCenter, 0, std::max(0, sampleCount - 1));

  const int firstCenter =
      std::max({1, analysisHalfSamples, nominalCenter - searchRadius});
  const int lastCenter = std::min(
      sampleCount - analysisHalfSamples - 1, nominalCenter + searchRadius);
  if (firstCenter > lastCenter)
    return std::clamp(nominalCenter, 0, sampleCount - 1);

  double bestScore = std::numeric_limits<double>::infinity();
  int bestCenter = std::clamp(nominalCenter, firstCenter, lastCenter);
  const double distanceScale = 1.0 / std::max(1, searchRadius);

  for (int center = firstCenter; center <= lastCenter; ++center) {
    double squaredError = 0.0;
    double signalEnergy = 1.0e-12;
    for (int offset = -analysisHalfSamples;
         offset <= analysisHalfSamples; ++offset) {
      const int sample = center + offset;
      const double weight =
          1.0 - static_cast<double>(std::abs(offset)) /
                    static_cast<double>(analysisHalfSamples + 1);
      const double oldSample = existing[sample];
      const double newSample = rendered[static_cast<size_t>(sample)];
      const double difference = oldSample - newSample;
      squaredError += weight * difference * difference;
      signalEnergy +=
          weight * (oldSample * oldSample + newSample * newSample);
    }

    const double oldValue = existing[center];
    const double newValue = rendered[static_cast<size_t>(center)];
    const double valueDifference = oldValue - newValue;
    const double valueEnergy =
        oldValue * oldValue + newValue * newValue + signalEnergy * 1.0e-3;

    const double oldSlope = existing[center] - existing[center - 1];
    const double newSlope = rendered[static_cast<size_t>(center)] -
                            rendered[static_cast<size_t>(center - 1)];
    const double slopeDifference = oldSlope - newSlope;
    const double slopeEnergy =
        oldSlope * oldSlope + newSlope * newSlope + signalEnergy * 1.0e-4;

    // Waveform agreement dominates. Matching the exact value and first
    // derivative at the splice center further suppresses residual clicks.
    const double score =
        squaredError / signalEnergy +
        0.25 * valueDifference * valueDifference / valueEnergy +
        0.10 * slopeDifference * slopeDifference / slopeEnergy +
        1.0e-6 * std::abs(center - nominalCenter) * distanceScale;
    if (score < bestScore) {
      bestScore = score;
      bestCenter = center;
    }
  }

  return bestCenter;
}

// Commit fades use their entire overlap as the comparison window. Keep the
// nominal boundary unless the improvement is substantial; timing patches keep
// their existing search policy in findBestSpliceCenter().
int findBestCommitSpliceCenter(const float *existing,
                              const std::vector<float> &rendered,
                              int nominalCenter, int searchRadius,
                              int fadeHalf) {
  const int sampleCount = static_cast<int>(rendered.size());
  // A truncated nominal fade cannot be compared fairly with a full candidate.
  if (existing == nullptr || fadeHalf <= 0 || searchRadius <= 0 ||
      nominalCenter < fadeHalf || nominalCenter > sampleCount - fadeHalf)
    return nominalCenter;

  auto scoreAt = [&](int center) {
    double error = 0.0;
    double energy = 0.0;
    for (int offset = -fadeHalf; offset < fadeHalf; ++offset) {
      const double t = static_cast<double>(offset + fadeHalf) / (2 * fadeHalf);
      const double blend = t * t * (3.0 - 2.0 * t);
      // Emphasize where both signals contribute, for either fade direction.
      const double weight = 4.0 * blend * (1.0 - blend);
      const double oldValue = existing[center + offset];
      const double newValue = rendered[static_cast<size_t>(center + offset)];
      const double difference = oldValue - newValue;
      error += weight * difference * difference;
      energy += weight * (oldValue * oldValue + newValue * newValue);
    }
    // Stabilize near-silent windows instead of chasing tiny numerical changes.
    return error / (energy + 2 * fadeHalf * 1.0e-10);
  };

  const double nominalScore = scoreAt(nominalCenter);
  double bestScore = nominalScore;
  int bestCenter = nominalCenter;
  const int radius = std::min(searchRadius, fadeHalf);
  // Visit nearest candidates first so equal scores prefer less displacement.
  for (int distance = 1; distance <= radius; ++distance) {
    for (int direction : {-1, 1}) {
      const int center = nominalCenter + direction * distance;
      if (center < fadeHalf || center > sampleCount - fadeHalf)
        continue;
      const double score = scoreAt(center);
      if (score < bestScore) {
        bestScore = score;
        bestCenter = center;
      }
    }
  }
  // Require both a 10% relative and 0.01 absolute normalized improvement.
  return nominalScore - bestScore > std::max(0.01, nominalScore * 0.10)
             ? bestCenter
             : nominalCenter;
}

EditedClusterSelection
selectConnectedEditedNotes(const Project &project, bool hasDirtyNoteAnchors,
                           int f0DirtyStart, int f0DirtyEnd) {
  const auto &notes = project.getNotes();
  EditedClusterSelection selection;
  selection.members.assign(notes.size(), uint8_t{0});

  const bool hasF0DirtyRange = f0DirtyStart >= 0 && f0DirtyEnd >= 0;
  auto isF0Anchor = [&](const Note &note) {
    return !hasDirtyNoteAnchors && hasF0DirtyRange &&
           note.getStartFrame() < f0DirtyEnd &&
           note.getEndFrame() > f0DirtyStart;
  };
  auto isSeed = [&](const Note &note) {
    if (note.isRest())
      return false;
    if (isF0Anchor(note))
      return true;
    return note.isDirty() && (std::abs(project.getFormantShift()) > 0.001f ||
                              !note.isNeutralForOriginalWaveform());
  };
  auto isEditedClusterCandidate = [&](const Note &note) {
    if (note.isRest())
      return false;

    // A dirty neutral note is being reset. It must split the edited cluster
    // instead of pulling its neighbours into the new pass.
    if (std::abs(project.getFormantShift()) <= 0.001f &&
        note.isDirty() && note.isNeutralForOriginalWaveform() &&
        !isF0Anchor(note))
      return false;

    return std::abs(project.getFormantShift()) > 0.001f ||
           isF0Anchor(note) || note.hasRenderedEdit() ||
           !note.isNeutralForOriginalWaveform();
  };
  auto areAdjacent = [&](size_t leftIndex, size_t rightIndex) {
    const auto &left = notes[leftIndex];
    const auto &right = notes[rightIndex];
    return right.getStartFrame() - left.getEndFrame() <=
           kAdjacentFrameTolerance;
  };

  std::vector<size_t> sortedIndices;
  sortedIndices.reserve(notes.size());
  for (size_t i = 0; i < notes.size(); ++i)
    if (!notes[i].isRest())
      sortedIndices.push_back(i);
  std::sort(sortedIndices.begin(), sortedIndices.end(),
            [&](size_t a, size_t b) {
              return notes[a].getStartFrame() < notes[b].getStartFrame();
            });

  // Every dirty/F0-edited note seeds a component. Walk transitively through
  // adjacent edited notes so the vocoder receives one continuous phrase as
  // render context. A separate commit mask later limits waveform replacement
  // to the notes that were actually edited.
  for (size_t seedPosition = 0; seedPosition < sortedIndices.size();
       ++seedPosition) {
    const size_t seedIndex = sortedIndices[seedPosition];
    if (!isSeed(notes[seedIndex]))
      continue;

    selection.members[seedIndex] = 1;

    size_t leftPosition = seedPosition;
    while (leftPosition > 0) {
      const size_t candidateIndex = sortedIndices[leftPosition - 1];
      const size_t currentIndex = sortedIndices[leftPosition];
      if (!isEditedClusterCandidate(notes[candidateIndex]) ||
          !areAdjacent(candidateIndex, currentIndex))
        break;
      selection.members[candidateIndex] = 1;
      --leftPosition;
    }

    size_t rightPosition = seedPosition;
    while (rightPosition + 1 < sortedIndices.size()) {
      const size_t currentIndex = sortedIndices[rightPosition];
      const size_t candidateIndex = sortedIndices[rightPosition + 1];
      if (!isEditedClusterCandidate(notes[candidateIndex]) ||
          !areAdjacent(currentIndex, candidateIndex))
        break;
      selection.members[candidateIndex] = 1;
      ++rightPosition;
    }
  }

  for (size_t i = 0; i < notes.size(); ++i) {
    if (selection.members[i] == 0)
      continue;
    const auto &note = notes[i];
    if (selection.startFrame < 0 ||
        note.getStartFrame() < selection.startFrame)
      selection.startFrame = note.getStartFrame();
    if (selection.endFrame < 0 || note.getEndFrame() > selection.endFrame)
      selection.endFrame = note.getEndFrame();
  }

  return selection;
}
} // namespace

IncrementalSynthesizer::IncrementalSynthesizer() = default;

IncrementalSynthesizer::~IncrementalSynthesizer() {
  {
    const std::lock_guard<std::mutex> lock(lifetime->mutex);
    lifetime->alive = false;
  }
  waitForProjectRelease();
}

void IncrementalSynthesizer::waitForProjectRelease() {
  const std::lock_guard<std::mutex> lock(lifetime->mutex);
  cancel();
  ++jobId;
  if (applyThread.joinable())
    applyThread.join();
  isBusy = false;
}

void IncrementalSynthesizer::cancel() {
  const std::lock_guard<std::mutex> publication(lifetime->publicationGate);
  if (auto flag = std::atomic_load(&cancelFlag))
    flag->store(true);
}

// ---------------------------------------------------------------------------
// computeSynthesisRange: find voiced segments overlapping dirty range,
// expand to include complete segments + padding.
// ---------------------------------------------------------------------------
std::pair<int, int>
IncrementalSynthesizer::computeSynthesisRange(int dirtyStart, int dirtyEnd) {
  if (!project)
    return {dirtyStart, dirtyEnd};

  auto &voicedMask = project->getAudioData().voicedMask;
  const int totalFrames = static_cast<int>(voicedMask.size());
  if (totalFrames == 0)
    return {dirtyStart, dirtyEnd};

  dirtyStart = std::max(0, dirtyStart);
  dirtyEnd = std::min(totalFrames, dirtyEnd);

  // Give the vocoder enough temporal context to stabilize local phase when
  // doing chunked re-synthesis.
  constexpr int kPadFrames = 24;
  // Bridge short UV gaps so adjacent notes around consonants are synthesized
  // together; this avoids junction phase resets between neighboring notes.
  constexpr int kGapBridgeFrames = 16;

  auto isVoiced = [&](int idx) -> bool {
    return idx >= 0 && idx < totalFrames && static_cast<bool>(voicedMask[idx]);
  };

  // Expand backward to include neighboring voiced segments across short gaps.
  int start = dirtyStart;
  int backGap = 0;
  while (start > 0) {
    if (isVoiced(start - 1)) {
      --start;
      backGap = 0;
      continue;
    }
    if (backGap < kGapBridgeFrames) {
      --start;
      ++backGap;
      continue;
    }
    break;
  }
  start = std::max(0, start - kPadFrames);

  // Expand forward to include neighboring voiced segments across short gaps.
  int end = dirtyEnd;
  int fwdGap = 0;
  while (end < totalFrames) {
    if (isVoiced(end)) {
      ++end;
      fwdGap = 0;
      continue;
    }
    if (fwdGap < kGapBridgeFrames) {
      ++end;
      ++fwdGap;
      continue;
    }
    break;
  }
  end = std::min(totalFrames, end + kPadFrames);

  return {start, end};
}

// ---------------------------------------------------------------------------
// generateBlendMask: per-sample blend factor from voicedMask.
// 1.0 = synthesized, 0.0 = original, smooth ramps at transitions.
// ---------------------------------------------------------------------------
std::vector<float>
IncrementalSynthesizer::generateBlendMask(int startFrame, int endFrame,
                                          int hopSize) {
  auto &voicedMask = project->getAudioData().voicedMask;
  const int totalFrames = static_cast<int>(voicedMask.size());
  const int numFrames = endFrame - startFrame;
  const int numSamples = numFrames * hopSize;

  // Step 1: stability-first frame mask.
  // Default to synthesized audio in the whole region to avoid internal
  // orig/synth combing artifacts at note junctions.
  std::vector<float> frameMask(numFrames, 1.0f);

  // Keep original audio for unvoiced runs: sibilants, breaths, rasp and creak
  // the detector finds no pitch in. Synthesising them meant feeding the
  // vocoder an F0 interpolated across the gap, which turned rasp into a
  // steady buzz (a 23-frame creak just under the old 24-frame limit did).
  // Pitch editors likewise leave unpitched material untouched. Gaps of a few
  // frames between notes stay synthesised so junctions do not comb.
  constexpr int kKeepOriginalUnvoicedFrames = 4;
  if (numFrames > 0 && totalFrames > 0) {
    int i = 0;
    while (i < numFrames) {
      const int gf = startFrame + i;
      const bool voiced =
          gf >= 0 && gf < totalFrames && static_cast<bool>(voicedMask[gf]);
      if (voiced) {
        ++i;
        continue;
      }

      const int runStart = i;
      while (i < numFrames) {
        const int g = startFrame + i;
        const bool v =
            g >= 0 && g < totalFrames && static_cast<bool>(voicedMask[g]);
        if (v)
          break;
        ++i;
      }
      const int runEnd = i;
      const int runLen = runEnd - runStart;
      if (runLen >= kKeepOriginalUnvoicedFrames) {
        for (int k = runStart; k < runEnd; ++k)
          frameMask[k] = 0.0f;
      }
    }
  }

  // Sibilants: a note's detected sibilants keep their original
  // sound however short ("t", "k"), as long as the note sits where it was
  // sung. Sibilants removed by hand are pitch-shifted with the note.
  if (numFrames > 0) {
    auto setFrames = [&](int first, int last, float value) {
      for (int f = std::max(first, startFrame); f < std::min(last, endFrame); ++f)
        frameMask[static_cast<size_t>(f - startFrame)] = value;
    };
    const auto &allNotes = project->getNotes();
    // A note joined legato to the next (or previous) one: a short unvoiced
    // run at that junction stays synthesised, as it always has, so the
    // join does not comb. Only runs of the old minimum keep the original.
    auto joined = [&allNotes](const Note &note, bool before) {
      for (const auto &other : allNotes)
        if (&other != &note && !other.isRest() &&
            (before ? std::abs(other.getEndFrame() - note.getStartFrame()) <= 1
                    : std::abs(other.getStartFrame() - note.getEndFrame()) <= 1))
          return true;
      return false;
    };
    for (const auto &note : allNotes) {
      if (note.isRest() || !note.hasSibilantInfo() ||
          note.getEndFrame() <= startFrame || note.getStartFrame() >= endFrame)
        continue;
      int head = note.getSibilantHead();
      int tail = note.getSibilantTail();
      if (!note.isAllSibilant() && !note.getSibilantsSetByHand()) {
        if (head < kKeepOriginalUnvoicedFrames && joined(note, true))
          head = 0;
        if (tail < kKeepOriginalUnvoicedFrames && joined(note, false))
          tail = 0;
      }
      if (note.getSibilantsSetByHand() && note.getSibilantHead() == 0 &&
          note.getSibilantTail() == 0) {
        setFrames(note.getStartFrame(), note.getEndFrame(), 1.0f);
        continue;
      }
      if (hasTimingEdit(note))
        continue; // retimed: rendered along its time map instead
      setFrames(note.getStartFrame(), note.getStartFrame() + head, 0.0f);
      if (!note.isAllSibilant())
        setFrames(note.getEndFrame() - tail, note.getEndFrame(), 0.0f);
    }
  }

  // Step 2: expand to per-sample (sample-and-hold)
  std::vector<float> mask(numSamples, 0.0f);
  for (int i = 0; i < numFrames; ++i) {
    int ss = i * hopSize;
    int se = std::min(ss + hopSize, numSamples);
    for (int s = ss; s < se; ++s)
      mask[s] = frameMask[i];
  }

  // Step 3: smooth transitions with linear ramp at frame boundaries
  constexpr int kMinRampSamples = 512;
  const int kRampSamples = std::max(kMinRampSamples, hopSize * 2);
  for (int i = 0; i < numFrames - 1; ++i) {
    if (frameMask[i] == frameMask[i + 1])
      continue;
    // Transition at frame boundary
    int center = (i + 1) * hopSize;
    int rampStart = std::max(0, center - kRampSamples / 2);
    int rampEnd = std::min(numSamples, center + kRampSamples / 2);
    float fromVal = frameMask[i];
    float toVal = frameMask[i + 1];
    for (int s = rampStart; s < rampEnd; ++s) {
      float t = static_cast<float>(s - rampStart) /
                static_cast<float>(rampEnd - rampStart);
      mask[s] = fromVal + (toVal - fromVal) * t;
    }
  }

  return mask;
}

// ---------------------------------------------------------------------------
// synthesizeRegion: Voiced-Only Blend approach.
// ---------------------------------------------------------------------------
std::vector<double>
IncrementalSynthesizer::buildSourceFrameMap(int startFrame, int endFrame) const {
  std::vector<double> sourceFrameMap;
  if (!project || endFrame <= startFrame)
    return sourceFrameMap;

  sourceFrameMap.resize(static_cast<size_t>(endFrame - startFrame));
  for (int frame = startFrame; frame < endFrame; ++frame)
    sourceFrameMap[static_cast<size_t>(frame - startFrame)] =
        static_cast<double>(frame);

  applyNoteTimingToSourceFrames(*project, startFrame, endFrame, sourceFrameMap);
  return sourceFrameMap;
}

std::vector<float> IncrementalSynthesizer::buildPitchRatioCurve(
    int startFrame, int endFrame, const std::vector<double> &sourceFrameMap,
    const std::vector<float> &targetF0) const {
  std::vector<float> ratio;
  if (!project || endFrame <= startFrame)
    return ratio;

  const auto &audioData = project->getAudioData();
  const auto &sourceF0 = synthesisSourceF0(audioData);

  const int numFrames = endFrame - startFrame;
  ratio.assign(static_cast<size_t>(numFrames), 1.0f);
  if (sourceF0.empty())
    return ratio;

  for (int frame = 0; frame < numFrames; ++frame) {
    const size_t index = static_cast<size_t>(frame);
    if (index >= targetF0.size() || index >= sourceFrameMap.size())
      break;

    const float target = targetF0[index];
    const float source = interpolateF0(sourceF0, sourceFrameMap[index]);

    // An unvoiced frame has no meaningful pitch to move. Those frames come
    // from the original side of the blend anyway, so leaving the ratio at
    // unity keeps the transform out of their way.
    if (target > 0.0f && source > 0.0f)
      ratio[index] = target / source;
  }

  return ratio;
}

void IncrementalSynthesizer::synthesizeRegion(ProgressCallback onProgress,
                                              CompleteCallback onComplete,
                                              std::shared_ptr<PitchDrawSplices> splices) {
  // PSOLA transforms the original waveform, so it needs neither the model nor
  // a loaded one, and it does not want the mel.
  const bool usePsola = synthesisEngine == SynthesisEngineType::Psola;

  if (!project || (!usePsola && !vocoder)) {
    if (onComplete)
      onComplete(false);
    return;
  }

  auto &audioData = project->getAudioData();
  if (audioData.melSpectrogram.empty() || audioData.f0.empty()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (!usePsola && !vocoder->isLoaded()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (usePsola && audioData.originalWaveform.getNumSamples() == 0 &&
      audioData.waveform.getNumSamples() == 0) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (!project->hasDirtyNotes() && !project->hasF0DirtyRange()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  auto [dirtyStart, dirtyEnd] = project->getDirtyFrameRange();
  const int rawDirtyStart = dirtyStart;
  const int rawDirtyEnd = dirtyEnd;
  if (dirtyStart < 0 || dirtyEnd < 0) {
    if (onComplete)
      onComplete(false);
    return;
  }
  const bool hasDirtyNoteAnchors = project->hasDirtyNotes();
  const auto [f0DirtyStart, f0DirtyEnd] = project->getF0DirtyRange();
  auto commitFrameRanges = collectCommitFrameRanges(
      *project, hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd);
  if (commitFrameRanges.empty()) {
    if (onComplete)
      onComplete(false);
    return;
  }
  auto editedClusters = selectConnectedEditedNotes(
      *project, hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd);
  // Keep ownership and wet support separate. Returning a note to neutral owns
  // its old footprint (to erase it), but it must not introduce a wet splice at
  // the beginning/end of a neighbouring, still-tuned note. Two touching tuned
  // notes share one outer splice regardless of the order they were edited.
  auto wetCommitRanges = commitFrameRanges;
  const bool canonicalNoteSplices = !splices && hasDirtyNoteAnchors &&
      std::abs(project->getFormantShift()) <= 0.001f &&
      std::none_of(project->getNotes().begin(), project->getNotes().end(),
                   [](const Note& n) { return !n.isRest() && hasTimingEdit(n); });
  if (editedClusters.startFrame >= 0)
    dirtyStart = std::min(dirtyStart, editedClusters.startFrame);
  if (editedClusters.endFrame >= 0)
    dirtyEnd = std::max(dirtyEnd, editedClusters.endFrame);

  // Compute synthesis range after expanding to complete connected edited-note
  // clusters, then add voiced-segment context and padding.
  auto [startFrame, endFrame] = computeSynthesisRange(dirtyStart, dirtyEnd);
  startFrame = std::max(0, startFrame);
  endFrame =
      std::min(static_cast<int>(audioData.melSpectrogram.size()), endFrame);

  if (startFrame >= endFrame) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (canonicalNoteSplices) {
    // PSOLA integrates phase over a voiced run. Erasing an earlier edit can
    // therefore change a later, already-tuned note even across a dry gap.
    // Reuse the context we already render; publish only the edited islands,
    // not the bounding range or the intervening unedited notes.
    std::vector<RenderTransaction::Range> owned, wet;
    for (const auto& r : commitFrameRanges) owned.push_back({r.start,r.end});
    for (const auto& n : project->getNotes()) {
      if (n.isRest() || n.isNeutralForOriginalWaveform() ||
          n.getStartFrame() < startFrame || n.getEndFrame() > endFrame ||
          n.getStartFrame() >= n.getEndFrame()) continue;
      owned.push_back({n.getStartFrame(),n.getEndFrame()});
      wet.push_back(owned.back());
    }
    const auto length=static_cast<int>(audioData.melSpectrogram.size());
    commitFrameRanges.clear(); wetCommitRanges.clear();
    for (auto r : RenderTransaction::merge(std::move(owned),length)) commitFrameRanges.push_back({r.first,r.last});
    for (auto r : RenderTransaction::merge(std::move(wet),length)) wetCommitRanges.push_back({r.first,r.last});
  }

  // Generate blend mask before async call (voicedMask is stable here).
  // Both engines share the analysis frame grid; the phase vocoder just may
  // not have a model to ask for it.
  const int hopSize = (vocoder != nullptr && vocoder->isLoaded())
                          ? vocoder->getHopSize()
                          : HOP_SIZE;
  // Kept deliberately, not leftover debugging. Four lines and roughly 250
  // bytes per pass, against a log already dominated by model loading and
  // detection - cheap enough to leave on, and it turns "editing one note
  // rewrote the region" from a discussion into a question a user's debug log
  // answers directly. That is how the commit-range bug in 717ad6f was found.
  //
  // One line per synthesis pass. Two ranges matter and they are easy to
  // confuse: `commit` is what actually replaces waveform, `render` is only
  // the context handed to the engine and is expected to be far wider. If a
  // single note edit ever shows a commit spanning more than that note, the
  // discriminator is `noteAnchors` - `no` means the F0 branch of
  // collectCommitFrameRanges fired and committed the whole edited curve
  // range instead of one note.
  {
    const double framesToSeconds =
        static_cast<double>(hopSize) /
        static_cast<double>(std::max(1, audioData.sampleRate));

    int dirtyNoteCount = 0;
    for (const auto &note : project->getNotes())
      if (!note.isRest() && note.isDirty())
        ++dirtyNoteCount;

    juce::String commitText;
    int committedFrames = 0;
    for (const auto &range : commitFrameRanges) {
      commitText << "[" << range.start << "," << range.end << ") ";
      committedFrames += range.end - range.start;
    }
    if (commitText.isEmpty())
      commitText = "(none)";

    LOG(juce::String("synthesizeRegion: engine=") +
        (usePsola ? "PSOLA" : "Vocoder") +
        "  noteAnchors=" + (hasDirtyNoteAnchors ? "yes" : "NO") +
        "  dirtyNotes=" + juce::String(dirtyNoteCount) +
        "  f0Dirty=[" + juce::String(f0DirtyStart) + "," +
        juce::String(f0DirtyEnd) + ")");
    LOG(juce::String("  dirty=[") + juce::String(rawDirtyStart) + "," +
        juce::String(rawDirtyEnd) + ")  cluster=[" +
        juce::String(editedClusters.startFrame) + "," +
        juce::String(editedClusters.endFrame) + ")  render=[" +
        juce::String(startFrame) + "," + juce::String(endFrame) + ") " +
        juce::String(static_cast<double>(endFrame - startFrame) *
                         framesToSeconds,
                     2) + "s");
    LOG(juce::String("  commit=") + commitText + " " +
        juce::String(static_cast<double>(committedFrames) * framesToSeconds,
                     2) + "s");

#if PITCHNET_SYNTH_NOTE_DIAGNOSTICS
    // The exact inputs to collectCommitFrameRanges' branch, per dirty note.
    // pendingTiming=YES on an edit that moved nothing is the false positive
    // that promotes the commit from one note to the whole F0 dirty range.
    const auto &allNotes = project->getNotes();
    for (size_t i = 0; i < allNotes.size(); ++i) {
      const auto &note = allNotes[i];
      if (note.isRest() || !note.isDirty())
        continue;
      LOG(juce::String("  dirtyNote[") + juce::String(static_cast<int>(i)) +
          "] cur=[" + juce::String(note.getStartFrame()) + "," +
          juce::String(note.getEndFrame()) + ")  src=[" +
          juce::String(note.getSrcStartFrame()) + "," +
          juce::String(note.getSrcEndFrame()) + ")  rendered=[" +
          juce::String(note.getRenderedStartFrame()) + "," +
          juce::String(note.getRenderedEndFrame()) + ")" +
          "  hasRenderedEdit=" + (note.hasRenderedEdit() ? "yes" : "no") +
          "  pendingTiming=" +
          (hasPendingTimingPositionChange(note) ? "YES" : "no") +
          "  neutral=" +
          (note.isNeutralForOriginalWaveform() ? "yes" : "no"));
    }
#endif
  }

  std::vector<float> blendMask = generateBlendMask(startFrame, endFrame, hopSize);
  std::vector<bool> retimed(usePsola ? 0 : endFrame - startFrame, false);

  // Timing edits cannot be mixed with pristine samples at their destination
  // positions: even an originally unvoiced/consonant frame has moved. Keep
  // the entire retimed note on the synthesized side of the blend.
  for (const auto &note : project->getNotes()) {
    if (note.isRest() || !hasTimingEdit(note))
      continue;
    int timingStart = std::min(note.getSrcStartFrame(), note.getStartFrame());
    int timingEnd = std::max(note.getSrcEndFrame(), note.getEndFrame());
    for (const auto &span : getPreservedTimingSpans(*project, note)) {
      timingStart = std::min(
          {timingStart, span.sourceStart, span.destinationStart});
      timingEnd =
          std::max({timingEnd, span.sourceEnd, span.destinationEnd});
    }
    const int first = std::max(startFrame, timingStart);
    const int last = std::min(endFrame, timingEnd);
    if (!usePsola && first < last)
      std::fill(retimed.begin() + (first - startFrame),
                retimed.begin() + (last - startFrame), true);
    const int firstSample = (first - startFrame) * hopSize;
    const int lastSample = (last - startFrame) * hopSize;
    for (int sample = std::max(0, firstSample);
         sample < std::min(static_cast<int>(blendMask.size()), lastSample);
         ++sample)
      blendMask[static_cast<size_t>(sample)] = 1.0f;
  }

  // An all-dry mask skips synthesis, but still has to erase an earlier wet result.
  bool hasVoiced = std::any_of(blendMask.begin(), blendMask.end(),
                               [](float v) { return v > 0.0f; });
  // Copy original waveform segment for blending
  // Legacy/captured projects may not have made their pristine copy yet.
  // Freeze it once, not anew from the already processed output on each job.
  if (audioData.originalWaveform.getNumSamples() == 0)
    audioData.originalWaveform.makeCopyOf(audioData.waveform);
  const auto &origWaveform = audioData.originalWaveform;
  int startSample = startFrame * hopSize;
  int numSynthSamples = (endFrame - startFrame) * hopSize;
  const int totalOrigSamples = origWaveform.getNumSamples();
  if (origWaveform.getNumChannels() == 0) {
    if (onComplete)
      onComplete(false);
    return;
  }
  const int measuredStart = std::clamp(startSample, 0, totalOrigSamples);
  const int measuredLength = std::min(totalOrigSamples - measuredStart, numSynthSamples);
  int referenceChannel = selectAnalysisChannel(origWaveform, measuredStart, measuredLength);
  if (origWaveform.getNumChannels() > 1 &&
      (measuredLength == 0 || origWaveform.getMagnitude(referenceChannel, measuredStart,
                                                       measuredLength) == 0.0f))
    referenceChannel = selectAnalysisChannel(origWaveform);

  std::vector<float> originalSegment(numSynthSamples, 0.0f);
  {
    const float *origPtr = origWaveform.getReadPointer(referenceChannel);
    int copyLen = std::min(numSynthSamples,
                           std::max(0, totalOrigSamples - startSample));
    if (copyLen > 0 && startSample >= 0)
      std::copy(origPtr + startSample, origPtr + startSample + copyLen,
                originalSegment.begin());
  }

  // Preserve the audio attached outside a region's first/last pitched note as
  // immutable waveform patches. They are captured before the async render so
  // repeated edits and undo do not accumulate synthesis or splice artifacts.
  std::vector<AudioMovePatch> audioMovePatches;
  if (origWaveform.getNumChannels() > 0) {
    std::vector<CommitFrameRange> clearFrameRanges;
    auto addClearFrameRange = [&](int start, int end) {
      start = std::clamp(start, 0, audioData.getNumFrames());
      end = std::clamp(end, start, audioData.getNumFrames());
      if (end > start)
        clearFrameRanges.push_back({start, end});
    };
    auto addClearPatch = [&](int startSample, int endSample,
                             bool releaseBefore, bool attackAfter) {
      startSample = std::clamp(startSample, 0, totalOrigSamples);
      endSample = std::clamp(endSample, startSample, totalOrigSamples);
      if (endSample <= startSample)
        return;

      AudioMovePatch patch;
      patch.clearStartSample = startSample;
      patch.clearEndSample = endSample;
      patch.releaseBeforeClear = releaseBefore;
      patch.attackAfterClear = attackAfter;
      audioMovePatches.push_back(std::move(patch));
    };

    for (const auto &note : project->getNotes()) {
      if (note.isRest())
        continue;

      const auto region = timingRegions::getSourceRegion(*project, note);

      // A region edge moving inward from its last rendered position vacates
      // that part of the composite. Compare against the rendered edge rather
      // than only the immutable source edge so extend-then-shorten sequences
      // clear the previous extension as well.
      //
      // The rendered bounds only describe the composite once the note has
      // actually been rendered (see hasPendingTimingPositionChange). Before
      // that they are a stale snapshot from note creation, and the note's
      // audio still sits at its source position. Trusting the snapshot made a
      // pitch-only edit on a region's first note clear the audio in front of
      // the region (e.g. a breath) whenever the snapshot lagged the note.
      const bool rendered = note.hasRenderedEdit();
      const int occupiedStart =
          rendered ? note.getRenderedStartFrame() : note.getSrcStartFrame();
      const int occupiedEnd =
          rendered ? note.getRenderedEndFrame() : note.getSrcEndFrame();
      if (note.isDirty() && timingRegions::isFirstNote(*project, note) &&
          note.getStartFrame() > occupiedStart) {
        const int renderedOffset = occupiedStart - note.getSrcStartFrame();
        const int destinationOffset =
            note.getStartFrame() - note.getSrcStartFrame();
        addClearFrameRange(region.start + renderedOffset,
                           region.start + destinationOffset);
      }
      if (note.isDirty() && timingRegions::isLastNote(*project, note) &&
          note.getEndFrame() < occupiedEnd) {
        const int destinationOffset =
            note.getEndFrame() - note.getSrcEndFrame();
        const int renderedOffset = occupiedEnd - note.getSrcEndFrame();
        addClearFrameRange(region.end + destinationOffset,
                           region.end + renderedOffset);
      }

      // Keep every currently vacated source interval clear. A later edit to an
      // adjacent region can otherwise blend immutable waveform samples back
      // into a gap created by an earlier timing edit.
      if (timingRegions::isFirstNote(*project, note) &&
          note.getStartFrame() > note.getSrcStartFrame()) {
        const int offset = note.getStartFrame() - note.getSrcStartFrame();
        addClearFrameRange(region.start, region.start + offset);
      }
      if (timingRegions::isLastNote(*project, note) &&
          note.getEndFrame() < note.getSrcEndFrame()) {
        const int offset = note.getEndFrame() - note.getSrcEndFrame();
        addClearFrameRange(region.end + offset, region.end);
      }

      if (!note.isDirty() || !hasTimingEdit(note))
        continue;

      for (const auto &span : getPreservedTimingSpans(*project, note)) {
        const int sourceStartSample = span.sourceStart * hopSize;
        const int sourceEndSample = span.sourceEnd * hopSize;
        const int destinationStartSample = span.destinationStart * hopSize;
        const int sampleCount = sourceEndSample - sourceStartSample;
        if (sampleCount <= 0 || sourceStartSample < 0 ||
            sourceEndSample > totalOrigSamples || destinationStartSample < 0 ||
            destinationStartSample + sampleCount > totalOrigSamples)
          continue;

        AudioMovePatch patch;
        patch.destinationStartSample = destinationStartSample;
        patch.samples.setSize(origWaveform.getNumChannels(), sampleCount);
        for (int channel = 0; channel < patch.samples.getNumChannels(); ++channel)
          patch.samples.copyFrom(channel, 0, origWaveform, channel, sourceStartSample, sampleCount);
        audioMovePatches.push_back(std::move(patch));
      }
    }

    // Merge overlapping clear requests, then remove any interval occupied by
    // the current region layout. This lets an adjacent region extend into a
    // previously vacated area while the remainder of the gap stays silent.
    std::sort(clearFrameRanges.begin(), clearFrameRanges.end(),
              [](const CommitFrameRange &a, const CommitFrameRange &b) {
                return a.start < b.start ||
                       (a.start == b.start && a.end < b.end);
              });
    std::vector<CommitFrameRange> mergedClearRanges;
    for (const auto &range : clearFrameRanges) {
      if (mergedClearRanges.empty() ||
          range.start > mergedClearRanges.back().end) {
        mergedClearRanges.push_back(range);
      } else {
        mergedClearRanges.back().end =
            std::max(mergedClearRanges.back().end, range.end);
      }
    }

    std::vector<CommitFrameRange> occupiedRegionRanges;
    for (int index = 0; index < timingRegions::regionCount(*project); ++index) {
      const auto region = timingRegions::regionAt(*project, index);
      const int currentStart =
          static_cast<int>(std::lround(timingRegions::visualStart(*project,
                                                                  region)));
      const int currentEnd =
          static_cast<int>(std::lround(timingRegions::visualEnd(*project,
                                                                region)));
      if (currentEnd > currentStart)
        occupiedRegionRanges.push_back({currentStart, currentEnd});
    }
    std::sort(occupiedRegionRanges.begin(), occupiedRegionRanges.end(),
              [](const CommitFrameRange &a, const CommitFrameRange &b) {
                return a.start < b.start;
              });

    std::vector<CommitFrameRange> unoccupiedClearRanges;
    for (const auto &clearRange : mergedClearRanges) {
      int cursor = clearRange.start;
      for (const auto &occupied : occupiedRegionRanges) {
        if (occupied.end <= cursor)
          continue;
        if (occupied.start >= clearRange.end)
          break;
        if (occupied.start > cursor)
          unoccupiedClearRanges.push_back(
              {cursor, std::min(occupied.start, clearRange.end)});
        cursor = std::max(cursor, occupied.end);
        if (cursor >= clearRange.end)
          break;
      }
      if (cursor < clearRange.end)
        unoccupiedClearRanges.push_back({cursor, clearRange.end});
    }

    // If a vacated interval lies between two current regions, clear the whole
    // current gap. The release and attack are then placed inside the adjacent
    // regions instead of leaving fade remnants in the gap itself.
    std::vector<CommitFrameRange> currentGapRanges;
    for (const auto &range : unoccupiedClearRanges) {
      CommitFrameRange gap = range;
      bool hasLeftRegion = false;
      bool hasRightRegion = false;
      for (const auto &occupied : occupiedRegionRanges) {
        if (occupied.end <= range.start) {
          gap.start = occupied.end;
          hasLeftRegion = true;
          continue;
        }
        if (occupied.start >= range.end) {
          gap.end = occupied.start;
          hasRightRegion = true;
          break;
        }
      }
      if (!hasLeftRegion)
        gap.start = range.start;
      if (!hasRightRegion)
        gap.end = range.end;
      if (gap.end > gap.start)
        currentGapRanges.push_back(gap);
    }
    std::sort(currentGapRanges.begin(), currentGapRanges.end(),
              [](const CommitFrameRange &a, const CommitFrameRange &b) {
                return a.start < b.start ||
                       (a.start == b.start && a.end < b.end);
              });
    std::vector<CommitFrameRange> mergedGapRanges;
    for (const auto &range : currentGapRanges) {
      if (mergedGapRanges.empty() || range.start > mergedGapRanges.back().end)
        mergedGapRanges.push_back(range);
      else
        mergedGapRanges.back().end =
            std::max(mergedGapRanges.back().end, range.end);
    }

    for (const auto &gap : mergedGapRanges) {
      const bool releaseBefore = std::any_of(
          occupiedRegionRanges.begin(), occupiedRegionRanges.end(),
          [&](const CommitFrameRange &occupied) {
            return occupied.end == gap.start;
          });
      const bool attackAfter = std::any_of(
          occupiedRegionRanges.begin(), occupiedRegionRanges.end(),
          [&](const CommitFrameRange &occupied) {
            return occupied.start == gap.end;
          });
      addClearPatch(gap.start * hopSize, gap.end * hopSize, releaseBefore,
                    attackAfter);
    }
  }

  std::vector<float> adjustedF0Range =
      project->getAdjustedF0ForRange(startFrame, endFrame);
  applyPreservedTimingToF0(*project, startFrame, endFrame, adjustedF0Range);

  if (adjustedF0Range.empty()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  // Snapshot controls before dispatch: workers must not read live note edits.
  std::vector<float> formantShifts(endFrame - startFrame, project->getFormantShift());
  for (const auto& note : project->getNotes()) {
    if (note.isRest()) continue;
    for (int frame = std::max(startFrame, note.getStartFrame());
         frame < std::min(endFrame, note.getEndFrame()); ++frame)
      formantShifts[frame - startFrame] += note.getFormantShift();
  }
  auto formantF0 = adjustedF0Range;
  const int formantSampleRate = audioData.sampleRate;
  const bool hasGlobalFormant = std::abs(project->getFormantShift()) > 0.001f;
  std::vector<bool> neutralFrames;
  if (!usePsola && audioData.originalWaveform.getNumSamples() > 0)
    neutralFrames = localPitchMask::neutralFrames(
        audioData.denseF0, startFrame, adjustedF0Range, formantShifts, retimed);

  // Mel is the neural vocoder's input and is not cheap to copy, so the PSOLA
  // path skips building it entirely.
  std::vector<std::vector<float>> melRange;
  std::vector<juce::Range<int>> vocoderFrameRanges;
  const bool restoreOriginal = !hasVoiced || (canonicalNoteSplices && wetCommitRanges.empty())
      || (!neutralFrames.empty() && audioMovePatches.empty() &&
          std::all_of(neutralFrames.begin(),neutralFrames.end(),[](bool n){return n;}));
  if (!usePsola && !restoreOriginal) {
    melRange.assign(audioData.melSpectrogram.begin() + startFrame,
                    audioData.melSpectrogram.begin() + endFrame);
    applyNoteTimingToMel(*project, startFrame, endFrame, melRange);
    for (auto &frame : melRange)
      if (frame.empty())
        frame.resize(NUM_MELS, 0.0f);

    if (melRange.empty()) {
      if (onComplete)
        onComplete(false);
      return;
    }

    // Pitch-only edits commit separate spans. Keep the same voiced context
    // around each commit and skip only long gaps between those padded spans.
    if (hasDirtyNoteAnchors && commitFrameRanges.size() > 1 &&
        audioMovePatches.empty() &&
        std::none_of(formantShifts.begin(), formantShifts.end(),
                     [](float shift) { return std::abs(shift) > 0.001f; }) &&
        std::none_of(project->getNotes().begin(), project->getNotes().end(),
                     [](const Note &note) {
                       return !note.isRest() && hasTimingEdit(note);
                     })) {
      constexpr int minSkippedGapFrames = 48;
      for (const auto &commit : commitFrameRanges) {
        const auto [contextStart, contextEnd] =
            computeSynthesisRange(commit.start, commit.end);
        const auto first = std::max(startFrame, contextStart) - startFrame;
        const auto last = std::min(endFrame, contextEnd) - startFrame;
        if (last <= first)
          continue;
        if (!vocoderFrameRanges.empty() &&
            first - vocoderFrameRanges.back().getEnd() <= minSkippedGapFrames) {
          auto &previous = vocoderFrameRanges.back();
          previous = previous.withEnd(std::max(previous.getEnd(), last));
        } else {
          vocoderFrameRanges.emplace_back(first, last);
        }
      }
      if (vocoderFrameRanges.size() < 2)
        vocoderFrameRanges.clear();
    }
  }

  // PSOLA's two input curves: where each output frame reads from in the
  // original audio, and how far its pitch has to move once it gets there.
  // Built here on the message thread while the project is stable.
  DspSynthesisRequest dspRequest;
  if (usePsola && !restoreOriginal) {
    const auto sourceFrameMap = buildSourceFrameMap(startFrame, endFrame);
    auto pitchRatio =
        buildPitchRatioCurve(startFrame, endFrame, sourceFrameMap, adjustedF0Range);

    if (sourceFrameMap.empty() || pitchRatio.empty()) {
      if (onComplete)
        onComplete(false);
      return;
    }

    // Copy only the span the curves actually reach, plus a window of context
    // on each side, rather than the whole track on every keystroke.
    double minSourceFrame = sourceFrameMap.front();
    double maxSourceFrame = sourceFrameMap.front();
    for (double frame : sourceFrameMap) {
      minSourceFrame = std::min(minSourceFrame, frame);
      maxSourceFrame = std::max(maxSourceFrame, frame);
    }

    // Enough margin for the widest grain PSOLA can ask for at the lowest
    // pitch it will track, plus room for the mark search either side.
    const int context = 4096;
    const int totalSourceSamples = origWaveform.getNumSamples();
    const int sourceStart = std::clamp(
        static_cast<int>(std::floor(minSourceFrame)) * hopSize - context, 0,
        std::max(0, totalSourceSamples));
    const int sourceEnd = std::clamp(
        (static_cast<int>(std::ceil(maxSourceFrame)) + 1) * hopSize + context, 0,
        totalSourceSamples);

    if (sourceEnd <= sourceStart || origWaveform.getNumChannels() <= 0) {
      if (onComplete)
        onComplete(false);
      return;
    }

    const float *sourcePtr = origWaveform.getReadPointer(referenceChannel);
    dspRequest.source.assign(sourcePtr + sourceStart, sourcePtr + sourceEnd);
    dspRequest.sourceStartSample = sourceStart;
    dspRequest.sourceFrame = sourceFrameMap;
    dspRequest.pitchRatio = std::move(pitchRatio);
    dspRequest.hopSize = hopSize;
    dspRequest.numOutputFrames = endFrame - startFrame;
    dspRequest.sampleRate = audioData.sampleRate;

    // PSOLA places one grain per pitch period, so it needs the original pitch
    // itself rather than only the ratio, and the voiced mask to know where a
    // period is meaningful at all. Absolute frame indexing, so a retimed note
    // reading outside the range still resolves.
    dspRequest.sourceF0 = synthesisSourceF0(audioData);
    if (!audioData.voicedMask.empty()) {
      dspRequest.sourceVoiced.assign(audioData.voicedMask.begin(), audioData.voicedMask.end());
    } else if (!audioData.rawF0.empty()) {
      // denseF0 and the composed f0 may bridge a breath. Only the raw
      // detector observations retain voicing when the explicit mask is absent.
      dspRequest.sourceVoiced.reserve(audioData.rawF0.size());
      for (const float hz : audioData.rawF0)
        dspRequest.sourceVoiced.push_back(std::isfinite(hz) && hz > 0.0f ? 1 : 0);
    }
  }

  if (onProgress)
    onProgress(TR("progress.synthesizing"));

  // Cancel previous job
  cancel();
  auto capturedCancelFlag = std::make_shared<std::atomic<bool>>(false);
  std::atomic_store(&cancelFlag, capturedCancelFlag);
  uint64_t currentJobId = ++jobId;
  isBusy = true;

  int capturedStartFrame = startFrame;
  int capturedEndFrame = endFrame;
  const auto notesSnapshot = std::make_shared<const std::vector<Note>>(project->getNotes());
  const int outLength = audioData.waveform.getNumSamples();
  const int outChannels = audioData.waveform.getNumChannels();
  if (outChannels == 0 || startSample >= outLength) {
    isBusy = false;
    if (onComplete) onComplete(false);
    return;
  }
  std::vector<RenderTransaction::Range> windows{
      {startSample, startSample + numSynthSamples}};
  for (const auto& p : audioMovePatches) {
    if (p.clearEndSample > p.clearStartSample && p.clearStartSample >= 0)
      windows.push_back({p.clearStartSample - kTimingClearFadeSamples,
                         p.clearEndSample + kTimingClearFadeSamples});
    if (p.samples.getNumSamples() > 0)
      windows.push_back({p.destinationStartSample,
                         p.destinationStartSample + p.samples.getNumSamples()});
  }
  auto stage = std::make_shared<RenderTransaction::Stage>(
      std::move(windows), outLength, outChannels, [&](int ch, int a, int b, float* dest) {
        b = std::min(b, totalOrigSamples);
        if (a < b) std::copy_n(origWaveform.getReadPointer(
            std::min(ch, origWaveform.getNumChannels()-1), a), b-a, dest);
      });
  // Without shared note splices the fade around the edited note would run over
  // the pristine recording. A neighbour that already sounds edited must keep
  // its current sound there, so remember it before leaving this thread.
  std::vector<std::vector<float>> current;
  std::vector<RenderTransaction::Range> keepCurrent;
  if (!canonicalNoteSplices && !splices) {
    if (hasGlobalFormant) {
      keepCurrent.push_back({0, numSynthSamples});
    } else {
      for (const auto &n : *notesSnapshot)
        if (!n.isRest() && !n.isSynthDirty() && !n.isDirty() && n.hasRenderedEdit() &&
            n.getStartFrame() < endFrame && n.getEndFrame() > startFrame)
          keepCurrent.push_back({(n.getStartFrame() - startFrame) * hopSize,
                                 (n.getEndFrame() - startFrame) * hopSize});
    }
    keepCurrent = RenderTransaction::merge(std::move(keepCurrent), numSynthSamples);
    if (!keepCurrent.empty()) {
      const int available = std::max(0, std::min(numSynthSamples, outLength - startSample));
      for (int ch = 0; ch < outChannels; ++ch) {
        const float *live = audioData.waveform.getReadPointer(ch, startSample);
        current.emplace_back(live, live + available);
        current.back().resize(static_cast<size_t>(numSynthSamples), 0.0f);
      }
    }
  }
  auto capturedProject = project;


  // Everything past the render is engine-agnostic: both paths hand back the
  // same span of samples and share this callback verbatim.
  auto finishOnMessageThread =
      [this, life = lifetime, currentJobId, capturedProject, capturedCancelFlag,
       onComplete](bool success, std::function<bool()> publish = {}) {
        juce::MessageManager::callAsync(
            [this, life, currentJobId, capturedProject, capturedCancelFlag,
             onComplete, success, publish = std::move(publish)]() mutable {
              {
                const std::lock_guard<std::mutex> lock(life->mutex);
                if (!life->alive || currentJobId != jobId.load())
                  return;
                // cancel() and publication have one linearization point. Workers
                // never hold this gate, including while shutdown joins them.
                const std::lock_guard<std::mutex> publication(life->publicationGate);
                success = success && !capturedCancelFlag->load();
                if (success && publish) success = publish();
                if (success)
                  capturedProject->clearAllDirty();
                isBusy = false;
              }
              if (onComplete)
                onComplete(success);
            });
      };
  if (splices && (splices->owner != project || !hasVoiced || !audioMovePatches.empty()))
    splices.reset();
  if (splices) {
    constexpr int reach = 512+128;
    for (const auto& r : commitFrameRanges) {
      splices->remember(audioData.waveform,r.start*hopSize,reach);
      splices->remember(audioData.waveform,r.end*hopSize,reach);
    }
    for (const auto& note : *notesSnapshot) if (note.isDirty() && !note.isRest()) {
      splices->remember(audioData.waveform,note.getStartFrame()*hopSize,reach);
      splices->remember(audioData.waveform,note.getEndFrame()*hopSize,reach);
    }
    // New previews may add edges while this worker is finishing. Keep its view immutable.
    splices = std::make_shared<PitchDrawSplices>(*splices);
  }
  auto onRendered =
      [this, life = lifetime, capturedCancelFlag, capturedProject, capturedStartFrame,
       capturedEndFrame, hopSize, currentJobId,
       formantShifts = std::move(formantShifts),
       formantF0 = std::move(formantF0), formantSampleRate,
       hasGlobalFormant, finishOnMessageThread, referenceChannel, splices,
       hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd,
       notesSnapshot, stage, checkpoint=lifetime->beforePublish, totalOrigSamples, commitFrameRanges = std::move(commitFrameRanges),
       canonicalNoteSplices, wetCommitRanges=std::move(wetCommitRanges), neutralFrames = std::move(neutralFrames),
       blendMask = std::move(blendMask),
       originalSegment = std::move(originalSegment),
       current = std::move(current), keepCurrent = std::move(keepCurrent),
       audioMovePatches = std::move(audioMovePatches)](
          std::vector<float> synthesizedAudio) mutable {
        const std::lock_guard<std::mutex> lock(life->mutex);
        if (!life->alive || currentJobId != jobId.load())
          return;
        if (capturedCancelFlag->load() || synthesizedAudio.empty()) {
          finishOnMessageThread(false);
          return;
        }

        if (applyThread.joinable())
          applyThread.join();
        applyThread = std::thread([this, capturedCancelFlag, capturedProject,
                     capturedStartFrame, capturedEndFrame, hopSize,
                     currentJobId, finishOnMessageThread, referenceChannel, splices, hasDirtyNoteAnchors,
                     f0DirtyStart, f0DirtyEnd, notesSnapshot, stage, checkpoint=std::move(checkpoint), totalOrigSamples,
                     commitFrameRanges = std::move(commitFrameRanges),
                     canonicalNoteSplices, wetCommitRanges=std::move(wetCommitRanges), neutralFrames = std::move(neutralFrames),
                     blendMask = std::move(blendMask),
                     originalSegment = std::move(originalSegment),
                     current = std::move(current), keepCurrent = std::move(keepCurrent),
                     audioMovePatches = std::move(audioMovePatches),
                     formantShifts = std::move(formantShifts),
                     formantF0 = std::move(formantF0),
                     formantSampleRate, hasGlobalFormant,
                     synthesizedAudio = std::move(synthesizedAudio)]() mutable {
          if (currentJobId != jobId.load())
            return;
          if (capturedCancelFlag->load()) {
            finishOnMessageThread(false);
            return;
          }

          try {
          const int totalSamples = stage->numSamples();
          int startSample = capturedStartFrame * hopSize;
          int expectedSamples =
              (capturedEndFrame - capturedStartFrame) * hopSize;

          if (expectedSamples <= 0) {
            finishOnMessageThread(false);
            return;
          }

          // Back a short render with the original, never with silence.
          //
          // A render that returns fewer samples than the frame count asks for
          // used to be zero-filled to length. Those samples land where the
          // blend mask reads 1.0 - fully synthesized - so the hole is
          // committed with no fade on either side and reads as a dropout.
          // Continuing with the original samples degrades to leaving that
          // stretch unedited, which is what the blend already does for every
          // unvoiced frame. The short fade keeps the handover from being a
          // step in its own right.
          //
          // Whether this ever fires is unknown, hence the log line: if the
          // model is truncating, that is worth finding out from a user's
          // debug log rather than by inference.
          {
            const size_t target = static_cast<size_t>(expectedSamples);
            const size_t rendered = std::min(synthesizedAudio.size(), target);
            if (rendered < target) {
              LOG("IncrementalSynthesizer: short render, " +
                  juce::String(static_cast<int>(rendered)) + " of " +
                  juce::String(expectedSamples) +
                  " samples; padding from original");
            }
            synthesizedAudio.resize(target, 0.0f);
            for (size_t i = rendered; i < target; ++i)
              synthesizedAudio[i] =
                  i < originalSegment.size() ? originalSegment[i] : 0.0f;

            const size_t fade = std::min<size_t>(128, rendered);
            if (rendered < target && fade > 0) {
              for (size_t i = rendered - fade; i < rendered; ++i) {
                if (i >= originalSegment.size())
                  break;
                const float t = static_cast<float>(i - (rendered - fade)) /
                                static_cast<float>(fade);
                synthesizedAudio[i] +=
                    t * (originalSegment[i] - synthesizedAudio[i]);
              }
            }
          }

          if (!formant::process(synthesizedAudio, formantShifts, formantF0,
                                hopSize, formantSampleRate, capturedCancelFlag.get())) {
            finishOnMessageThread(false);
            return;
          }

          int samplesToWrite =
              std::min(expectedSamples, totalSamples - startSample);
          if (samplesToWrite <= 0) {
            finishOnMessageThread(false);
            return;
          }

          // Use the rendered waveform to place each transition. Even an
          // entirely dry edit must still replace a previous correction.
          localPitchMask::apply(blendMask, neutralFrames, hopSize,
              [&](int center, int radius, int half) {
                return findBestCommitSpliceCenter(originalSegment.data(),
                    synthesizedAudio, center, radius, half);
              });

          // Build blended target from model/original.
          std::vector<float> targetSegment(samplesToWrite, 0.0f);
          for (int i = 0; i < samplesToWrite; ++i) {
            const float b =
                (i < static_cast<int>(blendMask.size())) ? blendMask[i] : 0.0f;
            const float synth = synthesizedAudio[static_cast<size_t>(i)];
            const float orig = originalSegment[static_cast<size_t>(i)];
            targetSegment[static_cast<size_t>(i)] =
                b * synth + (1.0f - b) * orig;
          }

          // Use the same gain envelope as direct amplitude edits.
          std::vector<NoteGainCurve::Region> gainRegions;
          for (const auto& note : *notesSnapshot)
            if (!note.isRest())
              gainRegions.push_back({note.getStartFrame() * hopSize,
                                     note.getEndFrame() * hopSize, note.getVolumeDb()});
          const auto sampleGain = NoteGainCurve::build(
              gainRegions, startSample, samplesToWrite,
              totalSamples, hopSize);

          for (int i = 0; i < samplesToWrite; ++i) {
            targetSegment[static_cast<size_t>(i)] *=
                sampleGain[static_cast<size_t>(i)];
          }

          // Sibilant Balance: below zero the note's sibilants
          // get quieter, above zero its pitched part does.
          for (const auto &note : *notesSnapshot) {
            if (note.isRest() || std::abs(note.getSibilantBalance()) < 0.0005f)
              continue;
            const auto bounds = NoteTimeMap::sibilantBounds(note);
            const int first = std::max(0, note.getStartFrame() * hopSize - startSample);
            const int last = std::min(samplesToWrite, note.getEndFrame() * hopSize - startSample);
            for (int i = first; i < last; ++i)
              targetSegment[static_cast<size_t>(i)] *= NoteTimeMap::balanceGain(
                  note, bounds, static_cast<double>(i + startSample), hopSize);
          }

          // A neutral dirty note is an explicit reset: its body must be the
          // pristine source, not a vocoder round-trip at neutral pitch.
          //
          // Consecutive neutral notes form one contiguous reset span. Fading
          // at every internal note boundary crossfaded the synthesized pass
          // against the original, and those two match in energy but not in
          // phase, so the blend cancels instead of smoothing - no fade length
          // avoids that. Inside a span there is nothing to smooth between,
          // since both sides are the same source audio, so the span is copied
          // wholesale. Only its outer edges, where it meets genuinely edited
          // audio, need a transition, and those are placed where the two
          // signals agree best rather than on the note boundary.
          constexpr int kResetFadeHalfSamples = 256;
          constexpr int kResetSpliceSearchRadiusSamples = 128;

          struct ResetSpan {
            int startSample;
            int endSample;
          };
          std::vector<ResetSpan> resetSpans;
          if (!hasGlobalFormant && !canonicalNoteSplices) {
            // Notes are not guaranteed to be in frame order, so collect and
            // sort before looking for contiguity.
            std::vector<std::pair<int, int>> neutralFrameRanges;
            for (const auto &note : *notesSnapshot) {
              if (note.isRest() || !note.isDirty() ||
                  !note.isNeutralForOriginalWaveform())
                continue;
              neutralFrameRanges.emplace_back(note.getStartFrame(),
                                              note.getEndFrame());
            }
            std::sort(neutralFrameRanges.begin(), neutralFrameRanges.end());

            int spanStartFrame = -1;
            int spanEndFrame = -1;
            auto flushSpan = [&]() {
              if (spanStartFrame < 0)
                return;
              const int first =
                  std::max(0, (spanStartFrame - capturedStartFrame) * hopSize);
              const int last =
                  std::min(samplesToWrite,
                           (spanEndFrame - capturedStartFrame) * hopSize);
              if (last > first)
                resetSpans.push_back({first, last});
              spanStartFrame = -1;
              spanEndFrame = -1;
            };
            for (const auto &range : neutralFrameRanges) {
              // Only exactly contiguous notes join a span. Any gap - a rest,
              // or an edited note between two neutral ones - ends it, so the
              // restore is never silently widened past what it covered before.
              if (spanStartFrame >= 0 && range.first == spanEndFrame) {
                spanEndFrame = std::max(spanEndFrame, range.second);
              } else {
                flushSpan();
                spanStartFrame = range.first;
                spanEndFrame = range.second;
              }
            }
            flushSpan();
          }

          auto resetSmoothstep = [](float t) {
            t = std::clamp(t, 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
          };

          for (size_t spanIndex = 0; spanIndex < resetSpans.size();
               ++spanIndex) {
            const auto &span = resetSpans[spanIndex];
            const int bodySamples = span.endSample - span.startSample;
            if (bodySamples <= 0)
              continue;

            const int fadeHalf =
                std::min(kResetFadeHalfSamples, std::max(1, bodySamples / 4));
            const int searchRadius =
                std::min(kResetSpliceSearchRadiusSamples,
                         std::max(0, bodySamples / 2 - fadeHalf));
            const bool fadeLeft = span.startSample > 0;
            const bool fadeRight = span.endSample < samplesToWrite;

            const int leftCenter =
                fadeLeft ? findBestCommitSpliceCenter(
                               originalSegment.data(), targetSegment,
                               span.startSample, searchRadius, fadeHalf)
                         : span.startSample;
            const int rightCenter =
                fadeRight ? findBestCommitSpliceCenter(
                                originalSegment.data(), targetSegment,
                                span.endSample, searchRadius, fadeHalf)
                          : span.endSample;

            // A fade needs room outside the span, so keep it from reaching
            // into a neighbouring span and blending the same samples twice.
            const int previousEnd =
                spanIndex > 0 ? resetSpans[spanIndex - 1].endSample : 0;
            const int nextStart = spanIndex + 1 < resetSpans.size()
                                      ? resetSpans[spanIndex + 1].startSample
                                      : samplesToWrite;
            const int firstSample = std::max(
                {0, previousEnd,
                 fadeLeft ? leftCenter - fadeHalf : span.startSample});
            const int lastSample = std::min(
                {samplesToWrite, nextStart,
                 fadeRight ? rightCenter + fadeHalf : span.endSample});

            for (int sample = firstSample; sample < lastSample; ++sample) {
              float leftBlend = 1.0f;
              if (fadeLeft && sample < leftCenter + fadeHalf)
                leftBlend = resetSmoothstep(
                    static_cast<float>(sample - (leftCenter - fadeHalf)) /
                    static_cast<float>(2 * fadeHalf));

              float rightBlend = 1.0f;
              if (fadeRight && sample >= rightCenter - fadeHalf)
                rightBlend = resetSmoothstep(
                    static_cast<float>((rightCenter + fadeHalf) - sample) /
                    static_cast<float>(2 * fadeHalf));

              const float blend = std::min(leftBlend, rightBlend);
              const auto index = static_cast<size_t>(sample);
              targetSegment[index] +=
                  blend * (originalSegment[index] - targetSegment[index]);
            }
          }

          // Commit only the edited interval. Preserve the 1024-sample
          // smoothstep fade (~23 ms at 44.1 kHz), allowing a conservative
          // displacement of at most 128 samples (~2.9 ms) when agreement
          // across the full overlap meaningfully improves.
          constexpr int kCommitFadeHalfSamples = 512;
          constexpr int kSpliceSearchRadiusSamples = 128;
          std::vector<float> commitMask(static_cast<size_t>(samplesToWrite),
                                        0.0f);
          const int outputReference = std::min(referenceChannel, stage->numChannels() - 1);
          const float *existingSamples = originalSegment.data();
          const auto restoreEdges = [&](float* data, int channel) {
            for (const auto& range : commitFrameRanges) {
              splices->restore(data, channel, startSample, samplesToWrite, range.start * hopSize);
              splices->restore(data, channel, startSample, samplesToWrite, range.end * hopSize);
            }
          };
          if (splices) {
            // Scoring reads only within radius of a commit edge. The
            // synthesized scratch buffer is no longer needed after blending.
            restoreEdges(synthesizedAudio.data(), outputReference);
            existingSamples = synthesizedAudio.data();
          }
          auto smoothstep = [](float t) {
            t = std::clamp(t, 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
          };
          for (const auto &range : wetCommitRanges) {
            const int bodyStart =
                (range.start - capturedStartFrame) * hopSize;
            const int bodyEnd = (range.end - capturedStartFrame) * hopSize;
            const int bodySamples = bodyEnd - bodyStart;
            if (bodySamples <= 0)
              continue;

            // Quarter of the body rather than a half: the fade is centred on
            // a searched point, not on the boundary, so it needs room to be
            // displaced into without colliding with the fade at the far end.
            const int fadeHalf =
                std::min(kCommitFadeHalfSamples,
                         std::max(1, bodySamples / 4));
            const bool fadeLeft = range.start > 0;
            const bool fadeRight = range.end * hopSize < totalSamples;
            const int nonOverlappingSearchRadius =
                std::max(0, bodySamples / 2 - fadeHalf);
            const int searchRadius =
                std::min(kSpliceSearchRadiusSamples, nonOverlappingSearchRadius);
            const int leftCenter = fadeLeft
                                       ? findBestCommitSpliceCenter(
                                             existingSamples, targetSegment,
                                             bodyStart, searchRadius, fadeHalf)
                                       : bodyStart;
            const int rightCenter = fadeRight
                                        ? findBestCommitSpliceCenter(
                                              existingSamples, targetSegment,
                                              bodyEnd, searchRadius, fadeHalf)
                                        : bodyEnd;
            const int leftFadeStart = leftCenter - fadeHalf;
            const int leftFadeEnd = leftCenter + fadeHalf;
            const int rightFadeStart = rightCenter - fadeHalf;
            const int rightFadeEnd = rightCenter + fadeHalf;
            const int firstSample =
                std::max(0, fadeLeft ? leftFadeStart : bodyStart);
            const int lastSample = std::min(
                samplesToWrite, fadeRight ? rightFadeEnd : bodyEnd);

            for (int sample = firstSample; sample < lastSample; ++sample) {
              float leftBlend = 1.0f;
              if (fadeLeft && sample < leftFadeEnd)
                leftBlend = smoothstep(
                    static_cast<float>(sample - leftFadeStart) /
                    static_cast<float>(2 * fadeHalf));

              float rightBlend = 1.0f;
              if (fadeRight && sample >= rightFadeStart)
                rightBlend = smoothstep(
                    static_cast<float>(rightFadeEnd - sample) /
                    static_cast<float>(2 * fadeHalf));

              const float blend = std::min(leftBlend, rightBlend);
              auto &mask = commitMask[static_cast<size_t>(sample)];
              mask = std::max(mask, blend);
            }
          }

          if (capturedCancelFlag->load()) {
            finishOnMessageThread(false);
            return;
          }
          const int originalCount = std::clamp(totalOrigSamples - startSample, 0, samplesToWrite);
          // Own the full possible support, not only positive weights: a previous
          // splice may have selected a different centre for the same boundary.
          std::vector<RenderTransaction::Range> support;
          for (const auto& r : commitFrameRanges) {
            const int body = (r.end-r.start)*hopSize;
            const int half = std::min(kCommitFadeHalfSamples, std::max(1,body/4));
            const int reach = half + std::min(kSpliceSearchRadiusSamples, std::max(0,body/2-half));
            support.push_back({(r.start-capturedStartFrame)*hopSize-reach,
                               (r.end-capturedStartFrame)*hopSize+reach});
          }
          support = RenderTransaction::merge(std::move(support), samplesToWrite);
          for (const auto r : support) stage->mark(startSample+r.first, startSample+r.last);
          // Samples outside the rendered notes that belong to an edited neighbour.
          std::vector<RenderTransaction::Range> kept;
          for (const auto &k : keepCurrent) {
            int from = k.first;
            for (const auto &r : RenderTransaction::merge([&] {
                   std::vector<RenderTransaction::Range> own;
                   for (const auto &c : commitFrameRanges)
                     own.push_back({(c.start - capturedStartFrame) * hopSize,
                                    (c.end - capturedStartFrame) * hopSize});
                   return own;
                 }(), samplesToWrite)) {
              if (r.last <= from) continue;
              if (r.first >= k.last) break;
              if (r.first > from) kept.push_back({from, r.first});
              from = r.last;
            }
            if (from < std::min(k.last, samplesToWrite))
              kept.push_back({from, std::min(k.last, samplesToWrite)});
          }
          for (int channel = 0; channel < stage->numChannels(); ++channel) {
            auto *destination = stage->wet(channel, startSample, startSample+samplesToWrite);
            if (channel < static_cast<int>(current.size()))
              for (const auto r : kept)
                std::copy(current[channel].begin() + r.first,
                          current[channel].begin() + r.last, destination + r.first);
            const float *source = stage->dry(channel, startSample, startSample+samplesToWrite);
            if (splices) restoreEdges(destination, channel);
            const float gain = channel == outputReference ? 1.0f
                : StereoRender::projection(originalSegment.data(), source, originalCount);
            for (const auto r : support) for (int sample=r.first; sample<r.last; ++sample) {
              const auto i = static_cast<size_t>(sample);
              const float rendered = channel == outputReference ? targetSegment[i]
                  : StereoRender::replaceSharedSignal(source[i], originalSegment[i], targetSegment[i], gain);
              destination[i] = RenderTransaction::splice(splices || !kept.empty() ? destination[i] : source[i],rendered,commitMask[i]);
            }
          }

          // Exact restore next to unedited audio.
          //
          // Reverting a note (undo or Restore) copies the original into its
          // body, but the splices above still crossfade each edge between the
          // original, this pass's render and whatever the composite already
          // held - which includes the reverted edit's own earlier crossfade.
          // So a revert never gave back the original around the edges, and
          // every edit/revert cycle left slightly different audio there (up to
          // -21 dBFS in an A/B of two identical edit/undo exports).
          //
          // Where no edited audio is nearby, the composite around the note
          // should simply be the original, so copy it sample for sample over
          // the note and past each such edge far enough to cover any earlier
          // splice. A straight copy, not a blend: blending with weight 1.0 is
          // not bit-exact in float. Edges next to edited audio keep their
          // crossfade; there the body is still copied up to where it starts.
          //
          // Timing patches protect only their own samples (including fades).
          // A global formant shift still means no note is neutral.
          {
            // Covers the widest splice any version has written past a note
            // edge: commit fade (512 before, 384 now) + 128 search, and the
            // reset fade 256 + 128 search.
            constexpr int kExactRestoreReachSamples = 2 * 512;
            static_assert(kExactRestoreReachSamples >=
                              kCommitFadeHalfSamples + kSpliceSearchRadiusSamples,
                          "exact restore must cover the commit splice");
            static_assert(kExactRestoreReachSamples >=
                              kResetFadeHalfSamples +
                                  kResetSpliceSearchRadiusSamples,
                          "exact restore must cover the reset splice");

            const int originalSamples = totalOrigSamples;
            if (!hasGlobalFormant && !resetSpans.empty() && originalSamples > 0 &&
                stage->numChannels() > 0) {
              std::vector<OriginalWaveformRestore::Range> timingProtectedRanges;
              for (const auto &patch : audioMovePatches) {
                // Timing clear fades extend 128 samples outside the gap.
                if (patch.clearStartSample >= 0 &&
                    patch.clearEndSample > patch.clearStartSample)
                  timingProtectedRanges.push_back({
                      patch.clearStartSample - kTimingClearFadeSamples,
                      patch.clearEndSample + kTimingClearFadeSamples});
                if (patch.samples.getNumSamples() != 0)
                  timingProtectedRanges.push_back({
                      patch.destinationStartSample,
                      patch.destinationStartSample +
                          patch.samples.getNumSamples()});
              }
              const auto &allNotes = *notesSnapshot;

              // True if audio of an edited note (current edit, or rendered
              // audio still in the composite) can reach [absStart, absEnd).
              // Notes being reverted in this pass are excluded: their
              // renderedEdit flag is only cleared after this block.
              auto editedAudioNear = [&](int absStart, int absEnd) {
                for (const auto &note : allNotes) {
                  if (note.isRest())
                    continue;
                  const bool neutral = note.isNeutralForOriginalWaveform();
                  if (note.isDirty() && neutral)
                    continue;
                  if (neutral && !note.hasRenderedEdit())
                    continue;
                  const int first = std::min(
                      {note.getStartFrame(), note.getSrcStartFrame(),
                       note.getRenderedStartFrame()});
                  const int last = std::max(
                      {note.getEndFrame(), note.getSrcEndFrame(),
                       note.getRenderedEndFrame()});
                  const int footprintStart =
                      first * hopSize - kExactRestoreReachSamples;
                  const int footprintEnd =
                      last * hopSize + kExactRestoreReachSamples;
                  if (footprintStart < absEnd && footprintEnd > absStart)
                    return true;
                }
                return false;
              };

              const int writeLimit =
                  std::min(samplesToWrite, originalSamples - startSample);
              for (const auto &span : resetSpans) {
                const int absStart = startSample + span.startSample;
                const int absEnd = startSample + span.endSample;
                const bool leftExact = !editedAudioNear(
                    absStart - kExactRestoreReachSamples, absStart);
                const bool rightExact = !editedAudioNear(
                    absEnd, absEnd + kExactRestoreReachSamples);

                const int copyStart = std::max(
                    0, leftExact ? span.startSample - kExactRestoreReachSamples
                                 : span.startSample + kExactRestoreReachSamples);
                const int copyEnd = std::min(
                    writeLimit, rightExact
                                    ? span.endSample + kExactRestoreReachSamples
                                    : span.endSample - kExactRestoreReachSamples);
                if (copyEnd <= copyStart)
                  continue;

                const int a = startSample + copyStart, b = startSample + copyEnd;
                // Local pointers, local protected coordinates (no pointer before a block).
                auto protectedLocal = timingProtectedRanges;
                for (auto& r : protectedLocal) { r.start -= a; r.end -= a; }
                stage->mark(a,b);
                for (int c=0; c<stage->numChannels(); ++c)
                  OriginalWaveformRestore::copy(stage->wet(c,a,b), stage->dry(c,a,b),
                                                 0,b-a,protectedLocal);
              }
            }
          }

          // Apply fixed-length audio attached to timing-region boundaries.
          // These joins happen after the synthesized commit, so they need
          // their own smoothing instead of hard clear/copy operations.
          constexpr int kTimingPatchBoundaryMarginSamples = 512;
          constexpr int kTimingPatchFadeHalfSamples = 128;
          constexpr int kTimingPatchAnalysisHalfSamples = 128;

          // Vacated timing gaps are fully silent. Their click prevention is
          // applied as a release/attack inside the adjacent regions below.
          for (int channel = 0; channel < stage->numChannels();
               ++channel) {
            for (const auto &patch : audioMovePatches) {
              if (patch.clearStartSample < 0 ||
                  patch.clearEndSample <= patch.clearStartSample)
                continue;

              const int clearStart =
                  std::clamp(patch.clearStartSample, 0, totalSamples);
              const int clearEnd =
                  std::clamp(patch.clearEndSample, clearStart, totalSamples);
              const int clearCount = clearEnd - clearStart;
              if (clearCount <= 0)
                continue;
              if (channel == 0) stage->mark(clearStart,clearEnd);
              std::fill_n(stage->wet(channel,clearStart,clearEnd),clearCount,0.0f);
            }
          }

          // Adaptively crossfade each moved patch at both ends. The shorter
          // fades stay inside the patch while the search remains bounded by
          // the same 512-sample timing margin.
          for (const auto &patch : audioMovePatches) {
            const int copyStart = std::clamp(
                patch.destinationStartSample, 0, totalSamples);
            const int sourceOffset = copyStart - patch.destinationStartSample;
            const int copyCount = std::min(
                patch.samples.getNumSamples() - sourceOffset,
                totalSamples - copyStart);
            if (copyCount <= 0)
              continue;

            const int patchReference = std::min(referenceChannel, patch.samples.getNumChannels() - 1);
            const float* reference = patch.samples.getReadPointer(patchReference, sourceOffset);
            const std::vector<float> movedSamples(reference, reference + copyCount);
            const int fadeHalf =
                std::min(kTimingPatchFadeHalfSamples,
                         std::max(1, copyCount / 4));
            const int searchRadius = std::min(
                std::max(0, kTimingPatchBoundaryMarginSamples - 2 * fadeHalf),
                std::max(0, copyCount / 2 - 2 * fadeHalf));
            const int analysisHalf =
                std::min(kTimingPatchAnalysisHalfSamples, fadeHalf);
            const float *existing =
                stage->wet(outputReference, copyStart, copyStart + copyCount);
            const int leftCenter = findBestSpliceCenter(
                existing, movedSamples, fadeHalf, searchRadius, analysisHalf);
            const int rightCenter = findBestSpliceCenter(
                existing, movedSamples, copyCount - fadeHalf, searchRadius,
                analysisHalf);
            const int leftFadeStart = leftCenter - fadeHalf;
            const int leftFadeEnd = leftCenter + fadeHalf;
            const int rightFadeStart = rightCenter - fadeHalf;
            const int rightFadeEnd = rightCenter + fadeHalf;

            std::vector<float> patchMask(static_cast<size_t>(copyCount), 0.0f);
            for (int sample = std::max(0, leftFadeStart);
                 sample < std::min(copyCount, rightFadeEnd); ++sample) {
              float leftBlend = 1.0f;
              if (sample < leftFadeEnd)
                leftBlend = smoothstep(
                    static_cast<float>(sample - leftFadeStart) /
                    static_cast<float>(2 * fadeHalf));

              float rightBlend = 1.0f;
              if (sample >= rightFadeStart)
                rightBlend = smoothstep(
                    static_cast<float>(rightFadeEnd - sample) /
                    static_cast<float>(2 * fadeHalf));

              patchMask[static_cast<size_t>(sample)] =
                  std::min(leftBlend, rightBlend);
            }

            for (int channel = 0;
                 channel < stage->numChannels(); ++channel) {
              if (channel == 0) stage->mark(copyStart,copyStart+copyCount);
              auto* destination = stage->wet(channel,copyStart,copyStart+copyCount);
              const auto* movedChannel = patch.samples.getReadPointer(
                  std::min(channel, patch.samples.getNumChannels() - 1), sourceOffset);
              for (int sample = 0; sample < copyCount; ++sample) {
                const float blend = patchMask[static_cast<size_t>(sample)];
                if (blend <= 0.0f)
                  continue;
                destination[sample] = RenderTransaction::splice(destination[sample],movedChannel[sample],blend);
              }
            }
          }

          // Shape audio on the occupied sides of each gap. Keeping these
          // envelopes outside the cleared samples guarantees that the gap
          // remains visually and audibly silent.
          for (int channel = 0; channel < stage->numChannels();
               ++channel) {
            for (const auto &patch : audioMovePatches) {
              if (patch.clearStartSample < 0 ||
                  patch.clearEndSample <= patch.clearStartSample)
                continue;

              const int clearStart =
                  std::clamp(patch.clearStartSample, 0, totalSamples);
              const int clearEnd =
                  std::clamp(patch.clearEndSample, clearStart, totalSamples);
              if (patch.releaseBeforeClear && clearStart > 0) {
                const int fadeCount =
                    std::min(kTimingClearFadeSamples, clearStart);
                const int fadeStart = clearStart - fadeCount;
                if (channel == 0) stage->mark(fadeStart,clearStart);
                auto* destination = stage->wet(channel,fadeStart,clearStart);
                const float denominator =
                    static_cast<float>(std::max(1, fadeCount - 1));
                for (int sample = 0; sample < fadeCount; ++sample) {
                  const float gain = smoothstep(
                      static_cast<float>(fadeCount - 1 - sample) /
                      denominator);
                  destination[sample] *= gain;
                }
              }
              if (patch.attackAfterClear && clearEnd < totalSamples) {
                const int fadeCount = std::min(kTimingClearFadeSamples,
                                               totalSamples - clearEnd);
                if (channel == 0) stage->mark(clearEnd,clearEnd+fadeCount);
                auto* destination = stage->wet(channel,clearEnd,clearEnd+fadeCount);
                const float denominator =
                    static_cast<float>(std::max(1, fadeCount - 1));
                for (int sample = 0; sample < fadeCount; ++sample) {
                  const float gain = smoothstep(
                      static_cast<float>(sample) / denominator);
                  destination[sample] *= gain;
                }
              }
            }
          }

          // Persist only semantic render state. Previously this loop stored a
          // copy of the rendered samples on every note; the composite waveform
          // is now authoritative, while this flag keeps adjacency selection and
          // project edit detection independent of audio caches.
          const bool hasF0DirtyRange = f0DirtyStart >= 0 && f0DirtyEnd >= 0;
          auto overlapsF0DirtyRange = [&](const Note &note) {
            return hasF0DirtyRange && note.getStartFrame() < f0DirtyEnd &&
                   note.getEndFrame() > f0DirtyStart;
          };
          auto isCommitAnchor = [&](const Note &note) {
            if (note.isRest())
              return false;
            if (note.isDirty())
              return true;

            // F0-range edits may not mark a specific note dirty. In that case,
            // notes overlapping the F0 dirty range are the edited anchors.
            return !hasDirtyNoteAnchors && overlapsF0DirtyRange(note);
          };

          std::vector<std::pair<size_t,bool>> noteUpdates;
          for (size_t index = 0; index < notesSnapshot->size(); ++index) {
            const auto& note = (*notesSnapshot)[index];
            if (note.isRest())
              continue;

            const int noteStart = note.getStartFrame();
            const int noteEnd = note.getEndFrame();
            const int overlapStart = std::max(capturedStartFrame, noteStart);
            const int overlapEnd = std::min(capturedEndFrame, noteEnd);
            if (overlapEnd <= overlapStart)
              continue;

            const bool isF0Anchor =
                !hasDirtyNoteAnchors && overlapsF0DirtyRange(note);
            if (!isCommitAnchor(note))
              continue;

            const bool isNeutralReset =
                !hasGlobalFormant && note.isDirty() && note.isNeutralForOriginalWaveform() &&
                !isF0Anchor;
            noteUpdates.emplace_back(index,!isNeutralReset);
          }

          if (!stage->seal()) { finishOnMessageThread(false); return; }
          if (checkpoint) checkpoint();
          finishOnMessageThread(true, [capturedProject, stage, noteCount=notesSnapshot->size(),
                                      updates=std::move(noteUpdates)] {
            auto& output = capturedProject->getAudioData().waveform;
            auto& notes = capturedProject->getNotes();
            if (notes.size() != noteCount || output.getNumSamples() != stage->numSamples()
                || output.getNumChannels() != stage->numChannels()) return false;
            if (!stage->publish([&](int c,int a,int b,const float* src) {
              output.copyFrom(c,a,src,b-a);
            })) return false;
            for (const auto& u : updates) {
              notes[u.first].setRenderedEdit(u.second);
              notes[u.first].setSynthDirty(false);
            }
            return true;
          });
          } catch (const RenderTransaction::InvalidWindow&) {
            finishOnMessageThread(false);
          }
        });
      };

  if (restoreOriginal) {
    // A reset must still commit the dry source, gain and edit history. The
    // all-dry mask discards this scratch buffer without running the model.
    onRendered(std::vector<float>(numSynthSamples, 0.0f));
  } else if (usePsola) {
    psola.renderAsync(std::move(dspRequest), std::move(onRendered),
                      capturedCancelFlag);
  } else {
    vocoder->inferAsync(std::move(melRange), std::move(adjustedF0Range),
                        std::move(onRendered), capturedCancelFlag,
                        std::move(vocoderFrameRanges));
  }
}
