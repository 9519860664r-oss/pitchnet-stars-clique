#include "../Source/Audio/EditorController.h"
#include "../Source/Utils/Constants.h"
#include "../Source/Utils/PlatformPaths.h"
#include "TestAssert.h"
#include <cmath>

int main() {
  EditorController controller(false);
  {
    Project silentProject;
    auto &silent = silentProject.getAudioData();
    silent.sampleRate = SAMPLE_RATE;
    silent.waveform.setSize(2, 65 * SAMPLE_RATE);
    silent.waveform.clear();
    double progress = 0.0;
    bool completed = false;
    controller.analyzeAudio(silentProject,
                            [&](double value, const juce::String &) { progress = value; },
                            [&] { completed = true; });
    const size_t frames = 65 * SAMPLE_RATE / HOP_SIZE + 1;
    CHECK(completed && progress == 1.0);
    CHECK(silentProject.getNotes().empty());
    CHECK(silent.melSpectrogram.size() == frames);
    CHECK(silent.melSpectrogram.front() == silent.melSpectrogram.back());
    CHECK(silent.rawF0 == std::vector<float>(frames, 0.0f));
    CHECK(silent.voicedMask == std::vector<bool>(frames, false));
    CHECK(silent.vadMask == silent.voicedMask);
    CHECK(silent.basePitch.size() == frames && silent.deltaPitch.size() == frames);
  }
  controller.setDeviceConfig("CPU", 0);
  if (!PlatformPaths::getModelFile("rmvpe.onnx").existsAsFile()) {
    controller.setPitchDetectorType(PitchDetectorType::RMVPE);
    controller.reloadInferenceModels(false);
    Project voiced;
    auto &data = voiced.getAudioData();
    data.sampleRate = SAMPLE_RATE;
    data.waveform.setSize(1, SAMPLE_RATE);
    for (int i = 0; i < SAMPLE_RATE; ++i)
      data.waveform.setSample(0, i, 0.3f * std::sin(i * 0.031344689f));
    bool completedWithFallback = false;
    controller.analyzeAudio(voiced, [](double, const juce::String &) {},
                            [&] { completedWithFallback = true; });
    CHECK(completedWithFallback);
    CHECK(!data.f0.empty());
  } else {
    controller.reloadInferenceModels(false);
  }

  Project project;
  auto &audio = project.getAudioData();
  audio.sampleRate = SAMPLE_RATE;
  audio.waveform.setSize(1, 32 * HOP_SIZE);
  audio.waveform.clear();
  audio.f0.assign(32, 0.0f);
  audio.voicedMask.assign(32, false);
  for (int frame = 2; frame < 12; ++frame) {
    audio.f0[frame] = 220.0f;
    audio.voicedMask[frame] = true;
  }
  for (int frame = 18; frame < 27; ++frame) {
    audio.f0[frame] = 261.6f;
    audio.voicedMask[frame] = true;
  }

  bool failedInGame = false;
  bool completed = false;
  controller.segmentIntoNotes(project, nullptr, [&](double progress) {
    if (!failedInGame) {
      failedInGame = true;
      throw Ort::Exception("Injected inference failure", ORT_RUNTIME_EXCEPTION);
    }
    completed = progress == 1.0;
  });

  CHECK(failedInGame);
  CHECK(completed);
  const auto &notes = project.getNotes();
  CHECK(notes.size() == 2);
  CHECK(notes[0].getStartFrame() == 2);
  CHECK(notes[0].getEndFrame() == 12);
  CHECK(notes[1].getStartFrame() == 18);
  CHECK(notes[1].getEndFrame() == 27);

  GAMEDetector detector;
  CHECK(detector.loadModels(PlatformPaths::getModelSubDir(
      "GAME", {"encoder.onnx", "segmenter.onnx", "estimator.onnx",
               "bd2dur.onnx", "config.json"})));
  std::vector<float> silence(65 * SAMPLE_RATE, 0.0f);
  double lastProgress = 0.0;
  const auto silentNotes = detector.detectNotesWithProgress(
      silence.data(), static_cast<int>(silence.size()), SAMPLE_RATE,
      [&](double progress) { lastProgress = progress; });
  CHECK(silentNotes.empty());
  CHECK(detector.getLastChunkRanges().empty());
  CHECK(lastProgress == 1.0);
}
