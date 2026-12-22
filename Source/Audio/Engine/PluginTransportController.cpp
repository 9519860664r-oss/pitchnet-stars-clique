#include "PluginTransportController.h"

PluginTransportController::PluginTransportController() = default;
PluginTransportController::~PluginTransportController() = default;

// ========== Audio Thread Methods ==========

juce::Optional<juce::AudioPlayHead::PositionInfo> PluginTransportController::processBlock(
    juce::AudioPlayHead* playHead, double sampleRate, FLStudioTimeline* timeline, int blockSize)
{
    // Update host capability flag
    if (playHead != nullptr)
        hostCanControlTransport.store(playHead->canControlTransport(), std::memory_order_relaxed);

    // Process pending transport requests
    processPendingRequests(playHead);

    // Read exactly once. The editor, audio and capture use the same clock.
    juce::Optional<juce::AudioPlayHead::PositionInfo> position;
    if (playHead != nullptr)
        position = playHead->getPosition();
    if (!position && timeline)
        timeline->breakContinuity();
    if (position)
    {
        if (timeline)
            timeline->correct(*position, sampleRate, blockSize);
        hostSync.updateFromPositionInfo(*position, sampleRate);
    }

    // If we have a pending seek and host is not playing, update internal cursor
    if (useInternalCursor.load(std::memory_order_relaxed))
    {
        if (!hostSync.isHostPlaying())
        {
            // Use internal cursor position when host is stopped
            internalCursorPosition.store(requestedSeekPosition.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
        }
        else
        {
            // Host is playing, disable internal cursor
            useInternalCursor.store(false, std::memory_order_relaxed);
        }
    }
    return position;
}

void PluginTransportController::processPendingRequestsOnly(juce::AudioPlayHead* playHead)
{
    if (playHead != nullptr)
        hostCanControlTransport.store(playHead->canControlTransport(), std::memory_order_relaxed);

    processPendingRequests(playHead);
}

void PluginTransportController::processPendingRequests(juce::AudioPlayHead* playHead)
{
    if (playHead == nullptr)
        return;

    bool canControl = playHead->canControlTransport();

    // Process stop request first
    if (pendingStopRequest.exchange(false, std::memory_order_acquire))
    {
        if (canControl)
        {
            playHead->transportPlay(false);
            playHead->transportRewind();
        }
        // Reset internal cursor to beginning
        internalCursorPosition.store(0.0, std::memory_order_relaxed);
        useInternalCursor.store(true, std::memory_order_relaxed);
    }

    // Process seek request
    if (pendingSeekRequest.exchange(false, std::memory_order_acquire))
    {
        double seekPos = requestedSeekPosition.load(std::memory_order_relaxed);

        // JUCE's AudioPlayHead transport control can only request rewind, not an
        // arbitrary timeline seek. Still ask the host when the target is the
        // start; otherwise keep PitchNet's cursor in sync locally.
        if (canControl && seekPos <= 0.0001)
            playHead->transportRewind();

        // Store for internal tracking (host may not support seek)
        // Note: We do NOT stop playback when seeking - just update internal cursor
        // The host controls the actual playback position
        internalCursorPosition.store(seekPos, std::memory_order_relaxed);
        useInternalCursor.store(true, std::memory_order_relaxed);

        hostSync.notifySeekPosition(seekPos);
    }

    // Process play request
    if (pendingPlayRequest.exchange(false, std::memory_order_acquire))
    {
        bool shouldPlay = requestedPlayState.load(std::memory_order_relaxed);
        if (canControl)
        {
            playHead->transportPlay(shouldPlay);
        }

        // If starting playback, disable internal cursor (host will provide position)
        if (shouldPlay)
        {
            useInternalCursor.store(false, std::memory_order_relaxed);
        }
    }
}

HostSyncService::SyncState PluginTransportController::getCurrentState() const
{
    return hostSync.getCurrentState();
}

bool PluginTransportController::isHostPlaying() const
{
    return hostSync.isHostPlaying();
}

double PluginTransportController::getPositionSeconds() const
{
    // Return internal cursor if active, otherwise host position
    if (useInternalCursor.load(std::memory_order_relaxed))
        return internalCursorPosition.load(std::memory_order_relaxed);
    return hostSync.getPositionSeconds();
}

double PluginTransportController::getTempoBpm() const
{
    return hostSync.getTempoBpm();
}

// ========== UI Thread Methods - Transport Control ==========

void PluginTransportController::requestPlay(bool shouldPlay)
{
    requestedPlayState.store(shouldPlay, std::memory_order_relaxed);
    pendingPlayRequest.store(true, std::memory_order_release);
}

void PluginTransportController::requestStop()
{
    pendingStopRequest.store(true, std::memory_order_release);
}

void PluginTransportController::requestSeek(double timeInSeconds)
{
    requestedSeekPosition.store(std::max(0.0, timeInSeconds), std::memory_order_relaxed);
    pendingSeekRequest.store(true, std::memory_order_release);
}

void PluginTransportController::togglePlayPause()
{
    bool currentlyPlaying = hostSync.isHostPlaying();
    requestPlay(!currentlyPlaying);
}

// ========== UI Thread Methods - Callbacks ==========

void PluginTransportController::setPlayStateCallback(PlayStateCallback callback)
{
    if (!callback)
    {
        hostSync.setTransportCallback({});
        return;
    }

    hostSync.setTransportCallback(
        [callback = std::move(callback), previous = isHostPlaying()]
        (const HostSyncService::TransportState& state) mutable
        {
            if (state.isPlaying == previous)
                return;
            previous = state.isPlaying;
            callback(state.isPlaying);
        });
}

void PluginTransportController::setPositionCallback(PositionCallback callback)
{
    hostSync.setPositionCallback(std::move(callback));
}

void PluginTransportController::setTransportCallback(TransportCallback callback)
{
    hostSync.setTransportCallback(std::move(callback));
}

void PluginTransportController::setTempoCallback(TempoCallback callback)
{
    hostSync.setTempoCallback(std::move(callback));
}

void PluginTransportController::setLoopCallback(LoopCallback callback)
{
    hostSync.setLoopCallback(std::move(callback));
}

void PluginTransportController::clearCallbacks()
{
    hostSync.clearCallbacks();
}

// ========== Configuration ==========

void PluginTransportController::setPositionUpdateInterval(int intervalMs)
{
    hostSync.setPositionUpdateInterval(intervalMs);
}

void PluginTransportController::setPositionCallbackEnabled(bool enabled)
{
    hostSync.setPositionCallbackEnabled(enabled);
}
