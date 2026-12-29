#include "Vocoder.h"
#include "BackgroundWorkLimiter.h"
#include "DirectMLSessionLock.h"
#include "../Utils/GpuAdapters.h"
#include "../Utils/PerfTrace.h"
#include "../Utils/AppLogger.h"
#include "../Utils/Constants.h"
#include "../Utils/PlatformPaths.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <thread>
#include <utility>

namespace
{
#ifdef HAVE_ONNXRUNTIME
  Ort::SessionOptions createCpuFallbackSessionOptions();
#endif

  constexpr float kMelMinClamp = -15.0f;
  constexpr float kMelMaxClamp = 5.0f;
  constexpr float kF0MinValid = 20.0f;
  constexpr float kF0MaxValid = 2000.0f;

  // Prefer a longer request to reduce chunk boundaries. Core ML requests that
  // cannot run at this size are retried at the conservative fallback below.
  constexpr size_t kMaxChunkFrames = 1024;
  constexpr size_t kCoreMLFallbackChunkFrames = 512;
  // Overlap between adjacent chunks for crossfade (in frames).
  constexpr size_t kOverlapFrames = 16;

  bool isVerboseInferLogEnabled()
  {
    static const bool enabled = []()
    {
      const auto value =
          juce::SystemStats::getEnvironmentVariable("PITCHNET_VOCODER_TRACE",
                                                    {})
              .trim()
              .toLowerCase();
      return value == "1" || value == "true" || value == "yes";
    }();
    return enabled;
  }
} // namespace

Vocoder::Vocoder()
{
#ifdef USE_DIRECTML
  executionDeviceId = GpuAdapters::fastestDirectMLIndex();
  if (!GpuAdapters::hasDiscreteGpu())
    executionDevice = "CPU";
#endif
#if PITCHNET_LOGGING_ENABLED
  // Open log file in platform-appropriate logs directory
  auto logPath = PlatformPaths::getLogFile("vocoder_" +
                                           AppLogger::getSessionId() + ".txt");
  logFile = std::make_unique<std::ofstream>(
      logPath.getFullPathName().toStdString(), std::ios::app);

  if (logFile && logFile->is_open())
  {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    *logFile << "\n========== Vocoder Session Started at " << std::ctime(&time)
             << " ==========\n";
    logFile->flush();
  }
#endif

}

void Vocoder::startWorkerLocked()
{
  if (!asyncWorker.joinable())
    asyncWorker = std::thread([this] { runWorker(); });
}

void Vocoder::runWorker()
{
  for (;;)
  {
    AsyncTask task;
    bool reload = false;
    {
      std::unique_lock<std::mutex> lock(asyncMutex);
      asyncCondition.wait(lock, [this] {
        return isShuttingDown.load() || reloadPending || !asyncQueue.empty();
      });
      if (isShuttingDown.load())
        return;

      reload = std::exchange(reloadPending, false);
      if (!reload)
      {
        task = std::move(asyncQueue.front());
        asyncQueue.pop_front();
      }
    }

    if (reload)
    {
      reloadModel();
      continue;
    }

    // The caller also needs completion for canceled requests.
    std::vector<float> result;
    {
      const BackgroundWorkLimiter::Slot slot(
          BackgroundWorkLimiter::system(),
          [&] { return inferenceCancelled(task.cancelFlag.get()); });
      if (slot)
        result = inferTask(task);
    }
    if (!isShuttingDown.load())
      juce::MessageManager::callAsync(
          [callback = std::move(task.callback), result = std::move(result)]() mutable {
            if (callback)
              callback(std::move(result));
          });
  }
}

void Vocoder::requestShutdown()
{
  // Serialize with enqueue so no request can be accepted after shutdown.
  {
    std::lock_guard<std::mutex> lock(asyncMutex);
    isShuttingDown.store(true);
  }
  asyncCondition.notify_all();
}

Vocoder::~Vocoder()
{
  requestShutdown();

  if (asyncWorker.joinable())
    asyncWorker.join();

#if __APPLE__
  coreMLBackend.reset();
#endif
  if (logFile && logFile->is_open())
  {
    log("Vocoder session ended");
    logFile->close();
  }
}

void Vocoder::log(const std::string &message)
{
#if PITCHNET_LOGGING_ENABLED
#if JUCE_DEBUG
  DBG("[Vocoder] " + juce::String(message));
#endif

  if (logFile && logFile->is_open())
  {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch()) %
              1000;

    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &time);
#else
    localtime_r(&time, &tm_buf);
#endif

    *logFile << std::put_time(&tm_buf, "%H:%M:%S") << "." << std::setfill('0')
             << std::setw(3) << ms.count() << " | " << message << "\n";
    logFile->flush();
  }
#else
  (void)message;
#endif
}

bool Vocoder::isOnnxRuntimeAvailable()
{
#ifdef HAVE_ONNXRUNTIME
  return true;
#else
  return false;
#endif
}

juce::File
Vocoder::resolvePreferredModelFile(const juce::File &requestedModelPath) const
{
#if __APPLE__
  const auto siblingCoreML =
      requestedModelPath.getSiblingFile("pc_nsf_hifigan.mlmodelc");
  if (siblingCoreML.isDirectory())
    return siblingCoreML;
#endif
  return requestedModelPath;
}

#ifdef HAVE_ONNXRUNTIME
struct Vocoder::SharedSession
{
  explicit SharedSession(std::shared_ptr<Ort::Env> environment)
      : env(std::move(environment)) {}

  std::shared_ptr<Ort::Env> env;
  Ort::Session session{nullptr};
  // DirectML requires only one Run at a time for a given session.
  std::timed_mutex runMutex;
  bool usedCpuFallback = false;
};

std::shared_ptr<Vocoder::SharedSession> Vocoder::getSharedSession(
    const juce::File &path, const juce::String &device, int deviceId)
{
  using Entry = std::pair<juce::String, std::weak_ptr<SharedSession>>;
  static std::mutex cacheMutex;
  static std::vector<Entry> cache;
  static const auto env =
      std::make_shared<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "PitchNetVocoder");

  if (device == "CPU")
    deviceId = 0;
  const auto key = path.getFullPathName() + "|" + device + "|" +
                   juce::String(deviceId) + "|" +
                   juce::String(path.getLastModificationTime().toMilliseconds());
  const std::lock_guard<std::mutex> lock(cacheMutex);
  cache.erase(std::remove_if(cache.begin(), cache.end(),
                             [](const Entry &entry) { return entry.second.expired(); }),
              cache.end());
  for (const auto &entry : cache)
    if (entry.first == key)
      if (auto model = entry.second.lock())
        return model;

  const auto fullPath = path.getFullPathName();
#ifdef _WIN32
  const std::wstring modelPath(fullPath.toWideCharPointer());
#else
  const auto modelPath = fullPath.toStdString();
#endif
  auto model = std::make_shared<SharedSession>(env);
  std::unique_lock<std::mutex> directMLLock(getDirectMLModelLoadMutex(), std::defer_lock);
  if (device == "DirectML")
    directMLLock.lock();
  try
  {
    auto options = createSessionOptions(device, deviceId);
    model->session = Ort::Session(*model->env, modelPath.c_str(), options);
  }
  catch (const Ort::Exception &error)
  {
    if (device == "CPU")
      throw;
    LOG("Vocoder: " + device + " session failed, retrying with CPU: " +
        juce::String(error.what()));
    auto options = createCpuFallbackSessionOptions();
    model->session = Ort::Session(*model->env, modelPath.c_str(), options);
    model->usedCpuFallback = true;
  }
  cache.emplace_back(key, model);
  return model;
}
#endif

bool Vocoder::loadModel(const juce::File &modelPath)
{
  const std::lock_guard<std::mutex> lock(inferenceMutex);
  return loadModelLocked(modelPath);
}

bool Vocoder::loadModelLocked(const juce::File &modelPath, bool forceReload)
{
  if (!forceReload && loaded.load() && modelPath == modelFile)
    return true;
  const auto [executionDevice, executionDeviceId] = getExecutionConfig();
  PerfTrace::Scope perfScope("vocoder load " + executionDevice +
                             (juce::MessageManager::getInstance()->isThisTheMessageThread() ? " ON UI THREAD" : ""));
  const auto preferredModelPath = resolvePreferredModelFile(modelPath);
#if __APPLE__
  if (preferredModelPath.hasFileExtension("mlmodelc") ||
      preferredModelPath.isDirectory())
  {
    auto backend = std::make_unique<CoreMLVocoderBackend>();
    std::string error;
    if (!backend->load(preferredModelPath, error))
    {
      log(error);
      return false;
    }

#ifdef HAVE_ONNXRUNTIME
    ioBinding.reset();
    inputTensorScratch.clear();
    outputTensorScratch.clear();
    sharedSession.reset();
    inputNames.clear();
    outputNames.clear();
    inputNameStrings.clear();
    outputNameStrings.clear();
#endif
    modelFile = modelPath;
    coreMLBackend = std::move(backend);
    coreMLModelFile = preferredModelPath;
    usingCoreMLModel = true;
    loaded = true;
    log("Vocoder: Core ML model loaded successfully from: " +
        preferredModelPath.getFullPathName().toStdString());
    return true;
  }
#endif

#ifdef HAVE_ONNXRUNTIME
  if (!preferredModelPath.existsAsFile())
  {
    log("Vocoder: Model file not found: " +
        preferredModelPath.getFullPathName().toStdString());
    return false;
  }

  try
  {
    auto model = getSharedSession(preferredModelPath, executionDevice,
                                  executionDeviceId);
    std::unique_ptr<Ort::IoBinding> binding;
    if (executionDevice != "CPU" && !model->usedCpuFallback)
    {
      try
      {
        const std::lock_guard<std::timed_mutex> lock(model->runMutex);
        binding = std::make_unique<Ort::IoBinding>(model->session);
      }
      catch (const Ort::Exception &e)
      {
        log("Failed to create IO binding (falling back to standard Run API): " +
            std::string(e.what()));
      }
    }
    if (!allocator)
      allocator = std::make_unique<Ort::AllocatorWithDefaultOptions>();

    std::vector<std::string> newInputNames, newOutputNames;
    const auto numInputs = model->session.GetInputCount();
    for (size_t i = 0; i < numInputs; ++i)
    {
      auto namePtr = model->session.GetInputNameAllocated(i, *allocator);
      newInputNames.push_back(namePtr.get());
    }
    const auto numOutputs = model->session.GetOutputCount();
    for (size_t i = 0; i < numOutputs; ++i)
    {
      auto namePtr = model->session.GetOutputNameAllocated(i, *allocator);
      newOutputNames.push_back(namePtr.get());
    }

    ioBinding = std::move(binding);
    inputTensorScratch.clear();
    outputTensorScratch.clear();
    sharedSession = std::move(model);
    inputNameStrings = std::move(newInputNames);
    outputNameStrings = std::move(newOutputNames);
    inputNames.clear();
    outputNames.clear();
    for (const auto &name : inputNameStrings)
      inputNames.push_back(name.c_str());
    for (const auto &name : outputNameStrings)
      outputNames.push_back(name.c_str());

    // Pre-size scratch containers used by infer() hot path.
    melShapeScratch.resize(3);
    f0ShapeScratch.resize(2);
    inputTensorScratch.reserve(2);
    outputTensorScratch.clear();
    outputTensorScratch.reserve(outputNames.size());
    for (size_t i = 0; i < outputNames.size(); ++i)
    {
      outputTensorScratch.emplace_back(nullptr);
    }

    log("Vocoder: ONNX model loaded successfully");
    log("  Input names: " +
        std::string(inputNames.size() > 0 ? inputNames[0] : "none"));
    log("  Output names: " +
        std::string(outputNames.size() > 0 ? outputNames[0] : "none"));

    modelFile = preferredModelPath;
#if __APPLE__
    usingCoreMLModel = false;
    coreMLBackend.reset();
#endif
    loaded = true;
    return true;
  }
  catch (const Ort::Exception &e)
  {
    log("Failed to load ONNX model: " + std::string(e.what()));
    return false;
  }
#else
  // Without ONNX Runtime, try to load config from same directory
  auto configPath = modelPath.getParentDirectory().getChildFile("config.json");
  if (configPath.existsAsFile())
  {
    auto configText = configPath.loadFileAsString();
    auto config = juce::JSON::parse(configText);

    if (config.isObject())
    {
      auto configObj = config.getDynamicObject();
      if (configObj)
      {
        sampleRate = configObj->getProperty("sampling_rate");
        hopSize = configObj->getProperty("hop_size");
        numMels = configObj->getProperty("num_mels");
        pitchControllable = configObj->getProperty("pc_aug");
      }
    }
  }

  log("Vocoder: ONNX Runtime is not available; model inference is disabled");
  loaded = false;
  return false;
#endif
}

bool Vocoder::inferenceCancelled(const std::atomic<bool> *cancelFlag) const
{
  return isShuttingDown.load() || (cancelFlag && cancelFlag->load());
}

std::vector<float> Vocoder::infer(const std::vector<std::vector<float>> &mel,
                                  const std::vector<float> &f0,
                                  const std::atomic<bool> *cancelFlag)
{
  return inferRange(mel, f0, 0, std::min(mel.size(), f0.size()), cancelFlag);
}

std::vector<float> Vocoder::inferRange(
    const std::vector<std::vector<float>> &mel, const std::vector<float> &f0,
    size_t firstFrame, size_t numFrames, const std::atomic<bool> *cancelFlag)
{
  const auto available = std::min(mel.size(), f0.size());
  if (!loaded || firstFrame >= available || numFrames == 0 ||
      numFrames > available - firstFrame)
    return {};

  const double perfWait = PerfTrace::now();
  // Lock to ensure thread-safe access to ONNX session
  std::lock_guard<std::mutex> lock(inferenceMutex);
  PerfTrace::Scope perfScope("infer " + getExecutionDevice() + " " + juce::String(static_cast<int>(mel.size())) +
                             " frames (waited " + juce::String(PerfTrace::now() - perfWait, 1) + " ms)" +
                             (juce::MessageManager::getInstance()->isThisTheMessageThread() ? " ON UI THREAD" : ""));

  auto result = inferRangeLocked(mel, f0, firstFrame, numFrames, cancelFlag);
#ifdef HAVE_ONNXRUNTIME
  // A graphics driver can reset or run out of memory at any moment. Edits
  // must keep sounding: carry on with the processor from here.
  if (result.empty() && !inferenceCancelled(cancelFlag) &&
      getExecutionDevice() != "CPU")
  {
    log("Inference failed on " + getExecutionDevice().toStdString() + ", continuing on CPU");
    setExecutionDevice("CPU");
    if (loadModelLocked(modelFile, true))
      result = inferRangeLocked(mel, f0, firstFrame, numFrames, cancelFlag);
  }
#endif
  return result;
}

std::vector<float> Vocoder::inferRangeLocked(
    const std::vector<std::vector<float>> &mel, const std::vector<float> &f0,
    size_t firstFrame, size_t numFrames, const std::atomic<bool> *cancelFlag)
{
  if (inferenceCancelled(cancelFlag))
    return {};

  const bool verboseInferLog = isVerboseInferLogEnabled();
  const auto startTotal = std::chrono::high_resolution_clock::now();

#if __APPLE__
  if (usingCoreMLModel && coreMLBackend)
  {
    auto inferCoreMLWithChunkSize = [&](size_t maxChunkFrames) {
      if (numFrames <= maxChunkFrames) {
        auto result = inferCoreMLChunkLocked(mel, f0, firstFrame, numFrames);
        if (result.empty())
          log("Core ML single-chunk inference failed at " +
              std::to_string(maxChunkFrames) + " frames");
        return result;
      }

      const size_t step = maxChunkFrames - kOverlapFrames;
      const size_t overlapSamples =
          kOverlapFrames * static_cast<size_t>(hopSize);
      const size_t totalSamples = numFrames * static_cast<size_t>(hopSize);
      size_t numChunks = 0;
      for (size_t off = 0; off < numFrames; off += step)
        ++numChunks;

      log("Core ML chunked inference: " + std::to_string(numFrames) +
          " frames -> " + std::to_string(numChunks) + " chunks (max " +
          std::to_string(maxChunkFrames) + ")");

      std::vector<float> waveform(totalSamples, 0.0f);
      size_t waveformWriteEnd = 0;
      for (size_t chunkIdx = 0, frameOff = 0; frameOff < numFrames;
           ++chunkIdx, frameOff += step) {
        if (inferenceCancelled(cancelFlag))
          return std::vector<float>{};
        const size_t chunkEnd =
            std::min(frameOff + maxChunkFrames, numFrames);
        const size_t chunkFrames = chunkEnd - frameOff;
        auto chunkWav =
            inferCoreMLChunkLocked(mel, f0, firstFrame + frameOff, chunkFrames);
        if (chunkWav.empty()) {
          log("Core ML chunk " + std::to_string(chunkIdx) +
              " inference failed at " + std::to_string(maxChunkFrames) +
              " frames");
          return std::vector<float>{};
        }

        const size_t dstOffset = frameOff * static_cast<size_t>(hopSize);
        const size_t chunkSamples = chunkWav.size();
        if (chunkIdx == 0) {
          const size_t copyLen = std::min(chunkSamples, totalSamples);
          std::copy_n(chunkWav.begin(), copyLen, waveform.begin());
          waveformWriteEnd = copyLen;
          continue;
        }

        const size_t prevTail =
            waveformWriteEnd > dstOffset ? waveformWriteEnd - dstOffset : 0;
        const size_t fadeSamples =
            std::min({overlapSamples, prevTail, chunkSamples});
        for (size_t i = 0; i < fadeSamples; ++i) {
          const float t =
              static_cast<float>(i) / static_cast<float>(fadeSamples);
          waveform[dstOffset + i] =
              waveform[dstOffset + i] * (1.0f - t) + chunkWav[i] * t;
        }

        const size_t dstTailStart = dstOffset + fadeSamples;
        const size_t srcTailLen =
            chunkSamples > fadeSamples ? chunkSamples - fadeSamples : 0;
        const size_t safeTailLen =
            std::min(srcTailLen, totalSamples - dstTailStart);
        if (safeTailLen > 0)
          std::copy_n(chunkWav.begin() + static_cast<ptrdiff_t>(fadeSamples),
                      safeTailLen,
                      waveform.begin() + static_cast<ptrdiff_t>(dstTailStart));
        waveformWriteEnd = std::min(dstTailStart + safeTailLen, totalSamples);
      }

      waveform.resize(waveformWriteEnd);
      for (auto &sample : waveform)
        sample = std::clamp(sample, -1.0f, 1.0f);
      return waveform;
    };

    auto waveform = inferCoreMLWithChunkSize(kMaxChunkFrames);
    if (waveform.empty() && !inferenceCancelled(cancelFlag) &&
        numFrames > kCoreMLFallbackChunkFrames) {
      log("Core ML retrying inference with " +
          std::to_string(kCoreMLFallbackChunkFrames) + "-frame chunks");
      waveform = inferCoreMLWithChunkSize(kCoreMLFallbackChunkFrames);
    }
    if (waveform.empty())
      return {};

    if (verboseInferLog)
    {
      const auto endTotal = std::chrono::high_resolution_clock::now();
      const auto totalMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(endTotal -
                                                                startTotal)
              .count();
      log("Core ML vocoder infer [" + std::to_string(numFrames) +
          " frames] total=" + std::to_string(totalMs) + "ms");
    }

    return waveform;
  }
#endif

#ifdef HAVE_ONNXRUNTIME
  if (!sharedSession || inputNames.empty() || outputNames.empty())
  {
    log("ONNX session not available");
    return {};
  }

  try
  {
    // -----------------------------------------------------------
    // Short input: single-pass inference (no chunking overhead)
    // -----------------------------------------------------------
    if (numFrames <= kMaxChunkFrames)
    {
      auto result = inferChunkLocked(mel, f0, firstFrame, numFrames, cancelFlag);
      if (result.empty())
      {
        log("Single-chunk inference failed");
        return {};
      }
      if (verboseInferLog)
      {
        const auto endTotal = std::chrono::high_resolution_clock::now();
        const auto totalMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(endTotal -
                                                                  startTotal)
                .count();
        log("Vocoder infer [" + std::to_string(numFrames) +
            " frames] total=" + std::to_string(totalMs) + "ms");
      }
      return result;
    }

    // -----------------------------------------------------------
    // Long input: chunked inference with crossfade
    // -----------------------------------------------------------
    const size_t step = kMaxChunkFrames - kOverlapFrames;
    const size_t overlapSamples =
        kOverlapFrames * static_cast<size_t>(hopSize);
    const size_t totalSamples = numFrames * static_cast<size_t>(hopSize);

    size_t numChunks = 0;
    for (size_t off = 0; off < numFrames; off += step)
      ++numChunks;

    log("Chunked inference: " + std::to_string(numFrames) + " frames -> " +
        std::to_string(numChunks) + " chunks (max " +
        std::to_string(kMaxChunkFrames) + " frames, overlap " +
        std::to_string(kOverlapFrames) + ")");

    std::vector<float> waveform(totalSamples, 0.0f);
    size_t waveformWriteEnd = 0;

    for (size_t chunkIdx = 0, frameOff = 0; frameOff < numFrames;
         ++chunkIdx, frameOff += step)
    {
      if (inferenceCancelled(cancelFlag))
        return {};
      const size_t chunkEnd =
          std::min(frameOff + kMaxChunkFrames, numFrames);
      const size_t chunkFrames = chunkEnd - frameOff;

      auto chunkWav =
          inferChunkLocked(mel, f0, firstFrame + frameOff, chunkFrames, cancelFlag);
      if (chunkWav.empty())
      {
        log("Chunk " + std::to_string(chunkIdx) + " inference failed");
        return {};
      }

      const size_t dstOffset =
          frameOff * static_cast<size_t>(hopSize);
      const size_t chunkSamples = chunkWav.size();

      if (chunkIdx == 0)
      {
        // First chunk: straight copy
        const size_t copyLen = std::min(chunkSamples, totalSamples);
        std::copy_n(chunkWav.begin(), copyLen, waveform.begin());
        waveformWriteEnd = copyLen;
      }
      else
      {
        // Crossfade the overlap region
        const size_t prevTail =
            (waveformWriteEnd > dstOffset) ? (waveformWriteEnd - dstOffset) : 0;
        const size_t fadeSamples =
            std::min({overlapSamples, prevTail, chunkSamples});

        for (size_t i = 0; i < fadeSamples; ++i)
        {
          const float t =
              static_cast<float>(i) / static_cast<float>(fadeSamples);
          waveform[dstOffset + i] =
              waveform[dstOffset + i] * (1.0f - t) + chunkWav[i] * t;
        }

        // Copy non-overlapping tail
        const size_t dstTailStart = dstOffset + fadeSamples;
        const size_t srcTailLen =
            (chunkSamples > fadeSamples) ? (chunkSamples - fadeSamples) : 0;
        const size_t safeTailLen =
            std::min(srcTailLen, totalSamples - dstTailStart);
        if (safeTailLen > 0)
        {
          std::copy_n(chunkWav.begin() + static_cast<ptrdiff_t>(fadeSamples),
                      safeTailLen,
                      waveform.begin() + static_cast<ptrdiff_t>(dstTailStart));
        }
        waveformWriteEnd =
            std::min(dstTailStart + safeTailLen, totalSamples);
      }

      if (verboseInferLog)
      {
        log("  chunk " + std::to_string(chunkIdx) + "/" +
            std::to_string(numChunks) + " frames [" +
            std::to_string(frameOff) + ".." + std::to_string(chunkEnd) +
            ") -> " + std::to_string(chunkSamples) + " samples");
      }
    }

    waveform.resize(waveformWriteEnd);

    // Final clamp
    for (auto &s : waveform)
      s = std::clamp(s, -1.0f, 1.0f);

    if (verboseInferLog)
    {
      const auto endTotal = std::chrono::high_resolution_clock::now();
      const auto totalMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(endTotal -
                                                                startTotal)
              .count();
      log("Vocoder chunked infer [" + std::to_string(numFrames) +
          " frames, " + std::to_string(numChunks) + " chunks] total=" +
          std::to_string(totalMs) + "ms");
    }

    return waveform;
  }
  catch (const Ort::Exception &e)
  {
    log("ONNX inference failed: " + std::string(e.what()));
    return {};
  }
#else
  log("ONNX Runtime is not available");
  return {};
#endif
}

#ifdef HAVE_ONNXRUNTIME
std::vector<float>
Vocoder::inferChunkLocked(const std::vector<std::vector<float>> &mel,
                          const std::vector<float> &f0,
                          size_t firstFrame, size_t numFrames,
                          const std::atomic<bool> *cancelFlag)
{
  if (inferenceCancelled(cancelFlag))
    return {};
  const auto startPrep = std::chrono::high_resolution_clock::now();
  const bool verboseInferLog = isVerboseInferLogEnabled();

  // Prepare mel input: [batch=1, num_mels, frames]
  melShapeScratch[0] = 1;
  melShapeScratch[1] = static_cast<int64_t>(numMels);
  melShapeScratch[2] = static_cast<int64_t>(numFrames);

  const size_t melElementCount =
      static_cast<size_t>(numMels) * numFrames;
  melScratch.resize(melElementCount);

  for (size_t frame = 0; frame < numFrames; ++frame)
  {
    const auto &sourceFrame = mel[firstFrame + frame];
    const int melCount =
        juce::jmin(numMels, static_cast<int>(sourceFrame.size()));
    size_t dstIndex = frame;
    int m = 0;
    for (; m < melCount; ++m, dstIndex += numFrames)
    {
      melScratch[dstIndex] = std::clamp(
          sourceFrame[static_cast<size_t>(m)], kMelMinClamp, kMelMaxClamp);
    }
    for (; m < numMels; ++m, dstIndex += numFrames)
    {
      melScratch[dstIndex] = 0.0f;
    }
  }

  // Prepare f0 input: [batch=1, frames]
  f0ShapeScratch[0] = 1;
  f0ShapeScratch[1] = static_cast<int64_t>(numFrames);

  f0Scratch.resize(numFrames);
  for (size_t i = 0; i < numFrames; ++i)
  {
    const float freq = f0[firstFrame + i];
    f0Scratch[i] =
        (freq > 0.0f) ? std::clamp(freq, kF0MinValid, kF0MaxValid) : 0.0f;
  }

  static const auto cpuMemoryInfo =
      Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

  inputTensorScratch.clear();
  inputTensorScratch.emplace_back(Ort::Value::CreateTensor<float>(
      cpuMemoryInfo, melScratch.data(), melScratch.size(),
      melShapeScratch.data(), melShapeScratch.size()));
  inputTensorScratch.emplace_back(Ort::Value::CreateTensor<float>(
      cpuMemoryInfo, f0Scratch.data(), f0Scratch.size(),
      f0ShapeScratch.data(), f0ShapeScratch.size()));

  // Scratch belongs to this instance. Only calls into the shared session
  // and its I/O binding must serialize across tracks.
  std::unique_lock<std::timed_mutex> lock(sharedSession->runMutex, std::defer_lock);
  while (!inferenceCancelled(cancelFlag))
    if (lock.try_lock_for(std::chrono::milliseconds(25)))
      break;
  if (!lock.owns_lock() || inferenceCancelled(cancelFlag))
    return {};
  const auto startInfer = std::chrono::high_resolution_clock::now();

  Ort::Value *outputTensor = nullptr;
  std::vector<Ort::Value> ioBoundOutputs;
  static const Ort::RunOptions runOptions{nullptr};

  bool ranWithIoBinding = false;
  const bool canUseIoBinding =
      ioBinding &&
      inputTensorScratch.size() == inputNames.size() &&
      outputNames.size() == 1;

  if (canUseIoBinding)
  {
    try
    {
      ioBinding->ClearBoundInputs();
      ioBinding->ClearBoundOutputs();
      for (size_t i = 0; i < inputNames.size(); ++i)
      {
        ioBinding->BindInput(inputNames[i], inputTensorScratch[i]);
      }
      ioBinding->BindOutput(outputNames.front(), cpuMemoryInfo);
      sharedSession->session.Run(runOptions, *ioBinding);
      ioBoundOutputs = ioBinding->GetOutputValues();
      ioBinding->ClearBoundInputs();
      ioBinding->ClearBoundOutputs();
      if (!ioBoundOutputs.empty())
      {
        outputTensor = &ioBoundOutputs.front();
        ranWithIoBinding = true;
      }
    }
    catch (const Ort::Exception &e)
    {
      if (verboseInferLog)
      {
        log("IO binding run failed; fallback to standard run path: " +
            std::string(e.what()));
      }
    }
  }

  if (!ranWithIoBinding)
  {
    if (outputTensorScratch.size() != outputNames.size())
    {
      outputTensorScratch.clear();
      outputTensorScratch.reserve(outputNames.size());
      for (size_t i = 0; i < outputNames.size(); ++i)
      {
        outputTensorScratch.emplace_back(nullptr);
      }
    }
    for (auto &outputValue : outputTensorScratch)
    {
      outputValue = Ort::Value{nullptr};
    }

    sharedSession->session.Run(runOptions, inputNames.data(),
                     inputTensorScratch.data(),
                     inputTensorScratch.size(), outputNames.data(),
                     outputTensorScratch.data(),
                     outputTensorScratch.size());

    if (!outputTensorScratch.empty())
    {
      outputTensor = &outputTensorScratch.front();
    }
  }

  const auto endInfer = std::chrono::high_resolution_clock::now();

  if (outputTensor == nullptr || !outputTensor->HasValue())
  {
    log("ONNX inference returned no output");
    return {};
  }

  auto typeInfo = outputTensor->GetTensorTypeAndShapeInfo();
  const size_t outputSize = typeInfo.GetElementCount();

  if (verboseInferLog)
  {
    const size_t expectedSamples =
        numFrames * static_cast<size_t>(hopSize);
    if (outputSize != expectedSamples)
    {
      log("WARNING: Output length mismatch! Expected " +
          std::to_string(expectedSamples) + " samples (" +
          std::to_string(numFrames) + " frames * " +
          std::to_string(hopSize) + " hop), but got " +
          std::to_string(outputSize) + " samples");
    }
    const auto prepMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(startInfer -
                                                              startPrep)
            .count();
    const auto inferMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(endInfer -
                                                              startInfer)
            .count();
    log("  chunk prep=" + std::to_string(prepMs) +
        "ms infer=" + std::to_string(inferMs) + "ms");
  }

  // Copy and clamp output
  float *outputData = outputTensor->GetTensorMutableData<float>();
  std::vector<float> waveform(outputSize);
  for (size_t i = 0; i < outputSize; ++i)
  {
    waveform[i] = std::clamp(outputData[i], -1.0f, 1.0f);
  }

  return waveform;
}
#endif

#if __APPLE__
std::vector<float>
Vocoder::inferCoreMLChunkLocked(const std::vector<std::vector<float>> &mel,
                                const std::vector<float> &f0,
                                size_t firstFrame, size_t numFrames)
{
  // The bundled Core ML model accepts 2..2048 frames. A chunked render can
  // leave a one-frame tail, so repeat its last frame for inference and trim
  // the generated tail afterwards.
  constexpr size_t kCoreMLMinimumFrames = 2;
  const size_t inputFrames = std::max(numFrames, kCoreMLMinimumFrames);
  if (inputFrames != numFrames)
    log("Core ML input padded from " + std::to_string(numFrames) + " to " +
        std::to_string(inputFrames) + " frames");

  std::vector<float> melInput(static_cast<size_t>(numMels) * inputFrames);
  for (size_t frame = 0; frame < inputFrames; ++frame)
  {
    const auto &sourceFrame = mel[firstFrame + std::min(frame, numFrames - 1)];
    const int melCount =
        juce::jmin(numMels, static_cast<int>(sourceFrame.size()));
    size_t dstIndex = frame;
    int m = 0;
    for (; m < melCount; ++m, dstIndex += inputFrames)
    {
      melInput[dstIndex] = std::clamp(
          sourceFrame[static_cast<size_t>(m)], kMelMinClamp, kMelMaxClamp);
    }
    for (; m < numMels; ++m, dstIndex += inputFrames)
      melInput[dstIndex] = 0.0f;
  }

  std::vector<float> f0Input(inputFrames);
  for (size_t i = 0; i < inputFrames; ++i)
  {
    const float freq = f0[firstFrame + std::min(i, numFrames - 1)];
    f0Input[i] =
        (freq > 0.0f) ? std::clamp(freq, kF0MinValid, kF0MaxValid) : 0.0f;
  }

  std::string error;
  auto waveform = coreMLBackend->infer(melInput, f0Input, inputFrames, numMels,
                                       hopSize, error);
  if (waveform.empty() && !error.empty())
    log(error);
  const size_t requestedSamples = numFrames * static_cast<size_t>(hopSize);
  if (waveform.size() > requestedSamples)
    waveform.resize(requestedSamples);
  return waveform;
}
#endif

std::vector<float>
Vocoder::inferWithPitchShift(const std::vector<std::vector<float>> &mel,
                             const std::vector<float> &f0,
                             float pitchShiftSemitones)
{
  if (pitchShiftSemitones == 0.0f)
    return infer(mel, f0);

  // Shift F0
  float ratio = std::pow(2.0f, pitchShiftSemitones / 12.0f);
  std::vector<float> shiftedF0 = f0;

  for (auto &freq : shiftedF0)
  {
    if (freq > 0.0f)
      freq *= ratio;
  }

  return infer(mel, shiftedF0);
}

void Vocoder::inferAsync(std::vector<std::vector<float>> mel,
                         std::vector<float> f0,
                         std::function<void(std::vector<float>)> callback,
                         std::shared_ptr<std::atomic<bool>> cancelFlag,
                         std::vector<juce::Range<int>> frameRanges)
{
  // Check if shutting down
  if (isShuttingDown.load())
  {
    log("inferAsync: Vocoder is shutting down, skipping request");
    return;
  }

  {
    std::lock_guard<std::mutex> lock(asyncMutex);
    if (isShuttingDown.load())
      return;
    startWorkerLocked();
    asyncQueue.emplace_back(
        AsyncTask{std::move(mel), std::move(f0), std::move(callback),
                  std::move(cancelFlag), std::move(frameRanges)});
    asyncCondition.notify_one();
  }
}

std::vector<float> Vocoder::inferTask(const AsyncTask &task)
{
  const auto *cancel = task.cancelFlag.get();
  if (task.frameRanges.empty())
    return infer(task.mel, task.f0, cancel);

  int frames = 0;
  for (const auto &range : task.frameRanges)
    frames += range.getLength();
  PerfTrace::Scope trace("sparse vocoder " + juce::String(frames) + " of " +
                         juce::String(static_cast<int>(task.mel.size())) + " frames");
  const auto hop = static_cast<size_t>(getHopSize());
  std::vector<float> result(task.mel.size() * hop);
  for (const auto &range : task.frameRanges)
  {
    if (inferenceCancelled(cancel))
      return {};
    const auto first = range.getStart();
    auto wav = inferRange(task.mel, task.f0, static_cast<size_t>(first),
                          static_cast<size_t>(range.getLength()), cancel);
    const auto needed = static_cast<size_t>(range.getLength()) * hop;
    if (wav.size() < needed)
      return inferenceCancelled(cancel) ? std::vector<float>{}
                                        : infer(task.mel, task.f0, cancel);
    std::copy_n(wav.begin(), needed, result.begin() + first * hop);
  }
  return result;
}

std::pair<juce::String, int> Vocoder::getExecutionConfig() const
{
  const std::lock_guard<std::mutex> lock(deviceMutex);
  return {executionDevice, executionDeviceId};
}

juce::String Vocoder::getExecutionDevice() const
{
  return getExecutionConfig().first;
}

int Vocoder::getExecutionDeviceId() const
{
  return getExecutionConfig().second;
}

void Vocoder::setExecutionDevice(const juce::String &device)
{
  const std::lock_guard<std::mutex> lock(deviceMutex);
  executionDevice = device;
}

void Vocoder::setExecutionDeviceId(int deviceId)
{
  const std::lock_guard<std::mutex> lock(deviceMutex);
  executionDeviceId = std::max(0, deviceId);
}

void Vocoder::setExecutionConfigAsync(const juce::String &device, int deviceId)
{
  const std::lock_guard<std::mutex> lock(asyncMutex);
  if (isShuttingDown.load())
    return;
  {
    const std::lock_guard<std::mutex> deviceLock(deviceMutex);
    deviceId = std::max(0, deviceId);
    if (executionDevice == device && executionDeviceId == deviceId)
      return;
    executionDevice = device;
    executionDeviceId = deviceId;
  }

  startWorkerLocked();
  reloadPending = true;
  asyncCondition.notify_one();
}

bool Vocoder::reloadModel()
{
  const std::lock_guard<std::mutex> lock(inferenceMutex);
  if (!modelFile.exists())
  {
    log("Cannot reload: no model file set");
    return false;
  }

  log("Reloading model with new settings...");

  return loadModelLocked(modelFile, true);
}

#ifdef HAVE_ONNXRUNTIME
namespace {
Ort::SessionOptions createCpuFallbackSessionOptions() {
  Ort::SessionOptions sessionOptions;
  sessionOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  sessionOptions.EnableMemPattern();
  sessionOptions.EnableCpuMemArena();

  const int numThreads =
      std::max(1u, std::thread::hardware_concurrency()) / 2;
  sessionOptions.SetIntraOpNumThreads(std::max(numThreads, 2));
  return sessionOptions;
}
} // namespace

Ort::SessionOptions Vocoder::createSessionOptions(
    const juce::String &executionDevice, int executionDeviceId)
{
  Ort::SessionOptions sessionOptions;

  // Enable all optimizations
  sessionOptions.SetGraphOptimizationLevel(
      GraphOptimizationLevel::ORT_ENABLE_ALL);

  // Enable memory pattern optimization
  sessionOptions.EnableMemPattern();

  // Enable CPU memory arena
  sessionOptions.EnableCpuMemArena();

  // GPU-backed providers generally run best with minimal ORT CPU thread pools.
  if (executionDevice != "CPU")
  {
    sessionOptions.SetIntraOpNumThreads(1);
    sessionOptions.SetInterOpNumThreads(1);
  }
  else
  {
    const int numThreads =
        std::max(1u, std::thread::hardware_concurrency()) / 2;
    sessionOptions.SetIntraOpNumThreads(std::max(numThreads, 2));
  }

  log("Creating session with device: " + executionDevice.toStdString());

  // Add execution provider based on device selection
#ifdef USE_CUDA
  if (executionDevice == "CUDA")
  {
    try
    {
      OrtCUDAProviderOptions cudaOptions{};
      cudaOptions.device_id = executionDeviceId;
      sessionOptions.AppendExecutionProvider_CUDA(cudaOptions);
      log("CUDA execution provider added (device " +
          std::to_string(executionDeviceId) + ")");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add CUDA provider: " + std::string(e.what()));
      log("Falling back to CPU");
      sessionOptions = createCpuFallbackSessionOptions();
    }
  }
  else
#endif
#ifdef USE_DIRECTML
      if (executionDevice == "DirectML")
  {
    try
    {
      const OrtApi &ortApi = Ort::GetApi();
      const OrtDmlApi *ortDmlApi = nullptr;
      Ort::ThrowOnError(ortApi.GetExecutionProviderApi(
          "DML", ORT_API_VERSION, reinterpret_cast<const void **>(&ortDmlApi)));

      sessionOptions.DisableMemPattern();
      sessionOptions.SetExecutionMode(ORT_SEQUENTIAL);

      Ort::ThrowOnError(ortDmlApi->SessionOptionsAppendExecutionProvider_DML(
          sessionOptions, executionDeviceId));
      log("DirectML execution provider added (device " +
          std::to_string(executionDeviceId) + ")");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add DirectML provider: " + std::string(e.what()));
      log("Falling back to CPU");
      sessionOptions = createCpuFallbackSessionOptions();
    }
  }
  else
#endif
      if (executionDevice == "CoreML")
  {
    try
    {
      sessionOptions.AppendExecutionProvider("CoreML",
                                             {{"MLComputeUnits", "ALL"}});
      log("CoreML execution provider added");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add CoreML provider: " + std::string(e.what()));
      log("Falling back to CPU");
      sessionOptions = createCpuFallbackSessionOptions();
    }
  }
#ifdef USE_TENSORRT
  else if (executionDevice == "TensorRT")
  {
    try
    {
      OrtTensorRTProviderOptions trtOptions{};
      sessionOptions.AppendExecutionProvider_TensorRT(trtOptions);
      log("TensorRT execution provider added");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add TensorRT provider: " + std::string(e.what()));
      log("Falling back to CPU");
      sessionOptions = createCpuFallbackSessionOptions();
    }
  }
#endif
  // CPU is the default fallback

  return sessionOptions;
}
#endif
