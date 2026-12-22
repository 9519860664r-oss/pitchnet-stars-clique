#pragma once

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Utils/ReplaceRanges.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

/**
 * Real-time playback of the edited waveform.
 *
 * Does no synthesis of its own. IncrementalSynthesizer commits its render into
 * the project's composite waveform, and invalidate() snapshots that, resampling
 * to the host rate when they differ. Keeping the synthesis in one place is what
 * makes plugin playback agree with standalone, and with whichever engine
 * produced the composite.
 */
class RealtimePitchProcessor {
public:
    RealtimePitchProcessor();
    ~RealtimePitchProcessor();

    void setProject(Project* proj);
    void setProjectSnapshot(std::shared_ptr<const Project> snapshot);
    void detachProject(Project* proj);
    void prepareToPlay(double sampleRate, int samplesPerBlock);

    /**
     * Process audio block
     * @return true if processed audio was used, false if passthrough
     */
    bool processBlock(juce::AudioBuffer<float>& input,
                      juce::AudioBuffer<float>& output,
                      const juce::AudioPlayHead::PositionInfo* positionInfo,
                      std::shared_ptr<const ReplaceRanges::List>* playedRanges = nullptr);

    /**
     * Trigger re-computation (call when project data changes)
     */
    void invalidate();

    // Lifecycle/message thread only; never call from processBlock().
    // Complete pending SRC before the host can start an offline render.
    void waitForPendingUpdate();

    bool isReady() const { return activeCache.load() != nullptr; }
    double getPosition() const { return position.load(); }
    void setPosition(double positionSeconds) { position.store(positionSeconds); }

private:
    /// Install a newly built cache. Keeps the outgoing buffer alive so
    /// processBlock() can ramp between the two instead of cutting.
    /// Caller must hold bufferLock.
    void publishProcessedBuffer(std::shared_ptr<const juce::AudioBuffer<float>> buffer,
                                ReplaceRanges::List ranges = {});

    const Project* project = nullptr;
    std::shared_ptr<const Project> projectSnapshot;
    double sampleRate = 44100.0;

    // Length of the ramp between an outgoing and an incoming cache. A
    // resynthesis commit that lands mid-playback used to drop straight to the
    // dry input until the new cache was built, which is an abrupt jump between
    // two unrelated signals at both edges.
    static constexpr int kBufferSwapFadeSamples = 512;

    struct PlaybackCache {
        std::shared_ptr<const juce::AudioBuffer<float>> current;
        std::shared_ptr<const juce::AudioBuffer<float>> previous;
        std::shared_ptr<const ReplaceRanges::List> ranges;
        std::uint64_t revision = 0;
    };

    // Publishers own every cache. A reader enters before loading the pointer
    // so retired caches can be reclaimed by the publisher, off the audio thread.
    std::unique_ptr<PlaybackCache> publishedCache;
    std::shared_ptr<const juce::AudioBuffer<float>> resampledSource;
    int resampledSourceRate = 0;
    int resampledTargetRate = 0;
    std::vector<std::unique_ptr<PlaybackCache>> retiredCaches;
    std::atomic<const PlaybackCache *> activeCache{nullptr};
    std::atomic<unsigned> cacheReaders{0};
    std::uint64_t nextCacheRevision = 0;
    std::uint64_t playingCacheRevision = 0;
    int swapFadeRemaining = 0;
    std::atomic<std::uint64_t> invalidateGeneration{0};
    std::atomic<double> position{0.0};

    // Continuous read cursor, touched only on the audio thread. Lets playback
    // follow the host position contiguously and ignore sub-sample jitter in the
    // host's reported time, which would otherwise cause boundary clicks.
    juce::int64 readPosition = 0;
    bool readPositionValid = false;

    juce::CriticalSection bufferLock;
    // Protect worker ownership when a host lifecycle call overlaps an editor
    // cache update. Workers never acquire this lock, including while joining.
    juce::CriticalSection computeThreadLock;
    std::unique_ptr<std::thread> computeThread;
};
