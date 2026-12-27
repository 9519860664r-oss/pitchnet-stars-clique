#pragma once

#include "../Models/Project.h"
#include "../Models/ProjectSerializer.h"
#include "../Utils/Constants.h"
#include "../Audio/SynthesisEngineType.h"
#include <cstring>
#include <deque>

// Splice fades depend on the previous composite. Returning to the same pitch
// by running synthesis again therefore doesn't return to the same samples.
// Retain recent immutable playback snapshots, never editor/undo note pointers.
class RenderedPitchHistory {
public:
  // Explicit engine refreshes re-render identical inputs. Never label the
  // previous engine's output with the newly selected engine.
  void rememberBeforeEdit(std::shared_ptr<const Project> snapshot, SynthesisEngineType engine,
                          const Project &edited) {
    if (snapshot && !matches(*snapshot, edited))
      remember(std::move(snapshot), engine);
  }

  void remember(std::shared_ptr<const Project> snapshot, SynthesisEngineType engine) {
    if (!snapshot || snapshot->hasDirtyNotes() || snapshot->hasF0DirtyRange())
      return;
    const auto &audio = snapshot->getAudioData();
    if (!audio.originalWaveform.getNumSamples() || !audio.waveform.getNumSamples())
      return;
    // Keep one immutable source per take. Store only the blocks that differ
    // from that reference, so a second preview cannot evict the pre-draw mix.
    if (snapshot == reference && referenceEngine == engine)
      return;
    if (reference && !sameSource(*reference, *snapshot))
      *this = {};
    if (!reference) {
      const size_t bytes = guideBytes(*snapshot) + sizeof(float) *
          (size_t(audio.waveform.getNumSamples()) * audio.waveform.getNumChannels() +
           size_t(audio.originalWaveform.getNumSamples()) * audio.originalWaveform.getNumChannels() +
           size_t(audio.getNumFrames()) * (audio.deferredMel ? NUM_MELS :
               audio.melSpectrogram.empty() ? 0 : audio.melSpectrogram.front().size())) +
          size_t(audio.getNumFrames()) * sizeof(std::vector<float>);
      if (bytes > budget)
        return;
      retained = referenceBytes = bytes;
      reference = snapshot;
      referenceEngine = engine;
      return;
    }
    if ((engine == referenceEngine && matches(*reference, *snapshot)) ||
        (!entries.empty() && entries.front().engine == engine &&
         matches(*entries.front().project, *snapshot)))
      return;

    const auto available = budget - referenceBytes;
    const auto metadata = guideBytes(*snapshot);
    if (metadata > available)
      return;
    Entry entry{snapshot->makeLightCopy(false, false), engine, {}, metadata};
    const auto &base = reference->getAudioData().waveform;
    for (int ch = 0; ch < base.getNumChannels(); ++ch) {
      for (int pos = 0; pos < base.getNumSamples(); pos += 4096) {
        const int count = std::min(4096, base.getNumSamples() - pos);
        const auto *samples = audio.waveform.getReadPointer(ch, pos);
        if (std::memcmp(base.getReadPointer(ch, pos), samples, sizeof(float) * count) == 0)
          continue;
        entry.bytes += sizeof(Block) + sizeof(float) * count;
        // A delta that cannot fit alongside the reference must not evict
        // a valid Undo entry just to be discarded itself.
        if (entry.bytes > available)
          return;
        entry.blocks.push_back({ch, pos, std::vector<float>(samples, samples + count)});
      }
    }
    while (!entries.empty() && (entries.size() >= 7 || retained + entry.bytes > budget)) {
      retained -= entries.back().bytes;
      entries.pop_back();
    }
    if (retained + entry.bytes <= budget) {
      retained += entry.bytes;
      entries.push_front(std::move(entry));
    }
  }

  bool restore(Project &target, SynthesisEngineType engine) const {
    if (!reference)
      return false;
    const auto apply = [&](const Project &source) {
      target.getAudioData().waveform.makeCopyOf(reference->getAudioData().waveform);
      for (size_t i = 0; i < target.getNotes().size(); ++i) {
        auto &note = target.getNotes()[i];
        const auto &saved = source.getNotes()[i];
        note.setRenderedEdit(saved.hasRenderedEdit());
        note.setRenderedFrames(saved.getRenderedStartFrame(), saved.getRenderedEndFrame());
        note.setSynthDirty(saved.isSynthDirty());
      }
      target.clearAllDirty();
    };
    for (const auto &entry : entries) {
      if (entry.engine != engine || !matches(*entry.project, target))
        continue;
      if (!sameSource(*reference, target))
        return false;
      apply(*entry.project);
      for (const auto &block : entry.blocks)
        target.getAudioData().waveform.copyFrom(block.channel, block.start, block.samples.data(),
                                               static_cast<int>(block.samples.size()));
      return true;
    }
    if (engine != referenceEngine || !matches(*reference, target) || !sameSource(*reference, target))
      return false;
    apply(*reference);
    return true;
  }

private:
  static size_t guideBytes(const Project &project) {
    const auto &a = project.getAudioData();
    size_t bytes = sizeof(Project) + sizeof(Note) * project.getNotes().size() +
                   sizeof(float) * (a.rawF0.size() + a.cleanedF0.size() + a.denseF0.size() +
                                    a.f0.size() + a.baseF0.size() + a.basePitch.size() +
                                    a.deltaPitch.size() + a.alignFeatures.size()) +
                   a.voicedMask.size() + a.vadMask.size();
    for (const auto &note : project.getNotes()) {
      if (const auto& layer = note.getPitchCenterLayer())
        bytes += sizeof(Note::PitchCenterLayer) +
                 sizeof(float) * (layer->sourceBaked.size() + layer->applied.size());
      bytes += sizeof(float) * (note.getDeltaPitch().size() + note.getOriginalDeltaPitch().size() +
                              note.getBakedDeltaPitch().size() + note.getF0Values().size() +
                              note.getUnisonSourceDelta().size() + note.getUnisonTargetDelta().size()) +
               sizeof(Note::WarpAnchor) * (note.getWarpAnchors().size() + note.getAlignSourceAnchors().size());
    }
    return bytes;
  }

  static bool matches(const Project &a, const Project &b) {
    const auto &x = a.getAudioData();
    const auto &y = b.getAudioData();
    if (a.getNotes().size() != b.getNotes().size() ||
        a.getFormantShift() != b.getFormantShift() ||
        a.getGlobalPitchOffset() != b.getGlobalPitchOffset() ||
        x.basePitch.size() != y.basePitch.size() || x.deltaPitch.size() != y.deltaPitch.size() ||
        x.basePitch.size() != x.deltaPitch.size())
      return false;
    for (size_t i = 0; i < a.getNotes().size(); ++i) {
      const auto &l = a.getNotes()[i];
      const auto &r = b.getNotes()[i];
      if (l.isRest() != r.isRest() || l.getStartFrame() != r.getStartFrame() ||
          l.getEndFrame() != r.getEndFrame() || l.getSrcStartFrame() != r.getSrcStartFrame() ||
          l.getSrcEndFrame() != r.getSrcEndFrame() || l.getWarpAnchors() != r.getWarpAnchors() ||
          l.getSibilantHead() != r.getSibilantHead() || l.getSibilantTail() != r.getSibilantTail() ||
          l.getSibilantBalance() != r.getSibilantBalance() || l.getVolumeDb() != r.getVolumeDb() ||
          l.getFormantShift() != r.getFormantShift() ||
          l.isNeutralForOriginalWaveform() != r.isNeutralForOriginalWaveform())
        return false;
    }
    // Reconstructing a linked curve can round its base and delta separately.
    // Compare the actual sum, allowing less than 0.002 cents of roundoff.
    for (size_t i = 0; i < x.basePitch.size(); ++i)
      if (!(std::abs((x.basePitch[i] + x.deltaPitch[i]) -
                     (y.basePitch[i] + y.deltaPitch[i])) <= 0.00002f))
        return false;
    return true;
  }

  static bool sameSource(const Project &a, const Project &b) {
    const auto &x = a.getAudioData();
    const auto &y = b.getAudioData();
    if (x.sampleRate != y.sampleRate || x.timelineOffsetSeconds != y.timelineOffsetSeconds ||
        x.waveform.getNumChannels() != y.waveform.getNumChannels() ||
        x.waveform.getNumSamples() != y.waveform.getNumSamples() ||
        x.originalWaveform.getNumChannels() != y.originalWaveform.getNumChannels() ||
        x.originalWaveform.getNumSamples() != y.originalWaveform.getNumSamples() ||
        x.voicedMask != y.voicedMask || x.denseF0 != y.denseF0 ||
        (x.denseF0.empty() && x.f0 != y.f0))
      return false;
    for (int ch = 0; ch < x.originalWaveform.getNumChannels(); ++ch)
      if (std::memcmp(x.originalWaveform.getReadPointer(ch), y.originalWaveform.getReadPointer(ch),
                      sizeof(float) * size_t(x.originalWaveform.getNumSamples())) != 0)
        return false;
    // A cold playback snapshot and its writable copy can have the exact
    // same source. Do not accept edited/pasted mel just because PCM matches.
    if (x.deferredMel && y.deferredMel)
      return true;
    return ProjectSerializer::sourceMel(x) == ProjectSerializer::sourceMel(y);
  }

  struct Block {
    int channel, start;
    std::vector<float> samples;
  };
  struct Entry {
    std::shared_ptr<const Project> project;
    SynthesisEngineType engine;
    std::vector<Block> blocks;
    size_t bytes;
  };
  static constexpr size_t budget = 96 * 1024 * 1024;
  std::shared_ptr<const Project> reference;
  SynthesisEngineType referenceEngine{};
  size_t retained = 0, referenceBytes = 0;
  std::deque<Entry> entries;
};
