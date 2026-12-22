#pragma once

#include <algorithm>
#include <cmath>

namespace StereoRender
{
inline float projection(const float* reference, const float* channel, int samples)
{
    double energy = 0.0;
    double shared = 0.0;
    double channelEnergy = 0.0;
    for (int i = 0; i < samples; ++i)
    {
        const double r = reference[i];
        const double c = channel[i];
        energy += r * r;
        shared += r * c;
        channelEnergy += c * c;
    }
    if (energy <= 1e-12)
        return 0.0f;
    // Guard gain on very weak reference regions while preserving polarity.
    const double bound = std::min(2.0, std::sqrt(channelEnergy / energy));
    return static_cast<float>(std::clamp(shared / energy, -bound, bound));
}

inline float replaceSharedSignal(float source, float reference, float tuned, float projectionGain)
{
    return source + projectionGain * (tuned - reference);
}
}
