#include "AudioResampler.h"
#include "AudioChangeBounds.h"

#include <CDSPResampler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace AudioResampler {
namespace {

constexpr int maxInputBlockSize = 65536;
constexpr double transitionBandPercent = 2.5;

int calculateOutputLength(int inputSamples, double sourceSampleRate,
                          double targetSampleRate) {
  const double length = static_cast<double>(inputSamples) * targetSampleRate /
                        sourceSampleRate;
  if (!std::isfinite(length) || length <= 0.0 ||
      length > static_cast<double>(std::numeric_limits<int>::max()))
    return 0;

  return std::max(1, static_cast<int>(std::llround(length)));
}

} // namespace

juce::AudioBuffer<float>
resample(const juce::AudioBuffer<float> &input, double sourceSampleRate,
         double targetSampleRate, int targetNumSamples) {
  const int channels = input.getNumChannels();
  const int inputSamples = input.getNumSamples();
  if (channels <= 0 || inputSamples <= 0)
    return input;

  if (!std::isfinite(sourceSampleRate) || sourceSampleRate <= 0.0 ||
      !std::isfinite(targetSampleRate) || targetSampleRate <= 0.0)
    return input;

  const int outputSamples =
      targetNumSamples >= 0
          ? targetNumSamples
          : calculateOutputLength(inputSamples, sourceSampleRate,
                                  targetSampleRate);
  if (outputSamples <= 0)
    return {};

  if (juce::approximatelyEqual(sourceSampleRate, targetSampleRate) &&
      outputSamples == inputSamples)
    return input;

  juce::AudioBuffer<float> output(channels, outputSamples);
  const int blockSize = std::max(1, std::min(inputSamples, maxInputBlockSize));

  for (int channel = 0; channel < channels; ++channel) {
    r8b::CDSPResampler24 converter(sourceSampleRate, targetSampleRate,
                                   blockSize, transitionBandPercent);
    // The pinned r8brain float overload reads the input into its own bounded
    // double scratch before processing. Its signature predates const support.
    auto *source = const_cast<float *>(input.getReadPointer(channel));
    converter.oneshot(source, inputSamples,
                      output.getWritePointer(channel), outputSamples);
  }

  return output;
}

std::optional<juce::AudioBuffer<float>> updateResampled(
    const juce::AudioBuffer<float> &input,
    const juce::AudioBuffer<float> &previousInput,
    const juce::AudioBuffer<float> &previousOutput,
    int sourceRate, int targetRate) {
  const int samples = input.getNumSamples();
  const int channels = input.getNumChannels();
  if (samples != previousInput.getNumSamples() ||
      channels != previousInput.getNumChannels() ||
      channels != previousOutput.getNumChannels() ||
      channels > 2 || sourceRate <= 0 || targetRate <= 0 ||
      previousOutput.getNumSamples() != calculateOutputLength(samples, sourceRate, targetRate))
    return resample(input, sourceRate, targetRate);


  // A rebind of the very same source snapshot cannot contain any PCM changes.
  // Shape/rate/output validity was checked above, before taking this path.
  if (&input == &previousInput)
    return std::nullopt;

  const auto [first, last] = detail::changedSampleBounds<4096>(
      samples, [&](int start, int count) {
        for (int ch = 0; ch < channels; ++ch)
          if (std::memcmp(input.getReadPointer(ch, start),
                          previousInput.getReadPointer(ch, start),
                          static_cast<size_t>(count) * sizeof(float)) != 0)
            return false;
        return true;
      });
  if (first >= last)
    return std::nullopt;

  const double ratio = static_cast<double>(sourceRate) / targetRate;
  if (ratio > 8.0 || ratio < 0.125)
    return resample(input, sourceRate, targetRate);

  // Both the affected output and the input history are padded. Align the
  // window to the rational sample-rate grid so restarting SRC keeps its phase.
  const int period = sourceRate / std::gcd(sourceRate, targetRate);
  const int guard = static_cast<int>(16384 * std::max(1.0, ratio));
  const int affectedFirst = std::max(0, first - guard);
  const int affectedLast = last + std::min(guard, samples - last);
  const int readFirst = std::max(0, affectedFirst - guard) / period * period;
  const int readLast = affectedLast + std::min(guard, samples - affectedLast);
  if (readLast - readFirst > samples / 2)
    return resample(input, sourceRate, targetRate);

  float *inputChannels[2];
  for (int ch = 0; ch < channels; ++ch)
    inputChannels[ch] = const_cast<float *>(input.getReadPointer(ch, readFirst));
  const juce::AudioBuffer<float> inputWindow(inputChannels, channels, readLast - readFirst);
  auto outputWindow = resample(inputWindow, sourceRate, targetRate);
  const auto toOutput = [sourceRate, targetRate](int sample) {
    const auto scaled = static_cast<juce::int64>(sample) * targetRate;
    return static_cast<int>((scaled + sourceRate / 2) / sourceRate);
  };
  const int start = toOutput(affectedFirst);
  const int end = toOutput(affectedLast);
  const int offset = start - toOutput(readFirst);
  if (offset < 0 || end > previousOutput.getNumSamples() ||
      end - start > outputWindow.getNumSamples() - offset)
    return resample(input, sourceRate, targetRate);

  juce::AudioBuffer<float> output(previousOutput);
  for (int ch = 0; ch < channels; ++ch)
    output.copyFrom(ch, start, outputWindow, ch, offset, end - start);
  return output;
}

} // namespace AudioResampler
