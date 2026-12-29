#include "EditorController.h"
#include "BackgroundWorkLimiter.h"
#include "DirectMLSessionLock.h"
#include "../Utils/NoteAmplitude.h"
#include "../Utils/AnalysisChannel.h"
#include "../Utils/AudioResampler.h"
#include "../Utils/SHA256Utils.h"
#include "../Utils/ScaleUtils.h"
#include "../Utils/Constants.h"
#include "../Utils/F0Smoother.h"
#include "../Utils/Localization.h"
#include "../Utils/MelSpectrogram.h"
#include "../Utils/PerfTrace.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/PlatformPaths.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <mutex>
#include <optional>

EditorController::EditorController(bool enableAudioDevice)
{
  project = std::make_unique<Project>();
  if (enableAudioDevice)
    audioEngine = std::make_unique<AudioEngine>();

  vocoder = std::make_unique<Vocoder>();
  incrementalSynth = std::make_unique<IncrementalSynthesizer>();
  playbackController = std::make_unique<PlaybackController>();

  fcpeModelPath = PlatformPaths::getModelFile("fcpe.onnx");
  melFilterbankPath = PlatformPaths::getModelFile("mel_filterbank.bin");
  centTablePath = PlatformPaths::getModelFile("cent_table.bin");
  rmvpeModelPath = PlatformPaths::getModelFile("rmvpe.onnx");
  gameModelDir = PlatformPaths::getModelSubDir(
      "GAME", {"encoder.onnx", "segmenter.onnx", "estimator.onnx",
               "bd2dur.onnx", "config.json"});

  incrementalSynth->setVocoder(vocoder.get());
  incrementalSynth->setSynthesisEngine(synthesisEngineType);
  if (audioEngine)
    playbackController->setAudioEngine(audioEngine.get());
}

void EditorController::requestShutdown()
{
  shuttingDown.store(true);
  cancelLoadingFlag.store(true);
  hostAnalysisJobId.fetch_add(1);
  if (incrementalSynth)
    incrementalSynth->cancel();
  if (vocoder)
    vocoder->requestShutdown();
}

EditorController::~EditorController()
{
  aliveToken->store(false);
  requestShutdown();
  if (vocoderLoadThread.joinable())
    vocoderLoadThread.join();
  if (modelReloadThread.joinable())
    modelReloadThread.join();
  if (analysisPool)
    analysisPool->removeAllJobs(true, -1);
}

juce::ThreadPool &EditorController::getAnalysisPool()
{
  if (!analysisPool)
    analysisPool = std::make_unique<juce::ThreadPool>(1);
  return *analysisPool;
}

void EditorController::setProject(std::unique_ptr<Project> newProject)
{
  incrementalSynth->waitForProjectRelease();
  afterVocoderLoad = nullptr;
  pendingRenderRetry = nullptr;
  ++projectRevision;
  projectAnalysisPending = false;
  project = std::move(newProject);
}

std::unique_ptr<Project> EditorController::takeProject()
{
  incrementalSynth->waitForProjectRelease();
  afterVocoderLoad = nullptr;
  pendingRenderRetry = nullptr;
  ++projectRevision;
  projectAnalysisPending = false;
  return std::move(project);
}

GPUProvider EditorController::getProviderFromDevice(
    const juce::String &deviceName) const
{
  if (deviceName == "CUDA")
    return GPUProvider::CUDA;
  if (deviceName == "DirectML")
    return GPUProvider::DirectML;
  if (deviceName == "CoreML")
    return GPUProvider::CoreML;
  if (deviceName.isNotEmpty() && deviceName != "CPU")
    LOG("Unsupported pitch detector device: " + deviceName + ", using CPU");
  return GPUProvider::CPU;
}

void EditorController::setDeviceConfig(const juce::String &deviceName,
                                       int gpuDeviceId)
{
  const std::lock_guard<std::mutex> lock(deviceMutex);
  if (device == deviceName && deviceId == gpuDeviceId)
    return;
  device = deviceName;
  deviceId = gpuDeviceId;
  std::atomic_store(&fcpePitchDetector, decltype(fcpePitchDetector){});
  std::atomic_store(&rmvpePitchDetector, decltype(rmvpePitchDetector){});
  std::atomic_store(&gameDetector, decltype(gameDetector){});
}

std::pair<juce::String, int> EditorController::getDeviceConfig() const
{
  const std::lock_guard<std::mutex> lock(deviceMutex);
  return {device, std::max(0, deviceId)};
}

template <typename Detector>
std::shared_ptr<EditorController::SharedDetector<Detector>>
EditorController::getSharedDetector(const juce::File &path,
                                    GPUProvider provider, int deviceId,
                                    const std::function<bool(Detector &, GPUProvider, int)> &load)
{
  using Entry = std::pair<juce::String, std::weak_ptr<SharedDetector<Detector>>>;
  static std::mutex cacheMutex;
  static std::vector<Entry> cache;
  const auto key = path.getFullPathName() + "|" +
                   juce::String(static_cast<int>(provider)) + "|" +
                   juce::String(deviceId);
  const std::lock_guard<std::mutex> lock(cacheMutex);
  cache.erase(std::remove_if(cache.begin(), cache.end(),
                             [](const Entry &entry) { return entry.second.expired(); }),
              cache.end());
  for (const auto &entry : cache)
    if (entry.first == key)
      if (auto model = entry.second.lock())
        return model;

  auto detector = std::make_shared<SharedDetector<Detector>>();
  std::unique_lock<std::mutex> directMLLock(getDirectMLModelLoadMutex(), std::defer_lock);
  if (provider == GPUProvider::DirectML)
    directMLLock.lock();
  if (!load(detector->model, provider, deviceId))
    return {};
  cache.emplace_back(key, detector);
  return detector;
}

void EditorController::reloadInferenceModels(bool async)
{
  if (shuttingDown.load())
    return;

  auto reload = [this] {
    const auto config = getDeviceConfig();
    const auto provider = getProviderFromDevice(config.first);
    const auto type = pitchDetectorType.load();
    auto fcpe = std::atomic_load(&fcpePitchDetector);
    auto rmvpe = std::atomic_load(&rmvpePitchDetector);
    auto game = std::atomic_load(&gameDetector);
    if (type == PitchDetectorType::FCPE && !fcpe && fcpeModelPath.existsAsFile())
      fcpe = getSharedDetector<FCPEPitchDetector>(
          fcpeModelPath, provider, config.second,
          [this](auto &model, GPUProvider runProvider, int id) {
            return model.loadModel(fcpeModelPath, melFilterbankPath,
                                   centTablePath, runProvider, id);
          });
    if (type == PitchDetectorType::RMVPE && !rmvpe && rmvpeModelPath.existsAsFile())
      rmvpe = getSharedDetector<RMVPEPitchDetector>(
          rmvpeModelPath, provider, config.second,
          [this](auto &model, GPUProvider runProvider, int id) {
            return model.loadModel(rmvpeModelPath, runProvider, id);
          });
    if (!game && gameModelDir.isDirectory() && !shuttingDown.load())
      game = getSharedDetector<GAMEDetector>(
          gameModelDir, provider, config.second,
          [this](auto &model, GPUProvider runProvider, int id) {
            return model.loadModels(gameModelDir, runProvider, id);
          });

    const std::lock_guard<std::mutex> lock(deviceMutex);
    if (device != config.first || std::max(0, deviceId) != config.second)
      return;
    if (type == PitchDetectorType::FCPE && fcpe)
      std::atomic_store(&fcpePitchDetector, std::move(fcpe));
    if (type == PitchDetectorType::RMVPE && rmvpe)
      std::atomic_store(&rmvpePitchDetector, std::move(rmvpe));
    if (game)
      std::atomic_store(&gameDetector, std::move(game));
  };

  if (!async)
  {
    reload();
    return;
  }

  if (isReloadingModels.exchange(true))
    return;
  if (modelReloadThread.joinable())
    modelReloadThread.join();
  modelReloadThread = std::thread([this, reload] {
    reload();
    isReloadingModels = false;
  });
}

bool EditorController::isInferenceBusy() const
{
  if (incrementalSynth && incrementalSynth->isSynthesizing())
    return true;
  if (isReloadingModels.load())
    return true;
  return false;
}

bool EditorController::isSelectedPitchDetectorLoaded() const
{
  if (pitchDetectorType == PitchDetectorType::FCPE)
    return std::atomic_load(&fcpePitchDetector) != nullptr;
  if (pitchDetectorType == PitchDetectorType::RMVPE)
    return std::atomic_load(&rmvpePitchDetector) != nullptr;
  return false;
}

void EditorController::requestCancelLoading()
{
  cancelLoadingFlag = true;
}

void EditorController::loadAudioFileAsync(
    const juce::File &file,
    const ProgressCallback &onProgress,
    const LoadCompleteCallback &onComplete,
    const CancelCallback &onCancelled)
{
  if (isLoadingAudio.load())
    return;

  cancelLoadingFlag = false;
  isLoadingAudio = true;

  const auto revision = projectRevision.load();
  getAnalysisPool().addJob([this, file, onProgress, onComplete, onCancelled, revision]()
                             {
    auto updateProgress = [&](double p, const juce::String &msg) {
      if (onProgress)
        onProgress(p, msg);
    };

    updateProgress(0.04, TR("progress.loading_audio"));

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(
        formatManager.createReaderFor(file));
    if (reader == nullptr || cancelLoadingFlag.load()) {
      isLoadingAudio = false;
      if (onCancelled)
        juce::MessageManager::callAsync(onCancelled);
      return;
    }

    const int numSamples = static_cast<int>(reader->lengthInSamples);
    const int srcSampleRate = static_cast<int>(reader->sampleRate);

    juce::AudioBuffer<float> buffer(1, numSamples);

    updateProgress(0.08, TR("progress.reading_audio"));
    if (reader->numChannels == 1) {
      reader->read(&buffer, 0, numSamples, 0, true, false);
    } else {
      juce::AudioBuffer<float> stereoBuffer(2, numSamples);
      reader->read(&stereoBuffer, 0, numSamples, 0, true, true);

      const float *left = stereoBuffer.getReadPointer(0);
      const float *right = stereoBuffer.getReadPointer(1);
      float *mono = buffer.getWritePointer(0);

      for (int i = 0; i < numSamples; ++i)
        mono[i] = (left[i] + right[i]) * 0.5f;
    }

    if (cancelLoadingFlag.load()) {
      isLoadingAudio = false;
      if (onCancelled)
        juce::MessageManager::callAsync(onCancelled);
      return;
    }

    if (srcSampleRate != SAMPLE_RATE) {
      updateProgress(0.14, TR("progress.resampling"));
      const double ratio = static_cast<double>(srcSampleRate) / SAMPLE_RATE;
      const int newNumSamples = static_cast<int>(numSamples / ratio);

      juce::AudioBuffer<float> resampledBuffer(1, newNumSamples);
      const float *src = buffer.getReadPointer(0);
      float *dst = resampledBuffer.getWritePointer(0);

      for (int i = 0; i < newNumSamples; ++i) {
        const double srcPos = i * ratio;
        const int srcIndex = static_cast<int>(srcPos);
        const double frac = srcPos - srcIndex;

        if (srcIndex + 1 < numSamples)
          dst[i] = static_cast<float>(src[srcIndex] * (1.0 - frac) +
                                      src[srcIndex + 1] * frac);
        else
          dst[i] = src[srcIndex];
      }

      buffer = std::move(resampledBuffer);
    }

    updateProgress(0.15, TR("progress.preparing_project"));
    auto newProject = std::make_unique<Project>();
    newProject->setFilePath(file);
    newProject->setAudioSha256(SHA256Utils::fileSHA256(file));
    auto &audioData = newProject->getAudioData();
    audioData.waveform = std::move(buffer);
    audioData.sampleRate = SAMPLE_RATE;

    if (cancelLoadingFlag.load()) {
      isLoadingAudio = false;
      if (onCancelled)
        juce::MessageManager::callAsync(onCancelled);
      return;
    }

    updateProgress(0.17, TR("progress.analyzing_audio"));
    analyzeAudio(*newProject, updateProgress);

    if (cancelLoadingFlag.load()) {
      isLoadingAudio = false;
      if (onCancelled)
        juce::MessageManager::callAsync(onCancelled);
      return;
    }

    updateProgress(0.95, TR("progress.finalizing"));

    // Store pristine original waveform in AudioData for blend-based synthesis
    audioData.originalWaveform.makeCopyOf(audioData.waveform);

    juce::AudioBuffer<float> originalWaveform;
    originalWaveform.makeCopyOf(audioData.waveform);

    juce::MessageManager::callAsync(
        [this, project = std::move(newProject),
         original = std::move(originalWaveform), onComplete, revision,
         alive = aliveToken]() mutable {
          if (!alive->load() || shuttingDown.load())
            return;
          isLoadingAudio = false;
          if (projectRevision != revision || cancelLoadingFlag.load())
            return;
          setProject(std::move(project));
          if (onComplete)
            onComplete(original);
        }); });
}

void EditorController::setHostAudioAsync(
    const juce::AudioBuffer<float> &buffer,
    double sampleRate,
    const ProgressCallback &onProgress,
    const HostAnalysisCompleteCallback &onComplete)
{
  juce::AudioBuffer<float> ownedBuffer;
  ownedBuffer.makeCopyOf(buffer);
  setHostAudioAsync(std::move(ownedBuffer), sampleRate, onProgress, onComplete);
}

void EditorController::setHostAudioAsync(
    juce::AudioBuffer<float> &&buffer,
    double sampleRate,
    const ProgressCallback &onProgress,
    const HostAnalysisCompleteCallback &onComplete,
    const HostAnalysisResultCallback &onResult)
{
  isLoadingAudio = true;
  cancelLoadingFlag.store(true);
  const auto jobId = hostAnalysisJobId.fetch_add(1) + 1;
  auto &pool = getAnalysisPool();
  pool.removeAllJobs(false, 0);
  projectAnalysisPending = false;
  // With a result callback the open project stays, and so does its render.
  if (!onResult)
    ++projectRevision;
  cancelLoadingFlag.store(false);

  pool.addJob([this, buffer = std::move(buffer), sampleRate,
                              onProgress, onComplete, onResult, jobId]() mutable
                             {
    const auto cancelled = [this, jobId] {
      return cancelLoadingFlag.load() || hostAnalysisJobId.load() != jobId;
    };
    const BackgroundWorkLimiter::Slot slot(BackgroundWorkLimiter::system(),
                                           cancelled);
    if (!slot)
    {
      if (hostAnalysisJobId.load() == jobId)
        isLoadingAudio = false;
      return;
    }

    juce::AudioBuffer<float> resampledBuffer;
    const double inputSampleRate = sampleRate;
    if (inputSampleRate > 0.0 &&
        std::abs(inputSampleRate - static_cast<double>(SAMPLE_RATE)) > 1e-6) {
      resampledBuffer = AudioResampler::resample(
          buffer, inputSampleRate, static_cast<double>(SAMPLE_RATE));
    }

    const bool wasResampled = resampledBuffer.getNumSamples() > 0;
    const double storedSampleRate = wasResampled ? SAMPLE_RATE : inputSampleRate;
    auto projectCopy = std::make_unique<Project>();
    projectCopy->getAudioData().waveform = wasResampled ? std::move(resampledBuffer)
                                                       : std::move(buffer);
    projectCopy->getAudioData().sampleRate = static_cast<int>(storedSampleRate);
    if (wasResampled)
      buffer = {};

    using Clock = std::chrono::steady_clock;
    auto lastUpdate = Clock::time_point{};
    juce::String lastMessage;
    auto updateProgress = [&](double p, const juce::String &msg) {
      if (!onProgress || cancelled())
        return;
      const auto now = Clock::now();
      if (p < 1.0 && msg == lastMessage &&
          now - lastUpdate < std::chrono::milliseconds(50))
        return;
      lastUpdate = now;
      lastMessage = msg;
      onProgress(p, msg);
    };

    bool analysisSucceeded = false;
    analyzeAudio(*projectCopy, updateProgress,
                 [&] { analysisSucceeded = true; }, cancelled);

    if (cancelled())
    {
      if (hostAnalysisJobId.load() == jobId)
        isLoadingAudio = false;
      return;
    }

    if (onResult && !analysisSucceeded)
      projectCopy.reset();

    // Store pristine original waveform in AudioData for blend-based synthesis.
    if (projectCopy)
      projectCopy->getAudioData().originalWaveform.makeCopyOf(projectCopy->getAudioData().waveform);

    juce::MessageManager::callAsync(
        [this, project = std::move(projectCopy),
         onComplete, onResult, jobId,
         alive = aliveToken]() mutable {
          if (!alive->load() || hostAnalysisJobId.load() != jobId)
            return;
          isLoadingAudio = false;
          if (cancelLoadingFlag.load())
            return;
          if (onResult) {
            // The caller owns the commit decision. A cancelled re-record must
            // never replace the project that the open editor is using.
            onResult(std::move(project));
            return;
          }
          setProject(std::move(project));
          if (onComplete)
            onComplete();
        }); });
}

void EditorController::preloadVocoderAsync()
{
  if (!vocoder || vocoder->isLoaded() || vocoderLoadFailed ||
      preferredSynthesisEngine() != SynthesisEngineType::Vocoder || vocoderLoading.exchange(true))
    return;
  if (vocoderLoadThread.joinable())
    vocoderLoadThread.join(); // an earlier load, long finished
  const auto modelPath = PlatformPaths::getVocoderModelFile();
  vocoderLoadThread = std::thread([this, modelPath, alive = aliveToken] {
    const bool ok = modelPath.exists() && !shuttingDown.load() && vocoder->loadModel(modelPath);
    juce::MessageManager::callAsync([this, ok, alive] {
      if (!alive->load())
        return;
      vocoderLoading.store(false);
      vocoderLoadFailed = !ok;
      if (auto next = std::exchange(afterVocoderLoad, nullptr))
        next();
    });
  });
}

void EditorController::deferIncrementalRender(std::atomic<bool> &pendingRerun)
{
  pendingRenderRetry = nullptr;
  afterVocoderLoad = nullptr;
  pendingRerun.store(false);
  if (incrementalSynth && incrementalSynth->isSynthesizing())
    incrementalSynth->cancel();
}

void EditorController::resynthesizeIncrementalAsync(
    Project &project,
    const std::function<void(const juce::String &)> &onProgress,
    const std::function<void(bool)> &onComplete,
    std::atomic<bool> &pendingRerun,
    bool isPluginMode,
    const std::function<bool()> &restoreBeforeRender,
    std::shared_ptr<PitchDrawSplices> preview)
{
  // A delayed render can outlive the gesture (apply/cancel clears the UI).
  if (!preview)
    preview = project.pitchDrawSplices.lock();
  const auto renderIsCurrent = [this, alive = aliveToken,
                                revision = projectRevision.load()] {
    return alive->load() && projectRevision.load() == revision;
  };
  auto *synth = incrementalSynth.get();
  if (!synth || !vocoder)
  {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (synth->isSynthesizing())
  {
    // Several edits can land while one job is cancelling. Retrying with
    // the cancelled job's completion would publish the wrong note revision.
    pendingRenderRetry = [this, projectPtr = &project, onProgress, onComplete,
                          pending = &pendingRerun, renderIsCurrent, isPluginMode, restoreBeforeRender, preview] {
      if (renderIsCurrent())
        resynthesizeIncrementalAsync(*projectPtr, onProgress, onComplete, *pending, isPluginMode,
                                     restoreBeforeRender, preview);
    };
    pendingRerun.store(true);
    synth->cancel();
    return;
  }
  pendingRenderRetry = nullptr;
  afterVocoderLoad = nullptr;
  pendingRerun.store(false);
  // A quick Undo can arrive before a previous preview has released the
  // waveform. Restore only now, including on the cancellation retry path.
  if (restoreBeforeRender && restoreBeforeRender())
  {
    if (onComplete)
      onComplete(true);
    return;
  }

  auto &audioData = project.getAudioData();
  if (audioData.melSpectrogram.empty() || audioData.f0.empty())
  {
    if (onComplete)
      onComplete(false);
    return;
  }
  // Every render follows the one engine choice of the process.
  synthesisEngineType = preferredSynthesisEngine();
  // Classic (PSOLA) needs no model: it renders whether or not one loaded.
  if (synthesisEngineType == SynthesisEngineType::Vocoder && !vocoder->isLoaded())
  {
    if (vocoderLoadFailed || !PlatformPaths::getVocoderModelFile().exists())
    {
      if (onComplete)
        onComplete(false);
      return;
    }
    if (onProgress)
      onProgress(TR("progress.loading_vocoder"));
    // Loaded in the background; this render runs once it is (the latest
    // request wins, as a rerun would).
    afterVocoderLoad = [this, projectPtr = &project, onProgress, onComplete, renderIsCurrent,
                        pending = &pendingRerun, isPluginMode, restoreBeforeRender, preview] {
      if (renderIsCurrent())
        resynthesizeIncrementalAsync(*projectPtr, onProgress, onComplete, *pending, isPluginMode,
                                     restoreBeforeRender, preview);
    };
    preloadVocoderAsync();
    return;
  }

  if (!project.hasDirtyNotes() && !project.hasF0DirtyRange())
  {
    if (onComplete)
      onComplete(false);
    return;
  }

  auto [dirtyStart, dirtyEnd] = project.getDirtyFrameRange();
  if (dirtyStart < 0 || dirtyEnd < 0)
  {
    if (onComplete)
      onComplete(false);
    return;
  }

  synth->setProject(&project);
  synth->setVocoder(vocoder.get());
  synth->setSynthesisEngine(synthesisEngineType);

  if (onProgress)
    onProgress(TR("progress.synthesizing"));

  AudioEngine *audioEnginePtr = nullptr;
  if (!isPluginMode && audioEngine)
    audioEnginePtr = audioEngine.get();

  synth->synthesizeRegion(
      [onProgress](const juce::String &message)
      {
        if (onProgress)
          onProgress(message);
      },
      [this, projectPtr = &project, pending = &pendingRerun, onComplete,
       renderIsCurrent, audioEnginePtr, isPluginMode](bool success)
      {
        if (!renderIsCurrent())
          return;
        // IncrementalSynthesizer has released the job on the message thread.
        // Start the latest request here so a queued retry cannot race a new edit.
        if (pending->exchange(false))
          if (auto retry = std::exchange(pendingRenderRetry, nullptr))
          {
            retry();
            return;
          }
        if (!success)
        {
          if (onComplete)
            onComplete(false);
          return;
        }

        if (audioEnginePtr && !isPluginMode)
        {
          auto &audioData = projectPtr->getAudioData();
          try
          {
            audioEnginePtr->loadWaveform(audioData.waveform,
                                         audioData.sampleRate, true);
          }
          catch (...)
          {
          }
        }

        if (onComplete)
          onComplete(true);
      }, std::move(preview));
}

void EditorController::analyzeAudio(
    Project &targetProject,
    const std::function<void(double, const juce::String &)> &onProgress,
    std::function<void()> onComplete, const std::function<bool()> &cancelled)
{
  const auto shouldStop = [&] {
    return shuttingDown.load() || (cancelled && cancelled());
  };
  if (shouldStop())
    return;

  auto &audioData = targetProject.getAudioData();
  if (audioData.waveform.getNumSamples() == 0)
    return;

  auto showMissingModelAndAbort = [](const juce::String &modelName,
                                     const juce::File &path)
  {
    juce::MessageManager::callAsync([modelName, path]()
                                    { juce::AlertWindow::showMessageBoxAsync(
                                          juce::AlertWindow::WarningIcon, TR("error.missing_model"),
                                          modelName + " " + TR("error.model_not_found_at") + "\n" +
                                              path.getFullPathName() + "\n\n" +
                                              TR("error.install_models")); });
  };
  auto showModelLoadFailedAndAbort = [](const juce::String &modelName,
                                        const juce::File &path)
  {
    juce::MessageManager::callAsync([modelName, path]()
                                    { juce::AlertWindow::showMessageBoxAsync(
                                          juce::AlertWindow::WarningIcon, TR("error.model_load_failed"),
                                          modelName + " " + TR("error.model_exists_but_failed") + "\n" +
                                              path.getFullPathName() + "\n\n" +
                                              TR("error.check_device_settings")); });
  };

  // The same source channel drives mel, pitch, VAD and note segmentation.
  const float *samples = audioData.waveform.getReadPointer(selectAnalysisChannel(audioData.waveform));
  int numSamples = audioData.waveform.getNumSamples();

  onProgress(0.175, TR("progress.mel_spectrogram"));
  MelSpectrogram melComputer(audioData.sampleRate, N_FFT, HOP_SIZE, NUM_MELS,
                             FMIN, FMAX);
  bool digitalSilence = true;
  for (int channel = 0;
       channel < audioData.waveform.getNumChannels() && digitalSilence;
       ++channel) {
    const auto *start = audioData.waveform.getReadPointer(channel);
    digitalSilence = std::all_of(start, start + numSamples,
                                 [](float value) { return value == 0.0f; });
  }
  if (shouldStop())
    return;

  audioData.digitalSilence = digitalSilence;
  if (digitalSilence) {
    // Preserve a full analysis frame grid for recapture, project restore and
    // switching engines. A zero waveform has no pitch or note events.
    const size_t frames = static_cast<size_t>(numSamples / HOP_SIZE) + 1;
    audioData.melSpectrogram.assign(frames, melComputer.compute(samples, 1).front());
    audioData.rawF0.assign(frames, 0.0f);
    audioData.cleanedF0 = audioData.rawF0;
    audioData.voicedMask.assign(frames, false);
    audioData.vadMask.assign(frames, false);
    audioData.denseF0 = PitchCurveProcessor::interpolateWithUvMask(
        audioData.cleanedF0, audioData.voicedMask);
    audioData.f0 = audioData.denseF0;
    audioData.basePitch.clear();
    audioData.alignFeatures.clear();
    audioData.segmentChunkRanges.assign(1, {0, static_cast<int>(frames)});
    audioData.segmentDebugChunks.clear();
    targetProject.getNotes().clear();
    PitchCurveProcessor::rebuildCurvesFromSource(targetProject, audioData.f0);
    if (PerfTrace::file())
      PerfTrace::mark("silent track analysis: " + juce::String(numSamples) + " samples");
    onProgress(1.0, TR("progress.detecting_notes"));
    if (onComplete)
      onComplete();
    return;
  }

  audioData.melSpectrogram = melComputer.compute(samples, numSamples);

  if (shouldStop())
    return;

  int targetFrames = static_cast<int>(audioData.melSpectrogram.size());

  onProgress(0.275, "Extracting pitch (F0)...");

  if (!isSelectedPitchDetectorLoaded() || !std::atomic_load(&gameDetector))
    reloadInferenceModels(false);
  if (shouldStop())
    return;
  const auto type = pitchDetectorType.load();
  const auto fcpe = std::atomic_load(&fcpePitchDetector);
  const auto rmvpe = std::atomic_load(&rmvpePitchDetector);
  auto extractPitch = [&](const auto &detector, juce::String &error) {
    const std::lock_guard<std::mutex> lock(detector->runMutex);
    auto f0 = detector->model.extractF0(samples, numSamples, audioData.sampleRate);
    error = detector->model.getLastError();
    return f0;
  };

  if (type == PitchDetectorType::RMVPE)
  {
    if (!rmvpeModelPath.existsAsFile())
    {
      showMissingModelAndAbort("rmvpe.onnx", rmvpeModelPath);
      return;
    }
    if (!rmvpe)
    {
      showModelLoadFailedAndAbort("rmvpe.onnx", rmvpeModelPath);
      return;
    }
  }
  else if (type == PitchDetectorType::FCPE)
  {
    if (!fcpeModelPath.existsAsFile())
    {
      showMissingModelAndAbort("fcpe.onnx", fcpeModelPath);
      return;
    }
    if (!fcpe)
    {
      showModelLoadFailedAndAbort("fcpe.onnx", fcpeModelPath);
      return;
    }
    if (!melFilterbankPath.existsAsFile())
    {
      showMissingModelAndAbort("mel_filterbank.bin", melFilterbankPath);
      return;
    }
    if (!centTablePath.existsAsFile())
    {
      showMissingModelAndAbort("cent_table.bin", centTablePath);
      return;
    }
  }

  std::vector<float> extractedF0;
  juce::String pitchInferenceError;
  if (type == PitchDetectorType::RMVPE)
    extractedF0 = extractPitch(rmvpe, pitchInferenceError);
  else if (type == PitchDetectorType::FCPE)
    extractedF0 = extractPitch(fcpe, pitchInferenceError);

  if (shouldStop())
    return;

  // A DirectML session can be created successfully even when its adapter or
  // driver later rejects a graph during Run(). Retry with a fresh CPU session
  // so systems without a usable GPU do not fail with a misleading model-file
  // error. Keep the successful CPU detector for subsequent analyses.
  if (extractedF0.empty() &&
      getProviderFromDevice(getDeviceConfig().first) == GPUProvider::DirectML)
  {
    const auto detectorName =
        juce::String(pitchDetectorTypeToString(type));
    LOG(detectorName + " DirectML inference failed: " +
        (pitchInferenceError.isNotEmpty() ? pitchInferenceError
                                           : "unknown error") +
        "; retrying with CPU");

    juce::String cpuRetryError;
    std::shared_ptr<SharedDetector<RMVPEPitchDetector>> cpuRmvpe;
    std::shared_ptr<SharedDetector<FCPEPitchDetector>> cpuFcpe;
    if (type == PitchDetectorType::RMVPE)
    {
      cpuRmvpe = getSharedDetector<RMVPEPitchDetector>(
          rmvpeModelPath, GPUProvider::CPU, 0,
          [this](auto &model, GPUProvider provider, int id) {
            return model.loadModel(rmvpeModelPath, provider, id);
          });
      if (cpuRmvpe)
        extractedF0 = extractPitch(cpuRmvpe, cpuRetryError);
    }
    else if (type == PitchDetectorType::FCPE)
    {
      cpuFcpe = getSharedDetector<FCPEPitchDetector>(
          fcpeModelPath, GPUProvider::CPU, 0,
          [this](auto &model, GPUProvider provider, int id) {
            return model.loadModel(fcpeModelPath, melFilterbankPath,
                                   centTablePath, provider, id);
          });
      if (cpuFcpe)
        extractedF0 = extractPitch(cpuFcpe, cpuRetryError);
    }

    if (!extractedF0.empty())
    {
      LOG(detectorName +
          " CPU retry succeeded; using CPU for subsequent inference");
      auto previousGame = std::atomic_load(&gameDetector);
      setDeviceConfig("CPU", 0);
      if (cpuRmvpe)
        std::atomic_store(&rmvpePitchDetector, std::move(cpuRmvpe));
      if (cpuFcpe)
        std::atomic_store(&fcpePitchDetector, std::move(cpuFcpe));
      reloadInferenceModels(false);
      if (!std::atomic_load(&gameDetector))
        std::atomic_store(&gameDetector, std::move(previousGame));
      if (vocoder)
      {
        vocoder->setExecutionDevice("CPU");
        vocoder->setExecutionDeviceId(0);
        if (vocoder->isLoaded() && !vocoder->reloadModel())
          LOG("Vocoder failed to reload after DirectML-to-CPU fallback");
      }

      // Move the synthesis engine at the same moment. On the CPU provider a
      // vocoder render costs orders of magnitude more than PSOLA, which runs
      // no model and no FFT at all, so leaving the engine behind just makes
      // the user's next edit the slow one. Only reached through the DirectML
      // fallback, which exists on Windows alone - the Core ML path never gets
      // here and keeps the vocoder.
      if (synthesisEngineType == SynthesisEngineType::Vocoder)
      {
        setSynthesisEngineType(SynthesisEngineType::Psola);
        LOG("Synthesis engine switched to PSOLA for CPU inference");
      }

    }
    else
    {
      LOG(detectorName + " CPU retry failed: " +
          (cpuRetryError.isNotEmpty() ? cpuRetryError : "unknown error"));
      if (cpuRetryError.isNotEmpty())
        pitchInferenceError +=
            "\n\n" + TR("error.cpu_retry_failed") + "\n" + cpuRetryError;
    }
  }

  if (shouldStop())
    return;

  if (extractedF0.empty() || targetFrames <= 0)
  {
    const auto detail = pitchInferenceError.isNotEmpty()
                            ? "\n\n" + TR("error.details") + "\n" +
                                  pitchInferenceError.substring(0, 1000)
                            : juce::String();
    juce::MessageManager::callAsync([detail]()
                                    { juce::AlertWindow::showMessageBoxAsync(
                                          juce::AlertWindow::WarningIcon, TR("error.inference_failed"),
                                          TR("error.f0_extraction_failed") + detail); });
    return;
  }

  {
    audioData.rawF0.assign(static_cast<size_t>(targetFrames), 0.0f);
    audioData.voicedMask.assign(static_cast<size_t>(targetFrames), false);

    const double neuralFrameTime = 160.0 / 16000.0;
    const double vocoderFrameTime =
        static_cast<double>(HOP_SIZE) /
        static_cast<double>(std::max(1, audioData.sampleRate));
    const int sourceFrameCount = static_cast<int>(extractedF0.size());

    for (int i = 0; i < targetFrames; ++i)
    {
      const double vocoderTime = i * vocoderFrameTime;
      const double neuralFramePos = vocoderTime / neuralFrameTime;
      const int leftIdx = std::clamp(static_cast<int>(std::floor(neuralFramePos)),
                                     0, sourceFrameCount - 1);
      const int rightIdx = std::min(leftIdx + 1, sourceFrameCount - 1);
      const int nearestIdx = std::clamp(
          static_cast<int>(std::llround(neuralFramePos)), 0,
          sourceFrameCount - 1);
      const double frac =
          std::clamp(neuralFramePos - std::floor(neuralFramePos), 0.0, 1.0);

      // Resample the detector's U/V decision independently from pitch. This
      // prevents a nearby positive F0 from turning an originally unvoiced
      // target frame into a voiced one.
      const bool isVoiced = extractedF0[static_cast<size_t>(nearestIdx)] > 0.0f;
      audioData.voicedMask[static_cast<size_t>(i)] = isVoiced;
      if (!isVoiced)
        continue;

      const float leftF0 = extractedF0[static_cast<size_t>(leftIdx)];
      const float rightF0 = extractedF0[static_cast<size_t>(rightIdx)];
      if (leftF0 > 0.0f && rightF0 > 0.0f && leftIdx != rightIdx)
      {
        const float logF0 = static_cast<float>(
            std::log(leftF0) * (1.0 - frac) + std::log(rightF0) * frac);
        audioData.rawF0[static_cast<size_t>(i)] = std::exp(logF0);
      }
      else
      {
        audioData.rawF0[static_cast<size_t>(i)] =
            extractedF0[static_cast<size_t>(nearestIdx)];
      }
    }

    // Compute energy-based VAD mask (captures consonants)
    {
      constexpr float kVadThreshold = 0.008f;
      const float *vadSamples = samples;
      const int vadNumSamples = audioData.waveform.getNumSamples();
      const int vadNumFrames = static_cast<int>(audioData.rawF0.size());
      audioData.vadMask.resize(vadNumFrames);
      for (int vi = 0; vi < vadNumFrames; ++vi)
      {
        int ss = vi * HOP_SIZE;
        int se = std::min(ss + HOP_SIZE, vadNumSamples);
        if (ss >= vadNumSamples)
        {
          audioData.vadMask[vi] = false;
          continue;
        }
        float sumSq = 0.0f;
        for (int vj = ss; vj < se; ++vj)
          sumSq += vadSamples[vj] * vadSamples[vj];
        float rms = std::sqrt(sumSq / static_cast<float>(se - ss));
        audioData.vadMask[vi] = rms > kVadThreshold;
      }
    }

    onProgress(0.325, TR("progress.preparing_pitch"));
    audioData.cleanedF0 =
        F0Smoother::removeOutliers(audioData.rawF0, 1.5f);
    audioData.denseF0 = PitchCurveProcessor::interpolateWithUvMask(
        audioData.cleanedF0, audioData.voicedMask);
    audioData.f0 = audioData.denseF0;
  }

  if (shouldStop())
    return;

  onProgress(0.50, TR("progress.detecting_notes"));
  segmentIntoNotes(targetProject, nullptr, [&](double progress)
                   { onProgress(0.50 + juce::jlimit(0.0, 1.0, progress) * 0.50,
                                TR("progress.detecting_notes")); }, false);

  if (shouldStop())
    return;

  PitchCurveProcessor::rebuildCurvesFromSource(targetProject, audioData.f0);
  ScaleUtils::detectAndApplyScale(targetProject);

  if (onComplete)
    onComplete();
}

void EditorController::analyzeAudioAsync(
    const std::function<void(Project &)> &onProjectReady,
    const std::function<void()> &onProjectChanged)
{
  if (!project || projectAnalysisPending || isLoadingAudio || shuttingDown)
    return;

  const auto revision = projectRevision.load();
  auto projectCopy = std::make_shared<Project>(*project);
  projectAnalysisPending = true;
  getAnalysisPool().addJob([this, projectCopy, revision, onProjectReady, onProjectChanged]() {
    bool succeeded = false;
    analyzeAudio(*projectCopy, [](double, const juce::String &) {},
                 [&] { succeeded = true; });
    if (shuttingDown.load())
      return;
    juce::MessageManager::callAsync([this, alive = aliveToken, projectCopy, revision,
                                    succeeded, onProjectReady, onProjectChanged]() {
      if (!alive->load() || shuttingDown.load())
        return;
      if (projectRevision != revision || !project)
        return;
      projectAnalysisPending = false;
      if (!succeeded)
        return;

      project->getAudioData().melSpectrogram =
          projectCopy->getAudioData().melSpectrogram;
      project->getAudioData().rawF0 = projectCopy->getAudioData().rawF0;
      project->getAudioData().cleanedF0 =
          projectCopy->getAudioData().cleanedF0;
      project->getAudioData().denseF0 = projectCopy->getAudioData().denseF0;
      project->getAudioData().f0 = projectCopy->getAudioData().f0;
      project->getAudioData().voicedMask =
          projectCopy->getAudioData().voicedMask;
      project->getAudioData().vadMask =
          projectCopy->getAudioData().vadMask;
      project->getAudioData().originalWaveform.makeCopyOf(
          projectCopy->getAudioData().originalWaveform);
      project->getAudioData().basePitch =
          projectCopy->getAudioData().basePitch;
      project->getAudioData().deltaPitch =
          projectCopy->getAudioData().deltaPitch;
      if (onProjectReady)
        onProjectReady(*project);
      if (onProjectChanged)
        onProjectChanged();
    }); });
}

void EditorController::segmentIntoNotesAsync(
    const std::function<void(Project &)> &onProjectReady,
    const std::function<void()> &onNotesChanged)
{
  if (!project || projectAnalysisPending || isLoadingAudio || shuttingDown)
    return;

  const auto revision = projectRevision.load();
  auto projectCopy = std::make_shared<Project>(*project);
  projectAnalysisPending = true;
  getAnalysisPool().addJob([this, projectCopy, revision, onProjectReady, onNotesChanged]() {
    segmentIntoNotes(*projectCopy);
    if (shuttingDown.load())
      return;
    juce::MessageManager::callAsync([this, alive = aliveToken, projectCopy, revision,
                                    onProjectReady, onNotesChanged]() {
      if (!alive->load() || shuttingDown.load())
        return;
      if (projectRevision != revision || !project)
        return;
      projectAnalysisPending = false;

      project->getNotes() = projectCopy->getNotes();

      if (onProjectReady)
        onProjectReady(*project);
      if (onNotesChanged)
        onNotesChanged();
    }); });
}

void EditorController::segmentIntoNotes(Project &targetProject,
                                        std::function<void()> onStreamingUpdate,
                                        std::function<void(double)> onProgress,
                                        bool rebuildPitchCurves)
{
  auto &audioData = targetProject.getAudioData();
  auto &notes = targetProject.getNotes();
  notes.clear();
  audioData.segmentChunkRanges.clear();
  audioData.segmentDebugChunks.clear();

  if (audioData.f0.empty())
    return;

  const auto game = std::atomic_load(&gameDetector);
  if (!game)
  {
    auto searchedPath = gameModelDir.getFullPathName();
    auto bundlePath = PlatformPaths::getModelsDirectory().getChildFile("GAME").getFullPathName();

    juce::String detail = TR("error.game_models_missing") + "\n\n"
                                                            "Searched path: " +
                          searchedPath + "\n"
                                         "Bundle path: " +
                          bundlePath + "\n"
                                       "gameDetector: " +
                          juce::String("unavailable") + "\n"
                                                                            "isLoaded: " +
                          juce::String("false") + "\n"
                                                                                                               "isDirectory: " +
                          juce::String(gameModelDir.isDirectory() ? "true" : "false") + "\n\n"
                                                                                        "Required files: encoder.onnx, segmenter.onnx, estimator.onnx, bd2dur.onnx, config.json\n\n";

    // List which files exist / missing
    for (auto *name : {"encoder.onnx", "segmenter.onnx", "estimator.onnx", "bd2dur.onnx", "config.json"})
    {
      auto f = gameModelDir.getChildFile(name);
      detail += juce::String(name) + ": " + (f.existsAsFile() ? "OK" : "MISSING") + "\n";
    }

    juce::MessageManager::callAsync([detail]()
                                    { juce::AlertWindow::showMessageBoxAsync(
                                          juce::AlertWindow::WarningIcon, TR("error.game_error"), detail); });
    return;
  }

  std::vector<GAMEDetector::ChunkRange> slicerChunks;
  const auto detectGameNotes = [&]()
      -> std::optional<std::vector<GAMEDetector::NoteEvent>> {
    const int numSamples = audioData.waveform.getNumSamples();
    if (numSamples <= 0 || audioData.waveform.getNumChannels() == 0)
      return std::nullopt;

    try {
      const std::lock_guard<std::mutex> lock(game->runMutex);
      auto result = game->model.detectNotesWithProgress(
          audioData.waveform.getReadPointer(selectAnalysisChannel(audioData.waveform)),
          numSamples, GAMEDetector::SAMPLE_RATE, onProgress);
      slicerChunks = game->model.getLastChunkRanges();
      return result;
    } catch (const std::exception &error) {
      LOG("GAME detection failed, using pitch contours: " +
          juce::String(error.what()));
      return std::nullopt;
    }
  };

  if (const auto gameResult = detectGameNotes())
  {
    const auto &gameNotes = *gameResult;
    const int f0Size = static_cast<int>(audioData.f0.size());

    // Build debug chunks from actual GAME slicer chunk ranges
    {
      for (int ci = 0; ci < static_cast<int>(slicerChunks.size()); ++ci)
      {
        const auto &sc = slicerChunks[ci];
        int chunkStartFrame = sc.startSample / GAMEDetector::HOP_SIZE;
        int chunkEndFrame = (sc.endSample + GAMEDetector::HOP_SIZE - 1) / GAMEDetector::HOP_SIZE;
        chunkStartFrame = std::max(0, std::min(chunkStartFrame, f0Size));
        chunkEndFrame = std::max(chunkStartFrame, std::min(chunkEndFrame, f0Size));

        audioData.segmentChunkRanges.emplace_back(chunkStartFrame, chunkEndFrame);

        AudioData::SegmentDebugChunk dbgChunk;
        dbgChunk.chunkIndex = ci;
        dbgChunk.startFrame = chunkStartFrame;
        dbgChunk.endFrame = chunkEndFrame;
        dbgChunk.shortRestThreshold = 0;

        for (const auto &gameNote : gameNotes)
        {
          if (gameNote.startFrame < chunkStartFrame || gameNote.startFrame >= chunkEndFrame)
            continue;
          AudioData::SegmentDebugEvent ev;
          ev.startFrame = gameNote.startFrame;
          ev.endFrame = gameNote.endFrame;
          ev.attachedStartFrame = gameNote.startFrame;
          ev.midiNote = gameNote.midiNote;
          ev.isRest = gameNote.isRest;
          ev.durationSeconds = static_cast<float>(gameNote.endFrame - gameNote.startFrame) *
                               GAMEDetector::HOP_SIZE / static_cast<float>(GAMEDetector::SAMPLE_RATE);
          ev.durationFrames = gameNote.endFrame - gameNote.startFrame;
          dbgChunk.events.push_back(ev);
        }
        audioData.segmentDebugChunks.push_back(std::move(dbgChunk));
      }

      // Fallback: if no chunks (shouldn't happen), use full range
      if (audioData.segmentChunkRanges.empty())
        audioData.segmentChunkRanges.emplace_back(0, f0Size);
    }

    for (const auto &gameNote : gameNotes)
    {
      if (gameNote.isRest)
        continue;

      int f0Start = gameNote.startFrame;
      int f0End = gameNote.endFrame;

      f0Start = std::max(0, std::min(f0Start, f0Size - 1));
      f0End = std::max(f0Start + 1, std::min(f0End, f0Size));

      if (f0End - f0Start < 3)
        continue;

      // GAME supplies the boundaries. Use the measured voiced pitches as
      // the center so estimator/session differences do not move the note.
      std::vector<float> voicedPitch;
      for (int frame = f0Start; frame < f0End &&
           frame < static_cast<int>(audioData.rawF0.size()); ++frame) {
        const auto frequency = audioData.rawF0[static_cast<size_t>(frame)];
        if (std::isfinite(frequency) && frequency > 0.0f)
          voicedPitch.push_back(frequency);
      }
      // Very short GAME events can fall entirely between voiced frames. Use
      // the interpolated contour there before falling back to the classifier.
      if (voicedPitch.size() < 3) {
        voicedPitch.clear();
        for (int frame = f0Start; frame < f0End &&
             frame < static_cast<int>(audioData.f0.size()); ++frame) {
          const auto frequency = audioData.f0[static_cast<size_t>(frame)];
          if (std::isfinite(frequency) && frequency > 0.0f)
            voicedPitch.push_back(frequency);
        }
      }
      float midi = gameNote.midiNote;
      if (!voicedPitch.empty()) {
        const auto middle = voicedPitch.begin() + voicedPitch.size() / 2;
        std::nth_element(voicedPitch.begin(), middle, voicedPitch.end());
        midi = 69.0f + 12.0f * std::log2(*middle / 440.0f);
      }
      Note note(f0Start, f0End, midi);
      std::vector<float> f0Values(audioData.f0.begin() + f0Start,
                                  audioData.f0.begin() + f0End);
      note.setF0Values(std::move(f0Values));
      notes.push_back(note);
    }

    if (onStreamingUpdate)
    {
      juce::MessageManager::callAsync(onStreamingUpdate);
    }

    // VAD + GAME rest-guided boundary refinement:
    // expand note heads/tails into energetic consonant regions so note lengths
    // better cover pre/post-consonants.
    if (!notes.empty() && !audioData.vadMask.empty())
    {
      struct RestRange
      {
        int start = 0;
        int end = 0;
      };
      std::vector<RestRange> rests;
      for (const auto &chunk : audioData.segmentDebugChunks)
      {
        for (const auto &ev : chunk.events)
        {
          if (!ev.isRest)
            continue;
          if (ev.endFrame <= ev.startFrame)
            continue;
          rests.push_back({ev.startFrame, ev.endFrame});
        }
      }

      auto vadRatioInRange = [&](int s, int e) -> float
      {
        if (e <= s || audioData.vadMask.empty())
          return 0.0f;
        s = std::max(0, s);
        e = std::min(e, static_cast<int>(audioData.vadMask.size()));
        if (e <= s)
          return 0.0f;
        int voiced = 0;
        for (int i = s; i < e; ++i)
        {
          if (audioData.vadMask[static_cast<size_t>(i)])
            ++voiced;
        }
        return static_cast<float>(voiced) / static_cast<float>(e - s);
      };

      constexpr int kMaxHeadFrames = 14;       // ~162ms
      constexpr int kMaxTailFrames = 10;       // ~116ms
      constexpr int kRestBridgeGap = 4;        // allow tiny gap
      constexpr int kMaxRestAttach = 18;       // max attached rest length
      constexpr float kVadAttachRatio = 0.30f; // energetic enough to attach

      const int f0Size = static_cast<int>(audioData.f0.size());

      for (size_t ni = 0; ni < notes.size(); ++ni)
      {
        auto &note = notes[ni];
        int start = note.getStartFrame();
        int end = note.getEndFrame();
        if (end <= start)
          continue;

        int prevEnd = 0;
        if (ni > 0)
          prevEnd = notes[ni - 1].getEndFrame();
        int nextStart = static_cast<int>(audioData.vadMask.size());
        if (ni + 1 < notes.size())
          nextStart = notes[ni + 1].getStartFrame();

        // 1) Plain VAD backward/forward expansion.
        int newStart = start;
        for (int i = start - 1; i >= std::max(prevEnd, start - kMaxHeadFrames);
             --i)
        {
          if (i >= 0 && i < static_cast<int>(audioData.vadMask.size()) &&
              audioData.vadMask[static_cast<size_t>(i)])
            newStart = i;
          else
            break;
        }

        int newEnd = end;
        for (int i = end; i < std::min(nextStart, end + kMaxTailFrames); ++i)
        {
          if (i >= 0 && i < static_cast<int>(audioData.vadMask.size()) &&
              audioData.vadMask[static_cast<size_t>(i)])
            newEnd = i + 1;
          else
            break;
        }

        // 2) Rest-guided attach (front/back) gated by VAD ratio.
        for (const auto &rr : rests)
        {
          const int restLen = rr.end - rr.start;
          if (restLen <= 0 || restLen > kMaxRestAttach)
            continue;

          // Front rest -> note head
          if (rr.end <= start && start - rr.end <= kRestBridgeGap)
          {
            const int candStart = std::max(prevEnd, rr.start);
            if (candStart < newStart &&
                vadRatioInRange(candStart, start) >= kVadAttachRatio)
            {
              newStart = std::max(candStart, start - kMaxHeadFrames);
            }
          }

          // Back rest -> note tail
          if (rr.start >= end && rr.start - end <= kRestBridgeGap)
          {
            const int candEnd = std::min(nextStart, rr.end);
            if (candEnd > newEnd &&
                vadRatioInRange(end, candEnd) >= kVadAttachRatio)
            {
              newEnd = std::min(candEnd, end + kMaxTailFrames);
            }
          }
        }

        newStart = std::max(prevEnd, newStart);
        newEnd = std::max(newStart + 1, std::min(nextStart, newEnd));
        newStart = std::max(0, std::min(newStart, f0Size - 1));
        newEnd = std::max(newStart + 1, std::min(newEnd, f0Size));

        note.setStartFrame(newStart);
        note.setEndFrame(newEnd);
        note.setSrcStartFrame(newStart);
        note.setSrcEndFrame(newEnd);
        std::vector<float> f0Values(audioData.f0.begin() + newStart,
                                    audioData.f0.begin() + newEnd);
        note.setF0Values(std::move(f0Values));
      }
    }

    for (auto& note : notes)
      NoteAmplitude::update(note, audioData);

    if (rebuildPitchCurves && !audioData.f0.empty())
      PitchCurveProcessor::rebuildCurvesFromSource(targetProject, audioData.f0);

    return;
  }

  auto finalizeNote = [&](int start, int end)
  {
    if (end - start < 5)
      return;

    float midiSum = 0.0f;
    int midiCount = 0;
    for (int j = start; j < end; ++j)
    {
      if (j < static_cast<int>(audioData.voicedMask.size()) &&
          audioData.voicedMask[j] && audioData.f0[j] > 0)
      {
        midiSum += freqToMidi(audioData.f0[j]);
        midiCount++;
      }
    }
    if (midiCount == 0)
      return;

    float midi = midiSum / midiCount;

    Note note(start, end, midi);
    std::vector<float> f0Values(audioData.f0.begin() + start,
                                audioData.f0.begin() + end);
    note.setF0Values(std::move(f0Values));
    notes.push_back(note);
  };

  constexpr float pitchSplitThreshold = 0.5f;
  constexpr int minFramesForSplit = 3;
  constexpr int maxUnvoicedGap = 3;

  bool inNote = false;
  int noteStart = 0;
  int currentMidiNote = 0;
  int pitchChangeCount = 0;
  int pitchChangeStart = 0;
  int unvoicedCount = 0;

  for (size_t i = 0; i < audioData.f0.size(); ++i)
  {
    bool voiced = i < audioData.voicedMask.size() && audioData.voicedMask[i];

    if (voiced && !inNote)
    {
      inNote = true;
      noteStart = static_cast<int>(i);
      currentMidiNote =
          static_cast<int>(std::round(freqToMidi(audioData.f0[i])));
      pitchChangeCount = 0;
      unvoicedCount = 0;
    }
    else if (voiced && inNote)
    {
      unvoicedCount = 0;

      float currentMidi = freqToMidi(audioData.f0[i]);
      int quantizedMidi = static_cast<int>(std::round(currentMidi));

      if (quantizedMidi != currentMidiNote &&
          std::abs(currentMidi - currentMidiNote) > pitchSplitThreshold)
      {
        if (pitchChangeCount == 0)
          pitchChangeStart = static_cast<int>(i);
        pitchChangeCount++;

        if (pitchChangeCount >= minFramesForSplit)
        {
          finalizeNote(noteStart, pitchChangeStart);

          noteStart = pitchChangeStart;
          currentMidiNote = quantizedMidi;
          pitchChangeCount = 0;
        }
      }
      else
      {
        pitchChangeCount = 0;
      }
    }
    else if (!voiced && inNote)
    {
      unvoicedCount++;
      if (unvoicedCount > maxUnvoicedGap)
      {
        finalizeNote(noteStart, static_cast<int>(i) + 1 - unvoicedCount);
        inNote = false;
        pitchChangeCount = 0;
        unvoicedCount = 0;
      }
    }
  }

  if (inNote)
  {
    finalizeNote(noteStart, static_cast<int>(audioData.f0.size()) - unvoicedCount);
  }

  for (auto& note : notes)
    NoteAmplitude::update(note, audioData);

  if (rebuildPitchCurves && !audioData.f0.empty())
    PitchCurveProcessor::rebuildCurvesFromSource(targetProject, audioData.f0);
  if (onProgress)
    onProgress(1.0);
}
