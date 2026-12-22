#pragma once

#include "../JuceHeader.h"

// Pitch and note models take mono input. Use the most audible source channel
// without mixing away an out-of-phase vocal or modifying the stored stereo WAV.
inline int selectAnalysisChannel(const juce::AudioBuffer<float>& audio,
                                 int start = 0, int length = -1)
{
    start = juce::jlimit(0, audio.getNumSamples(), start);
    const int available = audio.getNumSamples() - start;
    const int samples = length < 0 ? available : std::min(length, available);
    if (samples == 0 || audio.getNumChannels() < 2)
        return 0;

    int bestChannel = 0;
    float bestLevel = audio.getRMSLevel(0, start, samples);
    for (int channel = 1; channel < audio.getNumChannels(); ++channel)
    {
        const float level = audio.getRMSLevel(channel, start, samples);
        if (level > bestLevel)
        {
            bestChannel = channel;
            bestLevel = level;
        }
    }
    return bestChannel;
}
