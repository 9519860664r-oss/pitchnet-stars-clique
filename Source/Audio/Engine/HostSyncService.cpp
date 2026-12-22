#include "HostSyncService.h"

HostSyncService::HostSyncService()
    : atomicState(std::make_shared<AtomicSyncState>())
{
}

HostSyncService::~HostSyncService()
{
    clearCallbacks();
}

// ========== Audio Thread Methods ==========

void HostSyncService::updateFromPlayHead(juce::AudioPlayHead* playHead, double sampleRate)
{
    if (playHead == nullptr)
        return;

    auto posInfo = playHead->getPosition();
    if (posInfo.hasValue())
        updateFromPositionInfo(*posInfo, sampleRate);
}

void HostSyncService::updateFromPositionInfo(const juce::AudioPlayHead::PositionInfo& info, double sampleRate)
{
    currentState.sampleRate = sampleRate;

    // Update transport state
    TransportState newTransport;
    newTransport.isPlaying = info.getIsPlaying();
    newTransport.isRecording = info.getIsRecording();
    newTransport.isLooping = info.getIsLooping();

    // Update position info
    PositionInfo newPosition;

    // Match the audio renderer when the host reports conflicting clocks.
    const bool rateValid = std::isfinite(sampleRate) && sampleRate > 0.0;
    if (auto samples = info.getTimeInSamples(); samples && rateValid)
    {
        newPosition.timeInSamples = *samples;
        newPosition.hasTimeInSamples = true;
        newPosition.timeInSeconds = static_cast<double>(*samples) / sampleRate;
        newPosition.hasTimeInSeconds = true;
    }
    else if (auto seconds = info.getTimeInSeconds(); seconds && std::isfinite(*seconds))
    {
        newPosition.timeInSeconds = *seconds;
        newPosition.hasTimeInSeconds = true;
        if (rateValid)
        {
            newPosition.timeInSamples = std::llround(*seconds * sampleRate);
            newPosition.hasTimeInSamples = true;
        }
    }

    if (auto ppq = info.getPpqPosition())
    {
        newPosition.ppqPosition = *ppq;
        newPosition.hasPpqPosition = true;
    }

    if (auto ppqLastBar = info.getPpqPositionOfLastBarStart())
    {
        newPosition.ppqPositionOfLastBarStart = *ppqLastBar;
        newPosition.hasPpqPositionOfLastBarStart = true;
    }

    if (auto barCount = info.getBarCount())
    {
        newPosition.barCount = static_cast<int>(*barCount);
        newPosition.hasBarCount = true;
    }

    // Hosts may omit musical metadata in stopped or partial updates.
    // Keep the last valid values until the host supplies replacements.
    TempoInfo newTempo = currentState.tempo;

    if (auto bpm = info.getBpm(); bpm && std::isfinite(*bpm) && *bpm > 0.0)
    {
        newTempo.bpm = *bpm;
        newTempo.hasBpm = true;
    }

    if (auto timeSig = info.getTimeSignature();
        timeSig && timeSig->numerator > 0 && timeSig->denominator > 0)
    {
        newTempo.timeSigNumerator = timeSig->numerator;
        newTempo.timeSigDenominator = timeSig->denominator;
        newTempo.hasTimeSignature = true;
    }

    // Update loop info
    LoopInfo newLoop;
    newLoop.isLoopEnabled = info.getIsLooping();

    if (auto loopPoints = info.getLoopPoints())
    {
        newLoop.loopStartPpq = loopPoints->ppqStart;
        newLoop.loopEndPpq = loopPoints->ppqEnd;
        newLoop.hasLoopPoints = true;

        // Convert to seconds if we have tempo
        if (newTempo.hasBpm && newTempo.bpm > 0.0)
        {
            newLoop.loopStartSeconds = newLoop.loopStartPpq * 60.0 / newTempo.bpm;
            newLoop.loopEndSeconds = newLoop.loopEndPpq * 60.0 / newTempo.bpm;
        }
    }

    // Store in current state
    currentState.transport = newTransport;
    currentState.position = newPosition;
    currentState.tempo = newTempo;
    currentState.loop = newLoop;
    {
        const juce::SpinLock::ScopedTryLockType lock(snapshotLock);
        if (lock.isLocked())
            publishedState = currentState;
    }

    // Update atomic state for UI thread
    auto state = atomicState;
    state->positionSeconds.store(newPosition.timeInSeconds, std::memory_order_relaxed);
    state->bpm.store(newTempo.bpm, std::memory_order_relaxed);
    state->timeSigNumerator.store(newTempo.timeSigNumerator, std::memory_order_relaxed);
    state->timeSigDenominator.store(newTempo.timeSigDenominator, std::memory_order_relaxed);
    state->hasBpm.store(newTempo.hasBpm, std::memory_order_relaxed);
    state->hasTimeSignature.store(newTempo.hasTimeSignature, std::memory_order_relaxed);
    state->isPlaying.store(newTransport.isPlaying, std::memory_order_relaxed);
    state->isRecording.store(newTransport.isRecording, std::memory_order_relaxed);
    state->isLooping.store(newTransport.isLooping, std::memory_order_relaxed);

    // Notify UI thread of changes (coalesced)

    // Transport change notification
    if (newTransport != previousTransport)
    {
        previousTransport = newTransport;
        notifyTransportChange();
    }

    // Tempo change notification
    bool tempoChanged = newTempo.hasBpm != previousTempo.hasBpm ||
                        newTempo.hasTimeSignature != previousTempo.hasTimeSignature ||
                        (newTempo.hasBpm && std::abs(newTempo.bpm - previousTempo.bpm) > 0.001) ||
                        (newTempo.hasTimeSignature &&
                         (newTempo.timeSigNumerator != previousTempo.timeSigNumerator ||
                          newTempo.timeSigDenominator != previousTempo.timeSigDenominator));

    if (tempoChanged)
    {
        previousTempo = newTempo;
        notifyTempoChange(newTempo);
    }

    if (newLoop != previousLoop)
    {
        previousLoop = newLoop;
        notifyLoopChange(newLoop);
    }

    const bool positionChanged =
        newPosition.hasTimeInSeconds &&
        (!previousPosition.hasTimeInSeconds ||
         std::abs(newPosition.timeInSeconds - previousPosition.timeInSeconds) >
             0.0001);

    // Position update notification. Playback is throttled; stopped host seek
    // moves are emitted on change so the UI follows manual playhead edits.
    if (positionCallbackEnabled && newPosition.hasTimeInSeconds)
    {
        auto now = juce::Time::getMillisecondCounter();
        const bool shouldNotifyPlaying =
            newTransport.isPlaying &&
            now - lastPositionCallbackTime >=
                static_cast<juce::int64>(positionUpdateIntervalMs);
        const bool shouldNotifyStoppedSeek =
            !newTransport.isPlaying && positionChanged;

        if (shouldNotifyPlaying || shouldNotifyStoppedSeek)
        {
            lastPositionCallbackTime = now;
            notifyPositionUpdate(newPosition.timeInSeconds);
        }
    }

    previousPosition = newPosition;
}

HostSyncService::SyncState HostSyncService::getCurrentState() const
{
    const juce::SpinLock::ScopedLockType lock(snapshotLock);
    return publishedState;
}

HostSyncService::TempoInfo HostSyncService::getTempoSnapshot() const
{
    return getCurrentState().tempo;
}

// ========== UI Thread Methods ==========

void HostSyncService::setTransportCallback(TransportCallback callback)
{
    std::atomic_store(&atomicState->transportCallback, std::make_shared<TransportCallback>(std::move(callback)));
}

void HostSyncService::setPositionCallback(PositionCallback callback)
{
    std::atomic_store(&atomicState->positionCallback, std::make_shared<PositionCallback>(std::move(callback)));
}

void HostSyncService::setTempoCallback(TempoCallback callback)
{
    std::atomic_store(&atomicState->tempoCallback, std::make_shared<TempoCallback>(std::move(callback)));
}

void HostSyncService::setLoopCallback(LoopCallback callback)
{
    std::atomic_store(&atomicState->loopCallback, std::make_shared<LoopCallback>(std::move(callback)));
}

void HostSyncService::setFullSyncCallback(FullSyncCallback callback)
{
    std::atomic_store(&atomicState->fullSyncCallback, std::make_shared<FullSyncCallback>(std::move(callback)));
}

void HostSyncService::clearCallbacks()
{
    std::atomic_store(&atomicState->transportCallback, std::shared_ptr<TransportCallback>());
    std::atomic_store(&atomicState->positionCallback, std::shared_ptr<PositionCallback>());
    std::atomic_store(&atomicState->tempoCallback, std::shared_ptr<TempoCallback>());
    std::atomic_store(&atomicState->loopCallback, std::shared_ptr<LoopCallback>());
    std::atomic_store(&atomicState->fullSyncCallback, std::shared_ptr<FullSyncCallback>());
}

void HostSyncService::notifySeekPosition(double seconds)
{
    auto state = atomicState;
    auto callback = std::atomic_load(&state->positionCallback);
    if (callback && *callback)
        juce::MessageManager::callAsync([state, callback, seconds] {
            if (std::atomic_load(&state->positionCallback) == callback)
                (*callback)(seconds);
        });
}

// ========== Host Transport Control ==========

void HostSyncService::requestPlay(bool shouldPlay)
{
    requestedPlayState.store(shouldPlay, std::memory_order_relaxed);
    pendingPlayRequest.store(true, std::memory_order_release);
}

void HostSyncService::requestStop()
{
    pendingStopRequest.store(true, std::memory_order_release);
}

void HostSyncService::processPendingRequests(juce::AudioPlayHead* playHead)
{
    if (playHead == nullptr)
        return;

    if (!playHead->canControlTransport())
        return;

    // Process stop request first
    if (pendingStopRequest.exchange(false, std::memory_order_acquire))
    {
        playHead->transportPlay(false);
        playHead->transportRewind();
    }

    // Process play request
    if (pendingPlayRequest.exchange(false, std::memory_order_acquire))
    {
        bool shouldPlay = requestedPlayState.load(std::memory_order_relaxed);
        playHead->transportPlay(shouldPlay);
    }
}

// ========== Internal Notification Methods ==========

void HostSyncService::notifyTransportChange()
{
    auto state_ptr = atomicState;

    if (!state_ptr->transportPending.exchange(true, std::memory_order_acq_rel))
    {
        auto cb = std::atomic_load(&atomicState->transportCallback);
        if (cb && *cb)
        {
            juce::MessageManager::callAsync([cb, state_ptr]()
            {
                state_ptr->transportPending.store(false, std::memory_order_release);
                const TransportState latest{
                    state_ptr->isPlaying.load(std::memory_order_relaxed),
                    state_ptr->isRecording.load(std::memory_order_relaxed),
                    state_ptr->isLooping.load(std::memory_order_relaxed)};
                if (std::atomic_load(&state_ptr->transportCallback) == cb)
                    (*cb)(latest);
            });
        }
        else
        {
            state_ptr->transportPending.store(false, std::memory_order_release);
        }
    }
}

void HostSyncService::notifyPositionUpdate(double seconds)
{
    juce::ignoreUnused(seconds);
    auto state_ptr = atomicState;

    if (!state_ptr->positionPending.exchange(true, std::memory_order_acq_rel))
    {
        auto cb = std::atomic_load(&atomicState->positionCallback);
        if (cb && *cb)
        {
            juce::MessageManager::callAsync([cb, state_ptr]()
            {
                state_ptr->positionPending.store(false, std::memory_order_release);
                // Use latest position from atomic state
                double latestSeconds = state_ptr->positionSeconds.load(std::memory_order_relaxed);
                if (std::atomic_load(&state_ptr->positionCallback) == cb)
                    (*cb)(latestSeconds);
            });
        }
        else
        {
            state_ptr->positionPending.store(false, std::memory_order_release);
        }
    }
}

void HostSyncService::notifyTempoChange(const TempoInfo& tempo)
{
    juce::ignoreUnused(tempo);
    auto state_ptr = atomicState;

    if (!state_ptr->tempoPending.exchange(true, std::memory_order_acq_rel))
    {
        auto cb = std::atomic_load(&atomicState->tempoCallback);
        if (cb && *cb)
        {
            juce::MessageManager::callAsync([cb, state_ptr]()
            {
                state_ptr->tempoPending.store(false, std::memory_order_release);
                // Deliver the latest values, including changes coalesced while queued.
                TempoInfo latest;
                latest.bpm = state_ptr->bpm.load(std::memory_order_relaxed);
                latest.timeSigNumerator = state_ptr->timeSigNumerator.load(std::memory_order_relaxed);
                latest.timeSigDenominator = state_ptr->timeSigDenominator.load(std::memory_order_relaxed);
                latest.hasBpm = state_ptr->hasBpm.load(std::memory_order_relaxed);
                latest.hasTimeSignature = state_ptr->hasTimeSignature.load(std::memory_order_relaxed);
                if (std::atomic_load(&state_ptr->tempoCallback) == cb)
                    (*cb)(latest);
            });
        }
        else
        {
            state_ptr->tempoPending.store(false, std::memory_order_release);
        }
    }
}

void HostSyncService::notifyLoopChange(const LoopInfo& loop)
{
    auto state_ptr = atomicState;
    auto cb = std::atomic_load(&atomicState->loopCallback);
    if (cb && *cb)
    {
        LoopInfo loopCopy = loop;
        juce::MessageManager::callAsync([cb, loopCopy, state_ptr]()
        {
            if (std::atomic_load(&state_ptr->loopCallback) == cb)
                (*cb)(loopCopy);
        });
    }
}
