#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

// Positions and full crossfade widths are fractions of the output note.
struct EdgePitch
{
    float leftScale = 1.0f, rightScale = 1.0f;
    float leftBoundary = 0.2f, rightBoundary = 0.8f;
    float leftFade = 0.16f, rightFade = 0.16f;

    bool operator==(const EdgePitch& other) const
    {
        return leftScale == other.leftScale && rightScale == other.rightScale &&
               leftBoundary == other.leftBoundary && rightBoundary == other.rightBoundary &&
               leftFade == other.leftFade && rightFade == other.rightFade;
    }
    bool operator!=(const EdgePitch& other) const { return !(*this == other); }
    bool active() const { return leftScale != 1.0f || rightScale != 1.0f; }

    void normalize()
    {
        if (!std::isfinite(leftScale)) leftScale = 1.0f;
        if (!std::isfinite(rightScale)) rightScale = 1.0f;
        if (!std::isfinite(leftBoundary)) leftBoundary = 0.2f;
        if (!std::isfinite(rightBoundary)) rightBoundary = 0.8f;
        if (!std::isfinite(leftFade)) leftFade = 0.16f;
        if (!std::isfinite(rightFade)) rightFade = 0.16f;
        leftBoundary = std::clamp(leftBoundary, 0.01f, 0.97f);
        rightBoundary = std::clamp(rightBoundary, leftBoundary + 0.02f, 0.99f);
        leftFade = std::clamp(leftFade, 0.01f, 2 * leftBoundary);
        rightFade = std::clamp(rightFade, 0.01f, 2 * (1 - rightBoundary));
        const float available = 2 * (rightBoundary - leftBoundary);
        if (leftFade + rightFade > available)
        {
            const float ratio = (available - 0.02f) / (leftFade + rightFade - 0.02f);
            leftFade = 0.01f + (leftFade - 0.01f) * ratio;
            rightFade = available - leftFade;
        }
    }

    static float smooth(float x)
    {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }

    float weight(float t, bool left) const
    {
        const float distance = left ? leftBoundary - t : t - rightBoundary;
        return smooth(0.5f + distance / (left ? leftFade : rightFade));
    }

    void apply(std::vector<float>& delta) const
    {
        if (!active() || delta.size() < 3) return;
        const float last = static_cast<float>(delta.size() - 1);
        // Preserve both joins with neighbouring notes even under inversion.
        const float attack = std::min(0.10f, leftBoundary * 0.5f);
        const float release = std::min(0.10f, (1.0f - rightBoundary) * 0.5f);
        for (size_t i = 1; i + 1 < delta.size(); ++i)
        {
            const float t = static_cast<float>(i) / last;
            const float change = (leftScale - 1) * weight(t, true) * smooth(t / attack)
                               + (rightScale - 1) * weight(t, false) * smooth((1 - t) / release);
            delta[i] *= 1.0f + change;
        }
    }
};
