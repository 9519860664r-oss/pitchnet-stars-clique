#include "NonAraCaptureController.h"

#include <algorithm>
#include <cmath>

void NonAraCaptureController::prepare(double sampleRate, int numChannels,
                                      int maxCaptureSeconds) {
  const int maxSamples = static_cast<int>(sampleRate * maxCaptureSeconds);

  {
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    preparedChannels = numChannels;
    preparedMaxSamples = maxSamples;
    // Playback-only instances (including duplicated/bounced tracks) need no
    // five-minute recording buffer. Allocate it only when capture is armed.
    captureBuffer = {};
    initializedChunks.clear();
    resetToIdleLocked();
  }
}

void NonAraCaptureController::resetToWaiting(std::uint64_t replacementToken) {
  const juce::SpinLock::ScopedLockType lock(bufferLock);
  captureBuffer.setNotClear();
  captureBuffer.setSize(preparedChannels, preparedMaxSamples);
  ++currentTakeId;
  currentReplacementToken = replacementToken;
  firstHostPosition.reset();
  replacementInterrupted = false;
  completedTake = {};
  // Allocate before recording. Touch audio pages only as samples arrive,
  // and keep skipped timeline chunks implicit.
  initializedChunks.assign((static_cast<size_t>(preparedMaxSamples) +
                            samplesPerChunk - 1) / samplesPerChunk, false);
  capturePosition = 0;
  publishedCapturePosition.store(0);
  holdReason.store(HoldReason::None);
  expectedHostPosition.reset();
  analysisPending.store(false);
  shouldFinalizeFlag.store(false);
  punchOutRequested.store(false);
  state.store(State::WaitingForAudio);
}

void NonAraCaptureController::processBlock(
    const juce::AudioBuffer<float> &input, bool hostIsPlaying,
    std::optional<juce::int64> hostSamplePosition) {
  if (analysisPending.load())
    return;

  auto currentState = state.load();
  int inputStart = 0;

  // An armed capture begins with the first block processed while the host is
  // running. Record silence too: the incoming timeline must remain intact.
  if (currentState == State::WaitingForAudio && hostIsPlaying) {
    if (hostSamplePosition && *hostSamplePosition < 0) {
      if (*hostSamplePosition <= -static_cast<juce::int64>(input.getNumSamples()))
        return;
      inputStart = static_cast<int>(-*hostSamplePosition);
      hostSamplePosition = 0;
    }
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    if (state.load() != State::WaitingForAudio)
      return;
    capturePosition = 0;
    firstHostPosition = hostSamplePosition;
    waitingForOriginAdvance = hostSamplePosition == 0;
    holdReason.store(HoldReason::None);
    expectedHostPosition.reset();
    state.store(State::Capturing);
    shouldFinalizeFlag.store(false);
  }

  currentState = state.load();

  if (currentState != State::Capturing)
    return;

  if (punchOutRequested.load()) {
    shouldFinalizeFlag.store(true);
    return;
  }

  if (hostIsPlaying) {
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    // A bounded take remains armed and passes audio through until transport
    // stops. Never launch analysis or switch to cached playback mid-song.
    if (state.load() != State::Capturing)
      return;
    const auto hold = holdReason.load();
    if (hold != HoldReason::None) {
      if (currentReplacementToken != 0 && hold == HoldReason::Capacity) {
        replacementInterrupted = true;
        shouldFinalizeFlag.store(true);
      }
      return;
    }

    // Some VST3 wrappers report each negative pre-roll block as sample zero.
    // Keep only the latest origin block until the position really advances.
    if (waitingForOriginAdvance && hostSamplePosition == 0 && capturePosition > 0) {
      const int lastChunk = (capturePosition - 1) / samplesPerChunk;
      for (int chunk = 0; chunk <= lastChunk; ++chunk)
        initializedChunks[static_cast<size_t>(chunk)] = false;
      capturePosition = 0;
      publishedCapturePosition.store(0);
      expectedHostPosition.reset();
    } else if (hostSamplePosition != 0) {
      waitingForOriginAdvance = false;
    }

    const int inputSamples = input.getNumSamples() - inputStart;
    const auto gap = hostSamplePosition && expectedHostPosition
        ? *hostSamplePosition - *expectedHostPosition : 0;
    if (currentReplacementToken != 0 &&
        (!firstHostPosition || *firstHostPosition < 0 || !hostSamplePosition || gap > 1)) {
      // A re-record must describe one continuous interval on the DAW timeline.
      replacementInterrupted = true;
      holdReason.store(HoldReason::TimelineJump);
      shouldFinalizeFlag.store(true);
      return;
    }

    if (hostSamplePosition && expectedHostPosition) {
      if (gap < -1) {
        // The host jumped back: FL reached the end of its loop / selection.
        // The take ends there and is analysed straight away, as when the
        // transport stops.
        holdReason.store(HoldReason::TimelineJump);
        shouldFinalizeFlag.store(true);
        return;
      }
      if (gap > 1) {
        // Skipped chunks remain implicit silence. Never clear a whole seek
        // gap on the audio thread.
        const auto space = captureBuffer.getNumSamples() - capturePosition;
        capturePosition += static_cast<int>(std::min<juce::int64>(gap, space));
        publishedCapturePosition.store(capturePosition);
      }
    }
    expectedHostPosition = hostSamplePosition
        ? std::optional<juce::int64>(*hostSamplePosition + inputSamples)
        : std::nullopt;

    int spaceLeft = captureBuffer.getNumSamples() - capturePosition;
    int toCopy = std::min(inputSamples, spaceLeft);

    // Unwritten samples already represent silence, even inside a chunk
    // initialized by an earlier block.
    if (toCopy > 0 && !input.hasBeenCleared()) {
      const int firstChunk = capturePosition / samplesPerChunk;
      const int lastChunk = (capturePosition + toCopy - 1) / samplesPerChunk;
      for (int chunk = firstChunk; chunk <= lastChunk; ++chunk) {
        if (initializedChunks[static_cast<size_t>(chunk)])
          continue;
        const int start = chunk * samplesPerChunk;
        captureBuffer.clear(start, std::min(samplesPerChunk,
                                           captureBuffer.getNumSamples() - start));
        initializedChunks[static_cast<size_t>(chunk)] = true;
      }

      int channelsToCopy =
          std::min(input.getNumChannels(), captureBuffer.getNumChannels());
      for (int ch = 0; ch < channelsToCopy; ++ch)
         captureBuffer.copyFrom(ch, capturePosition, input, ch, inputStart, toCopy);
    }
    if (toCopy > 0) {
      capturePosition += toCopy;
      publishedCapturePosition.store(capturePosition);
    }

    if (capturePosition >= captureBuffer.getNumSamples()) {
      holdReason.store(HoldReason::Capacity);
      if (currentReplacementToken != 0 && toCopy < inputSamples) {
        replacementInterrupted = true;
        shouldFinalizeFlag.store(true);
      }
    }
  } else {
    shouldFinalizeFlag.store(true);
  }
}

bool NonAraCaptureController::finalizeCapture(double hostSampleRate,
                                              FinalizeResult &out) {
  // Publish Complete only after validating the take, so the host-stop path can
  // safely take it before a reconfiguration resets the recording storage.
  const juce::SpinLock::ScopedLockType lock(bufferLock);
  if (state.load() != State::Capturing)
    return false;

  out = {0, 0, hostSampleRate, currentTakeId, currentReplacementToken, firstHostPosition};
  const int minSamples = static_cast<int>(hostSampleRate * minCaptureSeconds);
  if (replacementInterrupted || capturePosition < minSamples) {
    resetToIdleLocked();
    return false;
  }

  out = {captureBuffer.getNumChannels(), capturePosition, hostSampleRate,
         currentTakeId, currentReplacementToken, firstHostPosition};
  completedTake = out;
  analysisPending.store(true);
  shouldFinalizeFlag.store(false);
  state.store(State::Complete);
  return true;
}

juce::AudioBuffer<float>
NonAraCaptureController::copyCapturedAudio(int numSamples) const {
  return copyCapturedAudioRange(0, numSamples);
}

juce::AudioBuffer<float> NonAraCaptureController::copyCapturedAudioRange(
    int startSample, int numSamples) const {
  int start, length, channels;
  std::uint64_t takeId;
  {
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    start = juce::jlimit(0, capturePosition, startSample);
    length = juce::jlimit(0, capturePosition - start, numSamples);
    channels = captureBuffer.getNumChannels();
    takeId = currentTakeId;
  }
  if (length == 0)
    return {};

  juce::AudioBuffer<float> chunk(channels, length);
  for (int offset = 0; offset < length;) {
    // Let the recording thread continue between preview chunks.
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    if (takeId != currentTakeId || start + length > capturePosition)
      return {};
    const int source = start + offset;
    const int count = std::min(length - offset,
                               samplesPerChunk - source % samplesPerChunk);
    if (initializedChunks[static_cast<size_t>(source / samplesPerChunk)]) {
      for (int ch = 0; ch < captureBuffer.getNumChannels(); ++ch)
        chunk.copyFrom(ch, offset, captureBuffer, ch, source, count);
    } else {
      chunk.clear(offset, count);
    }
    offset += count;
  }
  return chunk;
}

juce::AudioBuffer<float> NonAraCaptureController::takeCapturedAudio(
    std::optional<std::uint64_t> takeId, FinalizeResult *metadata) {
  juce::AudioBuffer<float> finishedStorage;
  std::vector<bool> recordedChunks;
  int samples = 0;
  {
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    if (state.load() != State::Complete ||
        (takeId.has_value() && *takeId != currentTakeId))
      return {};
    if (metadata)
      *metadata = completedTake;
    finishedStorage = std::move(captureBuffer);
    recordedChunks = std::move(initializedChunks);
    samples = capturePosition;
    resetToIdleLocked();
  }
  // Gaps were left untouched by the audio thread. Resolve just the part
  // handed to analysis, with no copy and no capture lock held.
  for (int offset = 0; offset < samples; offset += samplesPerChunk)
    if (!recordedChunks[static_cast<size_t>(offset / samplesPerChunk)])
      finishedStorage.clear(offset, std::min(samplesPerChunk, samples - offset));
  // The completed buffer may become part of a long-lived project. Release
  // most of the unused capacity for short takes, outside the capture lock.
  const bool keepStorage = samples >= finishedStorage.getNumSamples() / 2;
  finishedStorage.setSize(finishedStorage.getNumChannels(), samples,
                          true, false, keepStorage);
  return finishedStorage;
}

void NonAraCaptureController::onAnalysisDispatched() {
  takeCapturedAudio();
}

void NonAraCaptureController::releaseDiscardedTake(std::uint64_t takeId) {
  juce::AudioBuffer<float> discardedBuffer;
  {
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    if (takeId != currentTakeId || state.load() != State::Idle)
      return;
    discardedBuffer = std::move(captureBuffer);
    initializedChunks.clear();
  }
}

void NonAraCaptureController::stop() {
  juce::AudioBuffer<float> discardedBuffer;
  {
    const juce::SpinLock::ScopedLockType lock(bufferLock);
    discardedBuffer = std::move(captureBuffer);
    resetToIdleLocked();
  }
}

void NonAraCaptureController::resetToIdleLocked() {
  currentReplacementToken = 0;
  capturePosition = 0;
  publishedCapturePosition.store(0);
  holdReason.store(HoldReason::None);
  expectedHostPosition.reset();
  waitingForOriginAdvance = false;
  analysisPending.store(false);
  shouldFinalizeFlag.store(false);
  punchOutRequested.store(false);
  state.store(State::Idle);
}
