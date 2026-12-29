#include "RealtimePitchProcessor.h"
#include "../Utils/AudioResampler.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

RealtimePitchProcessor::RealtimePitchProcessor() = default;

RealtimePitchProcessor::~RealtimePitchProcessor() {
  invalidateGeneration.fetch_add(1);
  waitForPendingUpdate();
}

void RealtimePitchProcessor::waitForPendingUpdate() {
  const juce::ScopedLock sl(computeThreadLock);
  if (computeThread && computeThread->joinable())
    computeThread->join();
  computeThread.reset();
  collectRetiredCaches();
}

void RealtimePitchProcessor::collectRetiredCaches() {
  const juce::CriticalSection::ScopedTryLockType sl(bufferLock);
  if (!sl.isLocked() || cacheReaders.load() != 0)
    return;

  if (publishedCache && publishedCache->previous &&
      completedFadeRevision.load() == publishedCache->revision) {
    // A reader can enter immediately after the zero check. Never reset a
    // shared_ptr in its view. Publish the same revision without the outgoing
    // buffer and recheck readers *after* switching the pointer in installCache.
    auto currentOnly = std::make_unique<PlaybackCache>(*publishedCache);
    currentOnly->previous.reset();
    installCache(std::move(currentOnly));
  } else {
    retiredCaches.clear();
  }
}

void RealtimePitchProcessor::setProject(Project *proj) {
  {
    const juce::ScopedLock sl(bufferLock);
    project = proj;
    projectSnapshot.reset();
  }
  invalidate();
}

void RealtimePitchProcessor::setProjectSnapshot(std::shared_ptr<const Project> snapshot) {
  {
    const juce::ScopedLock sl(bufferLock);
    projectSnapshot = std::move(snapshot);
    project = projectSnapshot.get();
  }
  invalidate();
}

void RealtimePitchProcessor::detachProject(Project *proj) {
  const juce::ScopedLock sl(bufferLock);
  // The published cache and its in-flight replacement own their audio.
  if (project == proj) {
    project = nullptr;
    projectSnapshot.reset();
  }
}

void RealtimePitchProcessor::prepareToPlay(double sr, int) {
  // Serialise host-rate changes with invalidate() selecting a resampling rate.
  const juce::ScopedLock workerLock(computeThreadLock);
  const bool sampleRateChanged = !juce::approximatelyEqual(sampleRate, sr);
  bool hasProject = false;
  {
    const juce::ScopedLock sl(bufferLock);
    hasProject = project != nullptr;
    if (sampleRateChanged) {
      // A cache at the previous host rate cannot be played or crossfaded with
      // its replacement: their sample indices describe different times.
      invalidateGeneration.fetch_add(1);
      publishProcessedBuffer({});
      resampledSource.reset();
    }
  }
  sampleRate = sr;
  position.store(0.0);
  readPosition = 0;
  readPositionValid = false;

  // A project may be attached before the host reveals its actual sample rate.
  // Rebuild the cache so its sample positions match the new host timeline.
  if (sampleRateChanged && hasProject)
    invalidate();
}

bool RealtimePitchProcessor::processBlock(
    juce::AudioBuffer<float> &input, juce::AudioBuffer<float> &output,
    const juce::AudioPlayHead::PositionInfo *posInfo) {
  const PlaybackBlock playback(*this);
  return renderBlock(input, output, posInfo, playback.cache);
}

RealtimePitchProcessor::PlaybackBlock::PlaybackBlock(RealtimePitchProcessor &owner)
    : processor(owner) {
  ++processor.cacheReaders;
  cache = processor.activeCache.load();
}

RealtimePitchProcessor::PlaybackBlock::~PlaybackBlock() {
  --processor.cacheReaders;
}

const ReplaceRanges::List *RealtimePitchProcessor::PlaybackBlock::ranges() const {
  return cache ? cache->ranges.get() : nullptr;
}

void RealtimePitchProcessor::PlaybackBlock::classifyMask(
    const juce::AudioPlayHead::PositionInfo &pos, int length) {
  mix = Mix::wet;
  const auto *mask = ranges();
  if (!mask || mask->empty() || length == 0)
    return;
  // Keep the host's exact mask time. The waveform cursor can independently
  // compensate for a sample of host jitter, including across scratch slices.
  rate = processor.sampleRate > 0.0 ? processor.sampleRate : 44100.0;
  if (auto samples = pos.getTimeInSamples())
    blockStart = static_cast<double>(*samples) / rate;
  else if (auto seconds = pos.getTimeInSeconds())
    blockStart = *seconds;
  else
    return;

  const double blockEnd = blockStart + (length - 1) / rate;
  const auto first = std::lower_bound(mask->begin(), mask->end(), blockStart,
      [](const auto &range, double start) { return range.second + fade <= start; });
  if (first == mask->end() || first->first - fade > blockEnd)
    mix = Mix::dry;
  else if (!(blockStart >= first->first && blockEnd <= first->second)) {
    firstRange = static_cast<std::size_t>(first - mask->begin());
    mix = Mix::fadeEdges;
  }
}

bool RealtimePitchProcessor::PlaybackBlock::render(
    juce::AudioBuffer<float> &block, juce::AudioBuffer<float> &dry,
    const juce::AudioPlayHead::PositionInfo &pos, float dryWetPercent, bool tracePlayback) {
  if (dry.getNumSamples() < block.getNumSamples() ||
      dry.getNumChannels() < block.getNumChannels())
    return false;
  classifyMask(pos, block.getNumSamples());
  // Trace compares the final output against the input even at 100% wet.
  const bool maySkipDry = !tracePlayback && dryWetPercent == 100.0f && mix == Mix::wet &&
                          (pos.getTimeInSamples() || pos.getTimeInSeconds());
  return processor.renderBlock(block, block, &pos, cache, &dry, maySkipDry);
}

void RealtimePitchProcessor::PlaybackBlock::applyReplaceMask(
    juce::AudioBuffer<float> &block, const juce::AudioBuffer<float> &dry) const {
  if (mix == Mix::wet)
    return;
  const int n = block.getNumSamples();
  const int channels = std::min(block.getNumChannels(), dry.getNumChannels());
  if (mix == Mix::dry) {
    for (int ch = 0; ch < channels; ++ch)
      block.copyFrom(ch, 0, dry, ch, 0, n);
    return;
  }
  const auto &mask = *ranges();
  ReplaceRanges::FadeCursor cursor(mask.begin() + static_cast<std::ptrdiff_t>(firstRange),
                                   mask.end(), fade);
  for (int i = 0; i < n; ++i) {
    const double t = blockStart + i / rate;
    const double wet = cursor.wetAt(t);
    if (wet >= 1.0)
      continue;
    const float w = static_cast<float>(wet);
    for (int ch = 0; ch < channels; ++ch) {
      auto *out = block.getWritePointer(ch);
      out[i] = out[i] * w + dry.getSample(ch, i) * (1.0f - w);
    }
  }
}

bool RealtimePitchProcessor::renderBlock(
    juce::AudioBuffer<float> &input, juce::AudioBuffer<float> &output,
    const juce::AudioPlayHead::PositionInfo *posInfo, const PlaybackCache *cache,
    juce::AudioBuffer<float> *dry, bool maySkipDry) {
  // Resolve the host playback position as an exact integer sample index.
  // Do NOT round-trip through seconds (samples -> seconds -> samples): the
  // float truncation that introduces makes the read pointer advance by
  // blockSize +/- 1 at a large fraction of block boundaries, producing a
  // one-sample skip or repeat each time, i.e. an audible click train.
  juce::int64 hostPos = 0;
  bool haveHostPos = false;
  if (posInfo) {
    if (auto time = posInfo->getTimeInSamples()) {
      hostPos = *time;
      haveHostPos = true;
    } else if (auto seconds = posInfo->getTimeInSeconds()) {
      hostPos = static_cast<juce::int64>(std::llround(*seconds * sampleRate));
      haveHostPos = true;
    }
  }
  position.store(haveHostPos ? static_cast<double>(hostPos) / sampleRate : 0.0);

  // The continuous read cursor below is only meaningful for streaming playback
  // (contiguous blocks advancing through the timeline). One-shot renders such
  // as note preview call processBlock with isPlaying == false and an output
  // buffer sized to the whole requested range; they must read from exactly the
  // requested position and must not consult or advance the streaming cursor.
  const bool hostPlaying = posInfo && posInfo->getIsPlaying();

  const auto passThrough = [&] {
    if (&input != &output)
      output.makeCopyOf(input);
    return false;
  };
  if (cache == nullptr) {
    readPositionValid = false; // resync to host when playback resumes
    return passThrough();
  }
  const auto &processedBuffer = *cache->current;
  if (playingCacheRevision != cache->revision) {
    playingCacheRevision = cache->revision;
    swapFadeRemaining = cache->previous ? kBufferSwapFadeSamples : 0;
  }

  const int numSamples = output.getNumSamples();
  const int numChannels = output.getNumChannels();

  juce::int64 posSamples;
  if (!hostPlaying) {
    // One-shot render (e.g. preview): honor the exact requested position and
    // do not disturb the streaming cursor. Invalidate it so streaming resyncs
    // cleanly when real playback resumes.
    posSamples = haveHostPos ? hostPos : (readPositionValid ? readPosition : 0);
    readPositionValid = false;
  } else {
    // Follow the host position contiguously. During normal playback the host
    // advances by exactly numSamples per block, so we keep our own integer read
    // cursor and only resync to the host on a genuine jump (seek/loop). This
    // keeps the read pointer sample-accurate and free of boundary clicks even
    // if the host's reported time has sub-sample jitter.
    const juce::int64 resyncTolerance = 1;
    if (!haveHostPos) {
      posSamples = readPositionValid ? readPosition : 0;
    } else if (!readPositionValid ||
               std::llabs(hostPos - readPosition) > resyncTolerance) {
      posSamples = hostPos; // first block, seek, or loop
    } else {
      posSamples = readPosition; // contiguous playback: ignore host jitter
    }
    readPosition = posSamples + numSamples;
    readPositionValid = true;
  }

  // Read the immutable cache without taking the publisher's lock.
  {
    if (posSamples < 0 || posSamples >= processedBuffer.getNumSamples())
      return passThrough();
    const int available =
        processedBuffer.getNumSamples() - static_cast<int>(posSamples);

    int toCopy = std::min(numSamples, available);
    int channelsToCopy =
        std::min(numChannels, processedBuffer.getNumChannels());

    // Decide only after the actual cursor is known. A tail, channel mismatch
    // or a partially dry mix keeps the original input available.
    if (dry && (!maySkipDry || toCopy < numSamples || channelsToCopy < numChannels))
      for (int ch = 0; ch < numChannels; ++ch)
        dry->copyFrom(ch, 0, input, ch, 0, numSamples);

    for (int ch = 0; ch < channelsToCopy; ++ch) {
      output.copyFrom(ch, 0, processedBuffer, ch, static_cast<int>(posSamples),
                      toCopy);
      // Past the end of the take the track goes on as it came in.
      if (toCopy < numSamples && &input != &output)
        output.copyFrom(ch, toCopy, input, ch, toCopy, numSamples - toCopy);
    }

    for (int ch = channelsToCopy; ch < numChannels; ++ch)
      output.clear(ch, 0, numSamples);

    // Ramp out of the cache this render replaced. Both caches describe the
    // same timeline and are identical outside the re-rendered region, so the
    // ramp is linear (smoothstep-weighted) and leaves untouched audio
    // bit-exact; an equal-power fade would sum to sqrt(2) on correlated
    // content and add an audible level bump at every commit.
    if (swapFadeRemaining > 0) {
      const auto &previousProcessedBuffer = *cache->previous;
      const int previousAvailable =
          previousProcessedBuffer.getNumSamples() - static_cast<int>(posSamples);
      const int fadeCount =
          std::min({swapFadeRemaining, toCopy, std::max(0, previousAvailable)});
      const int fadeChannels = fadeCount > 0
                                   ? std::min(channelsToCopy, previousProcessedBuffer.getNumChannels())
                                   : 0;
      const float fadeTotal = static_cast<float>(kBufferSwapFadeSamples);

      for (int ch = 0; ch < fadeChannels; ++ch) {
        const float *outgoing = previousProcessedBuffer.getReadPointer(
            ch, static_cast<int>(posSamples));
        float *blended = output.getWritePointer(ch);
        for (int sample = 0; sample < fadeCount; ++sample) {
          const float t = juce::jlimit(
              0.0f, 1.0f,
              static_cast<float>(kBufferSwapFadeSamples - swapFadeRemaining +
                                 sample) /
                  fadeTotal);
          const float weight = t * t * (3.0f - 2.0f * t);
          blended[sample] =
              outgoing[sample] + weight * (blended[sample] - outgoing[sample]);
        }
      }

      swapFadeRemaining = std::max(0, swapFadeRemaining - toCopy);
      if (swapFadeRemaining == 0)
        completedFadeRevision.store(cache->revision);
    }
  }

  return true;
}

void RealtimePitchProcessor::publishProcessedBuffer(
    std::shared_ptr<const juce::AudioBuffer<float>> buffer,
    ReplaceRanges::List ranges) {
  std::unique_ptr<PlaybackCache> replacement;
  if (buffer && buffer->getNumSamples() > 0 && buffer->getNumChannels() > 0) {
    const bool sameRanges = publishedCache &&
        (publishedCache->ranges ? *publishedCache->ranges == ranges : ranges.empty());
    if (sameRanges && publishedCache->current == buffer)
      return;
    replacement = std::make_unique<PlaybackCache>();
    replacement->current = std::move(buffer);
    if (sameRanges) {
      replacement->ranges = publishedCache->ranges;
      replacement->previous = publishedCache->current;
    } else if (!ranges.empty()) {
      replacement->ranges =
          std::make_shared<const ReplaceRanges::List>(std::move(ranges));
    }
    replacement->revision = ++nextCacheRevision;
  }
  installCache(std::move(replacement));
}

void RealtimePitchProcessor::installCache(std::unique_ptr<PlaybackCache> replacement) {
  if (publishedCache)
    retiredCaches.push_back(std::move(publishedCache));
  publishedCache = std::move(replacement);
  activeCache.store(publishedCache.get());
  if (cacheReaders.load() == 0)
    retiredCaches.clear();
}

void RealtimePitchProcessor::invalidate() {
  const juce::ScopedLock workerLock(computeThreadLock);
  // Deliberately does NOT clear `ready`. Keep serving the existing cache until
  // its replacement is built, then hand over with a ramp in processBlock().
  // Dropping to passthrough here means every resynthesis commit that lands
  // during playback cuts to the dry input and back.
  const auto generation = invalidateGeneration.fetch_add(1) + 1;

  std::shared_ptr<const juce::AudioBuffer<float>> waveformSnapshot;
  ReplaceRanges::List ranges;
  int srcSampleRate = 0;
  {
    const juce::ScopedLock sl(bufferLock);
    if (project) {
      const auto &audioData = project->getAudioData();
      if (projectSnapshot) {
        waveformSnapshot = std::shared_ptr<const juce::AudioBuffer<float>>(
            projectSnapshot, &audioData.waveform);
      } else {
        auto owned = std::make_shared<juce::AudioBuffer<float>>();
        owned->makeCopyOf(audioData.waveform);
        waveformSnapshot = std::move(owned);
      }
      srcSampleRate = audioData.sampleRate;
      ranges = ReplaceRanges::normalize(project->getReplaceRanges());
    }
  }

  if (!waveformSnapshot || waveformSnapshot->getNumSamples() <= 0 ||
      waveformSnapshot->getNumChannels() <= 0) {
    const juce::ScopedLock sl(bufferLock);
    publishProcessedBuffer({});
    resampledSource.reset();
    return;
  }

  // Use the already-synthesized waveform from project (updated by
  // resynthesizeIncremental) This avoids duplicate synthesis and ensures
  // consistency with standalone mode
  const int dstSampleRate = static_cast<int>(sampleRate);

  if (srcSampleRate == dstSampleRate || srcSampleRate <= 0) {
    // No resampling needed
    const juce::ScopedLock sl(bufferLock);
    publishProcessedBuffer(std::move(waveformSnapshot), std::move(ranges));
    resampledSource.reset();
  } else {
    // Build the host-rate cache in the background. Chaining ownership of the
    // previous worker keeps destruction safe without blocking the caller.
    auto previousWorker = std::move(computeThread);
    computeThread = std::make_unique<std::thread>(
        [this, generation, waveform = std::move(waveformSnapshot),
         srcSampleRate, dstSampleRate, ranges = std::move(ranges),
         previous = std::move(previousWorker)]() mutable {
          if (previous && previous->joinable())
            previous->join();
          if (invalidateGeneration.load() != generation)
            return;

          std::shared_ptr<const juce::AudioBuffer<float>> oldSource, oldOutput;
          {
            const juce::ScopedLock sl(bufferLock);
            if (resampledSource && publishedCache &&
                resampledSourceRate == srcSampleRate && resampledTargetRate == dstSampleRate) {
              oldSource = resampledSource;
              oldOutput = publishedCache->current;
            }
          }
          auto resampled = oldSource
              ? AudioResampler::updateResampled(*waveform, *oldSource, *oldOutput,
                                                 srcSampleRate, dstSampleRate)
              : std::optional{AudioResampler::resample(*waveform, srcSampleRate, dstSampleRate)};
          const juce::ScopedLock sl(bufferLock);
          if (invalidateGeneration.load() != generation)
            return;
          const auto output = resampled
              ? std::make_shared<const juce::AudioBuffer<float>>(std::move(*resampled))
              : oldOutput;
          publishProcessedBuffer(output, std::move(ranges));
          resampledSource = waveform->getNumSamples() >= 131072 && waveform->getNumChannels() <= 2
              ? std::move(waveform)
              : nullptr;
          resampledSourceRate = srcSampleRate;
          resampledTargetRate = dstSampleRate;
        });
  }
}
