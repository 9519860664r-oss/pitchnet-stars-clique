#pragma once

#include "../../JuceHeader.h"
#include <algorithm>
#include <cmath>
#include <limits>

// A sleeping FL mixer insert can restart its sample counter at zero while
// its PPQ clock keeps running on the playlist. Recover the missing bars once,
// then advance on the host's integer samples (never round PPQ every block).
class FLStudioTimeline
{
public:
    void breakContinuity() { nextSample = -1; }

    void correct(juce::AudioPlayHead::PositionInfo& position, double rate, int blockSize = 0)
    {
        const auto expected = nextSample;
        const auto lastSize = previousBlockSize;
        nextSample = -1;
        previousBlockSize = blockSize;
        // FL can publish a default BPM before the project starts, or omit
        // both time clocks on Stop. Neither is a tempo change during playback.
        if (!position.getIsPlaying())
        {
            offset = 0;
            tempo = 0.0;
            return;
        }

        const auto bpm = position.getBpm();
        const bool hasTempo = bpm && std::isfinite(*bpm) && *bpm > 0;
        if (hasTempo)
        {
            if (tempo > 0 && std::abs(tempo - *bpm) > 1.0e-6)
                variableTempo = true;
            tempo = *bpm;
        }

        if (!(rate > 0.0) || !std::isfinite(rate))
            return;
        const auto sampleClock = position.getTimeInSamples();
        auto samples = sampleClock;
        if (!samples && offset > 0)
        {
            // Use the same seconds fallback as capture for a missing sample
            // clock, but never infer a new displacement from seconds alone.
            if (auto seconds = position.getTimeInSeconds(); seconds && *seconds >= 0.0 &&
                *seconds * rate < double(std::numeric_limits<juce::int64>::max()))
                samples = std::llround(*seconds * rate);
        }
        if (!samples || *samples < 0)
            return;
        const auto ppq = position.getPpqPosition();
        if (ppq && std::isfinite(*ppq) && *ppq >= 0)
        {
            const auto tolerance = std::max(2.0, std::min(rate * 0.2, double(offset) * 0.25));
            if (*samples == 0 && *ppq == 0)
            {
                offset = 0;
                variableTempo = false;
            }
            else if (variableTempo && offset > 0 && hasTempo)
            {
                // With automation, absolute PPQ times the current beat length
                // can pass the raw sample clock by coincidence. Only compare
                // the interval between readings to detect a clock reset.
                const auto beats = *ppq - previousPpq;
                const auto atOldTempo = beats * 60.0 * rate / previousTempo;
                const auto atNewTempo = beats * 60.0 * rate / tempo;
                const auto elapsed = double(*samples - previousSamples);
                if (elapsed < std::min(atOldTempo, atNewTempo) - tolerance ||
                    elapsed > std::max(atOldTempo, atNewTempo) + tolerance)
                    offset = 0;
            }
            else if (!variableTempo && hasTempo)
            {
                const auto meter = position.getTimeSignature().orFallback(juce::AudioPlayHead::TimeSignature{4, 4});
                if (meter.numerator > 0 && meter.denominator > 0)
                {
                    const auto samplesPerBeat = 60.0 * rate / tempo;
                    const auto bar = 4.0 * meter.numerator / meter.denominator * samplesPerBeat;
                    const auto gap = *ppq * samplesPerBeat - double(*samples);
                    const auto missing = std::round(gap / bar) * bar;
                    // Accept only an unambiguous whole-bar displacement.
                    // Ignore ordinary clock quantisation and PDC differences.
                    // A cold callback far along the song also has a whole-bar
                    // discrepancy when earlier bars used another tempo.  The
                    // instantaneous BPM is not a tempo map.  Acquire a *new*
                    // missing-bar offset only on FL's near-origin restart
                    // signature (within its first bar, including rounding);
                    // after acquisition the same offset can persist far later.
                    const bool nearRestart = double(*samples) <= bar + 2.0;
                    const bool sameOffset = offset > 0 &&
                        std::abs(missing - double(offset)) <= 2.0;
                    if (sampleClock && (nearRestart || sameOffset) &&
                        missing > 0 && missing < double(juce::int64(1) << 52) &&
                        std::abs(gap - missing) <= 2.0)
                        offset = std::llround(missing);
                    else if (std::abs(gap - double(offset)) > tolerance)
                        offset = 0;
                }
            }
            if (hasTempo && offset > 0)
            {
                previousSamples = *samples;
                previousPpq = *ppq;
                previousTempo = tempo;
            }
        }
        if (*samples > std::numeric_limits<juce::int64>::max() - offset)
            return;
        auto corrected = *samples + offset;
        // During an FL export the sample clock can fall one processing tick
        // behind while PPQ and the number of frames actually delivered agree.
        // Trust the continuous integer cursor only with both confirmations.
        // Never infer latency from a block size alone or move a seek/loop.
        if (blockSize > 0 && sampleClock && !variableTempo && hasTempo &&
            ppq && std::isfinite(*ppq) && *ppq >= 0)
        {
            const auto beatSample = *ppq * 60.0 * rate / tempo;
            if (expected > corrected && lastSize > 2 &&
                std::abs(double(expected - corrected) - lastSize) <= 1.0 &&
                std::abs(beatSample - double(expected)) <= 2.0)
                corrected = expected;
            if (std::abs(beatSample - double(corrected)) <= 2.0 &&
                corrected <= std::numeric_limits<juce::int64>::max() - blockSize)
                nextSample = corrected + blockSize;
        }
        if (corrected != *samples)
        {
            position.setTimeInSamples(corrected);
            position.setTimeInSeconds(double(corrected) / rate);
        }
    }

private:
    juce::int64 nextSample = -1;
    int previousBlockSize = 0;
    juce::int64 offset = 0;
    double tempo = 0.0;
    bool variableTempo = false;
    juce::int64 previousSamples = 0;
    double previousPpq = 0.0;
    double previousTempo = 0.0;
};
