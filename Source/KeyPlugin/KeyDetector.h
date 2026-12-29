#pragma once

#include <juce_dsp/juce_dsp.h>

#include "KeyNet.h"

#include <array>
#include <functional>
#include <vector>

/**
 * Finds the key, the tuning (A4) and out-of-tune notes of a beat.
 *
 * push() may be fed in blocks of any size; analyse() looks at everything
 * heard since reset(). Not thread-safe: use both from one worker thread.
 *
 * How: spectral peaks of long frames (0.74 s, so 808s resolve) are folded
 * into notes around the beat's own tuning. A small network (KeyNet) reads those
 * notes and scores the 24 keys for every 0.74 s. All steps together name the
 * key; followed through time they tell where the key changes.
 */
class KeyDetector
{
public:
    static constexpr float kMinSeconds = 4.0f;

    struct Key
    {
        int root = 0; // 0 = C ... 11 = B
        bool minor = false;
        float probability = 0.0f;
    };
    struct NoteTuning
    {
        bool heard = false;  // enough of it to measure
        float cents = 0.0f;  // away from the beat's own tuning
        float share = 0.0f;  // of the whole beat, 0..1
    };
    /** A stretch of the track in one key. */
    struct Part
    {
        double seconds = 0.0; // where it begins, on the time given to setTime()
        int root = 0;
        bool minor = false;
        double length = 0.0;
    };

    struct Result
    {
        bool valid = false;
        std::array<Key, 24> keys{};  // most likely first
        double referenceHz = 440.0;  // A4 of the beat
        std::array<NoteTuning, 12> notes{}; // C first
        double seconds = 0.0;
        /** In order of time; one part when the key never changes. Empty when
            no time is known. */
        std::vector<Part> parts;
    };

    KeyDetector();

    void prepare(double sampleRate);
    void reset();
    /** The project time of the next sample pushed; NaN when it has none.
        Time runs on by itself until the next call. */
    void setTime(double seconds) { clock = seconds - secondsHeard(); }
    void push(const float* mono, int numSamples);
    /** `cancelled` lets a long first look be given up. */
    Result analyse(const std::function<bool()>& cancelled = {});
    double secondsHeard() const { return static_cast<double>(decimated) / rate; }

private:
    static constexpr int kOrder = 13, kSize = 1 << kOrder, kHop = kSize / 4;
    // The strongest come first; tuning is measured on those alone.
    static constexpr int kPeaksPerFrame = 60, kTuningPeaks = 30;
    // Older frames are dropped after this many (about 15 minutes).
    static constexpr int kMaxFrames = 4800, kDroppedFrames = 1200;

    struct Peak
    {
        float hz, level, cents;
        bool plain; // not the 3rd, 5th... harmonic of a lower peak
    };
    struct Frame
    {
        std::vector<Peak> peaks;
        double seconds; // its middle, or NaN
    };
    void frame();
    /** Brings `steps` up to date with `frames`. */
    bool readNotes(float tuning, float reference, const std::function<bool()>& cancelled);
    std::vector<Part> findParts() const;

    juce::dsp::FFT fft{kOrder};
    std::vector<float> window, scratch, history;
    std::vector<float> taps, line; // decimation filter
    int linePos = 0, factor = 4, phase = 0;
    double rate = 11025.0;
    int filled = 0;
    juce::int64 decimated = 0;
    double clock = 0.0; // project time of the first sample since reset()
    std::vector<Frame> frames;

    // What the network said. The last steps change as more is heard after them.
    std::vector<KeyNet::Step> steps;
    int settled = 0;
    float stepsTuning = 0.0f, stepsReference = 0.0f;
};
