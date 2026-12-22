#pragma once

#include "../JuceHeader.h"
#include <optional>

namespace AudioResampler {

// High-quality, band-limited sample-rate conversion for complete buffers.
// This function may allocate and must not be called from the audio thread.
juce::AudioBuffer<float>
resample(const juce::AudioBuffer<float> &input, double sourceSampleRate,
         double targetSampleRate, int targetNumSamples = -1);

// Rebuild a localized edit using the previous source and host-rate cache.
// An empty result means the previous cache already matches the source.
std::optional<juce::AudioBuffer<float>> updateResampled(
    const juce::AudioBuffer<float> &input,
    const juce::AudioBuffer<float> &previousInput,
    const juce::AudioBuffer<float> &previousOutput,
    int sourceRate, int targetRate);

} // namespace AudioResampler
