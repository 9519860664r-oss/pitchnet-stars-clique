#pragma once

#include "../../JuceHeader.h"
#include <map>

class Project;

// Repeated previews must splice against the sound before the first anchor,
// including earlier edits on neighbouring notes. Keep just the two narrow
// windows per range. Accessed only by the synth's serialized apply worker.
struct PitchDrawSplices {
  explicit PitchDrawSplices(const Project* project) : owner(project) {}
  const Project* const owner;

  void remember(const juce::AudioBuffer<float>& audio, int sample, int radius) {
    const int first = std::max(0, sample - radius);
    const int end = std::min(audio.getNumSamples(), sample + radius);
    if (end <= first || edges.count(sample)) return;
    auto& edge = edges[sample];
    edge.first = first;
    edge.samples.setSize(audio.getNumChannels(), end - first);
    for (int c = 0; c < audio.getNumChannels(); ++c)
      edge.samples.copyFrom(c, 0, audio, c, first, end - first);
  }

  void restore(float* samples, int channel, int start, int length, int boundary) const {
    const auto it = edges.find(boundary);
    if (it == edges.end()) return;
    const auto& edge = it->second;
    if (channel >= edge.samples.getNumChannels()) return;
    const int first = std::max(start, edge.first);
    const int end = std::min(start + length, edge.first + edge.samples.getNumSamples());
    if (first < end)
      std::copy_n(edge.samples.getReadPointer(channel, first - edge.first),
                  end - first, samples + (first - start));
  }

private:
  struct Edge {
    int first = 0;
    juce::AudioBuffer<float> samples;
  };
  std::map<int, Edge> edges;
};
