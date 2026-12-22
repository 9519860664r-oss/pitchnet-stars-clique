#include "../Source/Models/ProjectTimelineOffset.h"
#include "../Source/Utils/Constants.h"
#include "TestAssert.h"

int main() {
  Project project;
  auto &audio = project.getAudioData();
  audio.sampleRate = 44100;
  audio.waveform.setSize(1, HOP_SIZE);
  audio.waveform.clear();
  audio.waveform.setSample(0, 0, 0.5f);
  audio.f0 = {220.0f};
  audio.melSpectrogram = {{1.0f, 2.0f}};

  const double offset = 2.0 * HOP_SIZE / audio.sampleRate;
  CHECK(ProjectTimelineOffset::apply(project, offset));
  CHECK(audio.waveform.getNumSamples() == 3 * HOP_SIZE);
  CHECK(audio.waveform.getSample(0, 0) == 0.0f);
  CHECK(audio.waveform.getSample(0, 2 * HOP_SIZE) == 0.5f);
  CHECK(audio.originalWaveform.getNumSamples() == 0);
  CHECK(audio.f0 == std::vector<float>({0.0f, 0.0f, 220.0f}));
  CHECK(audio.melSpectrogram == std::vector<std::vector<float>>({{}, {}, {1.0f, 2.0f}}));
  CHECK(!ProjectTimelineOffset::apply(project, offset));

  CHECK(ProjectTimelineOffset::apply(project, 0.0));
  CHECK(audio.waveform.getNumSamples() == HOP_SIZE);
  CHECK(audio.waveform.getSample(0, 0) == 0.5f);
  CHECK(audio.f0 == std::vector<float>({220.0f}));
}
