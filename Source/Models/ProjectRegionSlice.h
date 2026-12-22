#pragma once

#include "Project.h"
#include "../Utils/Constants.h"
#include <algorithm>

// The note occupies [left, right) on the output timeline. Keep the
// corresponding source frames and the edited curves.
inline void clipNoteToPlaybackFrames(Note &note, int left, int right) {
  const int oldStart = note.getStartFrame(), oldEnd = note.getEndFrame();
  if (left == oldStart && right == oldEnd)
    return;
  const auto slice = [&](const std::vector<float> &values) {
    const int a = std::clamp(left - oldStart, 0, static_cast<int>(values.size()));
    const int b = std::clamp(right - oldStart, a, static_cast<int>(values.size()));
    return std::vector<float>(values.begin() + a, values.begin() + b);
  };
  const double scale = static_cast<double>(note.getSrcDurationFrames()) / (oldEnd - oldStart);
  const int srcStart = note.getSrcStartFrame();
  note.setSrcStartFrame(srcStart + static_cast<int>(std::lround((left - oldStart) * scale)));
  note.setSrcEndFrame(srcStart + static_cast<int>(std::lround((right - oldStart) * scale)));
  note.setDeltaPitch(slice(note.getDeltaPitch()));
  note.setOriginalDeltaPitch(slice(note.getOriginalDeltaPitch()));
  note.setBakedDeltaPitch(slice(note.getBakedDeltaPitch()));
  note.setF0Values(slice(note.getF0Values()));
  if (note.hasUnisonTarget())
    note.setUnisonTarget(note.getUnisonTargetMidi(), slice(note.getUnisonTargetDelta()));
  if (note.hasUnisonSource())
    note.setUnisonSourceDelta(slice(note.getUnisonSourceDelta()),
                              note.getUnisonSourceWasBaked());
  note.setStartFrame(left);
  note.setEndFrame(right);
  note.clearTimingPreview();
  note.setRenderedEdit(note.hasRenderedEdit());
}

// A later capture overwrites both source and output audio at these frames.
// A time-edited note can cross those frames in either coordinate system.
inline void removeCapturedFramesFromNotes(std::vector<Note> &notes,
                                          juce::Range<int> capture) {
  if (capture.isEmpty())
    return;
  std::vector<Note> surviving;
  surviving.reserve(notes.size());
  for (auto &note : notes) {
    const juce::Range<int> playback(note.getStartFrame(), note.getEndFrame());
    const juce::Range<int> source(note.getSrcStartFrame(), note.getSrcEndFrame());
    if (!playback.intersects(capture) && !source.intersects(capture)) {
      surviving.push_back(std::move(note));
      continue;
    }

    auto sourceOverlap = source.getIntersectionWith(capture);
    juce::Range<int> overwrittenSource;
    if (!playback.isEmpty() && !sourceOverlap.isEmpty()) {
      const auto toPlayback = [&](int frame) {
        return playback.getStart() + juce::roundToInt(
            static_cast<double>(frame - source.getStart()) *
            playback.getLength() / source.getLength());
      };
      overwrittenSource = {toPlayback(sourceOverlap.getStart()),
                           toPlayback(sourceOverlap.getEnd())};
    }

    const auto keep = [&](juce::Range<int> window) {
      if (!window.isEmpty()) {
        auto fragment = note;
        clipNoteToPlaybackFrames(fragment, window.getStart(), window.getEnd());
        surviving.push_back(std::move(fragment));
      }
    };
    const auto keepOutsideOverwrittenSource = [&](juce::Range<int> window) {
      if (window.isEmpty())
        return;
      if (overwrittenSource.isEmpty() || !window.intersects(overwrittenSource)) {
        keep(window);
        return;
      }
      keep(window.withEnd(std::min(window.getEnd(), overwrittenSource.getStart())));
      keep(window.withStart(std::max(window.getStart(), overwrittenSource.getEnd())));
    };
    if (playback.intersects(capture)) {
      keepOutsideOverwrittenSource(playback.withEnd(std::min(playback.getEnd(), capture.getStart())));
      keepOutsideOverwrittenSource(playback.withStart(std::max(playback.getStart(), capture.getEnd())));
    } else {
      keepOutsideOverwrittenSource(playback);
    }
  }
  notes = std::move(surviving);
}

// Projects use absolute timeline frames. Preserve analysis and source buffers
// so time-edited notes can still reference their original source material.
inline void clipProjectToPlaybackRange(Project &project, double start, double end) {
  auto &audio = project.getAudioData();
  const int firstFrame = secondsToFrames(static_cast<float>(start));
  const int lastFrame = secondsToFrames(static_cast<float>(end));
  auto &notes = project.getNotes();
  notes.erase(std::remove_if(notes.begin(), notes.end(), [&](Note &note) {
    const int left = std::max(firstFrame, note.getStartFrame());
    const int right = std::min(lastFrame, note.getEndFrame());
    if (right <= left)
      return true;
    clipNoteToPlaybackFrames(note, left, right);
    return false;
  }), notes.end());
  // Keep absolute analysis/source coordinates, including source material
  // referenced by time-edited notes. Only the output is bounded here.
  audio.timelineOffsetSeconds = start;
  audio.playbackRegionRanges = {{start, end}};
  if (audio.waveform.getNumSamples() > 0) {
    const int endSample = std::min(audio.waveform.getNumSamples(),
                                  juce::roundToInt(end * audio.sampleRate));
    audio.waveform.setSize(audio.waveform.getNumChannels(), endSample, true);
    audio.waveform.clear(0, std::clamp(juce::roundToInt(start * audio.sampleRate), 0, endSample));
  }
}
