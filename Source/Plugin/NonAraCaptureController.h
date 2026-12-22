#pragma once

#include "../JuceHeader.h"
#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

class NonAraCaptureController {
public:
  enum class State { Idle, WaitingForAudio, Capturing, Complete };

  enum class HoldReason { None, Capacity, TimelineJump };
  HoldReason getHoldReason() const { return holdReason.load(); }

  struct FinalizeResult {
    int numChannels = 0;
    int numSamples = 0;
    double sampleRate = 44100.0;
    std::uint64_t takeId = 0;
    std::uint64_t replacementToken = 0;
    std::optional<juce::int64> startSample;
  };

  void prepare(double sampleRate, int numChannels, int maxCaptureSeconds);

  // Called when arming on the message thread, or during host preparation.
  // Allocates capture storage; never call from processBlock().
  void resetToWaiting(std::uint64_t replacementToken = 0);

  // Called from audio thread
  void processBlock(const juce::AudioBuffer<float> &input, bool hostIsPlaying,
                    std::optional<juce::int64> hostSamplePosition = std::nullopt);

  // Called from audio thread
  bool shouldFinalize() const { return shouldFinalizeFlag.load(); }

  // Called from the audio thread, or from a non-audio thread when the host has
  // stopped processing. Safe to race: exactly one caller wins the take.
  bool finalizeCapture(double hostSampleRate, FinalizeResult &out);

  // Called from message thread
  juce::AudioBuffer<float> copyCapturedAudio(int numSamples) const;
  juce::AudioBuffer<float> copyCapturedAudioRange(int startSample,
                                                  int numSamples) const;
  juce::AudioBuffer<float>
  takeCapturedAudio(std::optional<std::uint64_t> takeId = std::nullopt,
                    FinalizeResult *metadata = nullptr);
  int getCapturedSampleCount() const { return publishedCapturePosition.load(); }

  // Called from message thread after the captured audio has been copied out and
  // dispatched for analysis.
  void onAnalysisDispatched();

  // Called from audio thread (or message thread when safe) to stop capturing.
  void stop();
  void releaseDiscardedTake(std::uint64_t takeId);

  // Punch out: Transfer pressed again during playback ends the take
  // at the next block and keeps what was recorded.
  void requestPunchOut() { punchOutRequested.store(true); }

  bool isAnalysisPending() const { return analysisPending.load(); }
  State getState() const { return state.load(); }

  void setAudioThreshold(float t) { audioThreshold = t; }
  void setMinCaptureSeconds(double seconds) { minCaptureSeconds = seconds; }

private:
  static constexpr int samplesPerChunk = 4096;
  std::atomic<State> state{State::Idle};

  mutable juce::SpinLock bufferLock;

  juce::AudioBuffer<float> captureBuffer;
  std::vector<bool> initializedChunks;
  int preparedChannels = 0;
  int preparedMaxSamples = 0;
  int capturePosition = 0;
  std::uint64_t currentTakeId = 0;
  std::uint64_t currentReplacementToken = 0;
  std::optional<juce::int64> firstHostPosition;
  bool replacementInterrupted = false;
  FinalizeResult completedTake;
  std::atomic<int> publishedCapturePosition{0};
  std::atomic<HoldReason> holdReason{HoldReason::None};
  std::optional<juce::int64> expectedHostPosition;
  bool waitingForOriginAdvance = false;

  std::atomic<bool> analysisPending{false};
  std::atomic<bool> shouldFinalizeFlag{false};
  std::atomic<bool> punchOutRequested{false};

  float audioThreshold = 0.001f;
  double minCaptureSeconds = 0.5;

  void resetToIdleLocked();
};
