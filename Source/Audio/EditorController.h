#pragma once

#include "../JuceHeader.h"
#include "AudioEngine.h"
#include "Engine/PlaybackController.h"
#include "FCPEPitchDetector.h"
#include "PitchDetectorType.h"
#include "RMVPEPitchDetector.h"
#include "GAMEDetector.h"
#include "Synthesis/IncrementalSynthesizer.h"
#include "SynthesisEngineType.h"
#include "Vocoder.h"
#include "../Models/Project.h"
#include "../Utils/AppLogger.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

class EditorController
{
public:
  explicit EditorController(bool enableAudioDevice);
  ~EditorController();

  // Signal cancellation without waiting; safe to repeat before destruction.
  void requestShutdown();

  Project *getProject() const { return project.get(); }
  std::unique_ptr<Project> takeProject();
  void setProject(std::unique_ptr<Project> newProject);

  AudioEngine *getAudioEngine() const { return audioEngine.get(); }
  Vocoder *getVocoder() const { return vocoder.get(); }
  IncrementalSynthesizer *getIncrementalSynth() const
  {
    return incrementalSynth.get();
  }
  PlaybackController *getPlaybackController() const
  {
    return playbackController.get();
  }

  void setPitchDetectorType(PitchDetectorType type)
  {
    pitchDetectorType = type == PitchDetectorType::RMVPE &&
                                !rmvpeModelPath.existsAsFile()
                            ? PitchDetectorType::FCPE
                            : type;
  }

  // The engine is one choice for the whole process (see
  // preferredSynthesisEngine): setting it here sets it for every track.
  void setSynthesisEngineType(SynthesisEngineType type)
  {
    setPreferredSynthesisEngine(type);
    synthesisEngineType = type;
    if (incrementalSynth)
      incrementalSynth->setSynthesisEngine(type);
  }

  SynthesisEngineType getSynthesisEngineType() const
  {
    return preferredSynthesisEngine();
  }

  void setDeviceConfig(const juce::String &deviceName, int gpuDeviceId);

  void reloadInferenceModels(bool async);
  bool isSelectedPitchDetectorLoaded() const;
  bool isInferenceBusy() const;
  bool isLoading() const { return isLoadingAudio.load(); }
  bool isLoadCancelled() const { return cancelLoadingFlag.load(); }

  using ProgressCallback =
      std::function<void(double, const juce::String &)>;
  using LoadCompleteCallback =
      std::function<void(const juce::AudioBuffer<float> &)>;
  using HostAnalysisCompleteCallback = std::function<void()>;
  using HostAnalysisResultCallback = std::function<void(std::unique_ptr<Project>)>;
  using CancelCallback = std::function<void()>;

  void loadAudioFileAsync(const juce::File &file,
                          const ProgressCallback &onProgress,
                          const LoadCompleteCallback &onComplete,
                          const CancelCallback &onCancelled);
  void setHostAudioAsync(const juce::AudioBuffer<float> &buffer,
                         double sampleRate,
                         const ProgressCallback &onProgress,
                         const HostAnalysisCompleteCallback &onComplete);
  void setHostAudioAsync(juce::AudioBuffer<float> &&buffer,
                         double sampleRate,
                         const ProgressCallback &onProgress,
                         const HostAnalysisCompleteCallback &onComplete,
                         const HostAnalysisResultCallback &onResult = {});
  void requestCancelLoading();

  void resynthesizeIncrementalAsync(
      Project &project,
      const std::function<void(const juce::String &)> &onProgress,
      const std::function<void(bool)> &onComplete,
      std::atomic<bool> &pendingRerun,
      bool isPluginMode,
      const std::function<bool()> &restoreBeforeRender = {},
      std::shared_ptr<PitchDrawSplices> preview = {});

  // The next render is owned by the linked-track coordinator.
  void deferIncrementalRender(std::atomic<bool> &pendingRerun);

  /** Starts loading the vocoder model on a background thread (a fraction
      of a second on a GPU), so the first render does not freeze the window
      while it loads. Safe to call more than once. */
  void preloadVocoderAsync();

  void analyzeAudio(Project &targetProject,
                    const std::function<void(double, const juce::String &)>
                        &onProgress,
                    std::function<void()> onComplete = nullptr,
                    const std::function<bool()> &cancelled = {});

  void segmentIntoNotes(Project &targetProject,
                        std::function<void()> onStreamingUpdate = nullptr,
                        std::function<void(double)> onProgress = nullptr,
                        bool rebuildPitchCurves = true);

  void analyzeAudioAsync(
      const std::function<void(Project &)> &onProjectReady,
      const std::function<void()> &onProjectChanged);

  void segmentIntoNotesAsync(
      const std::function<void(Project &)> &onProjectReady,
      const std::function<void()> &onNotesChanged);

private:
  template <typename Detector>
  struct SharedDetector
  {
    Detector model;
    std::mutex runMutex;
  };

  template <typename Detector>
  static std::shared_ptr<SharedDetector<Detector>> getSharedDetector(
      const juce::File &path, GPUProvider provider, int deviceId,
      const std::function<bool(Detector &, GPUProvider, int)> &load);

  std::pair<juce::String, int> getDeviceConfig() const;
  GPUProvider getProviderFromDevice(const juce::String &device) const;
  std::unique_ptr<Project> project;
  std::unique_ptr<AudioEngine> audioEngine;
  std::shared_ptr<SharedDetector<FCPEPitchDetector>> fcpePitchDetector;
  std::shared_ptr<SharedDetector<RMVPEPitchDetector>> rmvpePitchDetector;
  std::shared_ptr<SharedDetector<GAMEDetector>> gameDetector;
  std::unique_ptr<Vocoder> vocoder;
  std::unique_ptr<IncrementalSynthesizer> incrementalSynth;
  std::unique_ptr<PlaybackController> playbackController;

  juce::File fcpeModelPath;
  juce::File melFilterbankPath;
  juce::File centTablePath;
  juce::File rmvpeModelPath;
  juce::File gameModelDir;
  std::atomic<PitchDetectorType> pitchDetectorType{PitchDetectorType::FCPE};
  std::atomic<SynthesisEngineType> synthesisEngineType{preferredSynthesisEngine()};
  mutable std::mutex deviceMutex;
  juce::String device = "CPU";
  int deviceId = 0;

  std::atomic<bool> shuttingDown{false};
  std::atomic<bool> isReloadingModels{false};
  std::thread modelReloadThread;

  // Background vocoder load: a render that finds the model not loaded yet
  // waits for it here (message thread) instead of loading it in place.
  std::thread vocoderLoadThread;
  std::atomic<bool> vocoderLoading{false};
  bool vocoderLoadFailed = false;
  std::function<void()> afterVocoderLoad;
  std::shared_ptr<std::atomic<bool>> aliveToken = std::make_shared<std::atomic<bool>>(true);

  // Async load state
  juce::ThreadPool &getAnalysisPool();
  std::unique_ptr<juce::ThreadPool> analysisPool;
  std::atomic<std::uint64_t> projectRevision{0};
  bool projectAnalysisPending = false;
  std::atomic<bool> isLoadingAudio{false};
  std::atomic<bool> cancelLoadingFlag{false};
  std::atomic<std::uint64_t> hostAnalysisJobId{0};

  // Message thread only. A replacement render owns its completion callback,
  // including the latest capture revision and editor/ARA target.
  std::function<void()> pendingRenderRetry;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EditorController)
};
