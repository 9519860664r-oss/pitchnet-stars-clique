#include <thread>
// Run with JUCE core/events, JUCE_MODAL_LOOPS_PERMITTED=1 and HostSyncService.cpp.
#include "../Source/Audio/Engine/HostSyncService.h"
#include "../Source/Audio/Engine/PluginTransportController.h"
#include "TestAssert.h"
#include <iostream>

namespace {
void recoversFLPlaylistPosition()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo pos;
        mutable int reads = 0;
        juce::Optional<PositionInfo> getPosition() const override
        {
            ++reads;
            return pos;
        }
    } host;
    PluginTransportController controller;
    FLStudioTimeline timeline;
    auto& pos = host.pos;
    // The stopped host can report its default tempo before loading a song.
    pos.setBpm(120.0);
    pos.setTimeInSamples(0);
    pos.setPpqPosition(0.0);
    timeline.correct(pos, 48000.0);
    pos.setBpm(145.0);
    pos.setIsPlaying(true);
    pos.setTimeSignature(juce::AudioPlayHead::TimeSignature{4, 4});
    pos.setTimeInSamples(48414);
    pos.setTimeInSeconds(1.008625);
    pos.setPpqPosition(34.43750);
    // Trace captured after the first eight silent bars of the 145 BPM project.
    constexpr auto rate = 48000.0;
    const juce::int64 offset = std::llround(32.0 * 60.0 * rate / 145.0);
    const auto block = controller.processBlock(&host, rate, &timeline);
    CHECK(host.reads == 1 && block && *block->getTimeInSamples() == 48414 + offset);
    CHECK(*block->getTimeInSeconds() == double(48414 + offset) / rate);
    CHECK(controller.getCurrentState().position.timeInSamples == *block->getTimeInSamples());
    CHECK(controller.getCurrentState().position.timeInSeconds == *block->getTimeInSeconds());

    // Quantised PPQ must not introduce sample slips, even across partial updates.
    pos.setTimeInSamples(96621);
    pos.setPpqPosition(36.86459);
    CHECK(*controller.processBlock(&host, rate, &timeline)->getTimeInSamples() == 96621 + offset);
    pos.setTimeInSamples(97133);
    pos.setPpqPosition(juce::Optional<double>{});
    CHECK(*controller.processBlock(&host, rate, &timeline)->getTimeInSamples() == 97133 + offset);

    auto pdcTimeline = timeline;
    auto tempoTimeline = timeline;
    auto recovered = pos;
    recovered.setTimeInSamples(192000);
    recovered.setPpqPosition(4.1 * 145.0 / 60.0);
    pdcTimeline.correct(recovered, rate);
    CHECK(*recovered.getTimeInSamples() == 192000);
    recovered.setBpm(120.0);
    recovered.setPpqPosition(8.0);
    tempoTimeline.correct(recovered, rate);
    CHECK(*recovered.getTimeInSamples() == 192000);

    // FL has resumed sending absolute samples. A seek or loop must not be
    // offset twice. A small plugin compensation difference is not a bar reset.
    pos.setTimeInSamples(192000);
    pos.setPpqPosition(4.0 * 145.0 / 60.0);
    CHECK(*controller.processBlock(&host, rate, &timeline)->getTimeInSamples() == 192000);
    pos.setPpqPosition(4.1 * 145.0 / 60.0);
    CHECK(*controller.processBlock(&host, rate, &timeline)->getTimeInSamples() == 192000);
    pos.setPpqPosition(0.0);
    pos.setTimeInSamples(0);
    CHECK(*controller.processBlock(&host, rate, &timeline)->getTimeInSamples() == 0);

    // A tempo map can also produce a difference of whole bars. No linear
    // conversion is safe once the host changes tempo.
    pos.setBpm(120.0);
    pos.setPpqPosition(40.0);
    pos.setTimeInSamples(192000);
    CHECK(*controller.processBlock(&host, rate, &timeline)->getTimeInSamples() == 192000);
    // Other hosts remain on their sample clock.
    CHECK(*controller.processBlock(&host, rate)->getTimeInSamples() == 192000);
    CHECK(!controller.processBlock(nullptr, rate, &timeline));
}

void coldFLClockDoesNotRepositionAbsoluteTempoMappedAudio()
{
    using Pos = juce::AudioPlayHead::PositionInfo;
    const auto position = [](double sec, double bpm, double ppq, double rate) {
        Pos p;
        p.setIsPlaying(true);
        p.setTimeInSamples(std::llround(sec * rate));
        p.setTimeInSeconds(sec);
        p.setPpqPosition(ppq);
        p.setBpm(bpm);
        p.setTimeSignature(juce::AudioPlayHead::TimeSignature{4, 4});
        return p;
    };

    for (double rate : {44100.0, 48000.0, 96000.0})
    {
        for (const auto tempos : {std::pair{120.0, 80.0}, std::pair{150.0, 100.0},
                                  std::pair{145.0, 145.0}})
        {
            // The first 96 beats played at the initial tempo. At the change
            // a newly opened insert has not observed that tempo history.
            const auto [before, now] = tempos;
            const double time = 96.0 * 60.0 / before;
            auto first = position(time, now, 96.0, rate);
            const auto absolute = *first.getTimeInSamples();
            FLStudioTimeline cold;
            cold.correct(first, rate, 512);
            CHECK(*first.getTimeInSamples() == absolute);
            auto next = position(time + 512.0 / rate, now,
                                 96.0 + 512.0 / rate * now / 60.0, rate);
            cold.correct(next, rate, 512);
            CHECK(*next.getTimeInSamples() == absolute + 512);

            FLStudioTimeline fromBeginning;
            auto zero = position(0.0, before, 0.0, rate);
            fromBeginning.correct(zero, rate, 512);
            auto afterSeek = position(time, now, 96.0, rate);
            fromBeginning.correct(afterSeek, rate, 512);
            CHECK(*afterSeek.getTimeInSamples() == absolute);
            CHECK(*afterSeek.getTimeInSeconds() == *first.getTimeInSeconds());
        }

        // Captured FL case: the raw sample clock restarted during the first
        // eight silent bars; it is still within its first bar on observation.
        FLStudioTimeline sleeping;
        constexpr double bpm = 145.0, beats = 34.4375;
        auto p = position((beats - 32.0) * 60.0 / bpm, bpm, beats, rate);
        const auto raw = *p.getTimeInSamples();
        const auto gap = std::llround(32.0 * 60.0 / bpm * rate);
        sleeping.correct(p, rate, 512);
        CHECK(*p.getTimeInSamples() == raw + gap);
        // Keep the established offset beyond the startup bar.
        p = position(8.0, bpm, 32.0 + 8.0 * bpm / 60.0, rate);
        sleeping.correct(p, rate, 512);
        CHECK(*p.getTimeInSamples() == std::llround(8.0 * rate) + gap);
    }
}

void handlesFLTempoChangesAndPartialClocks()
{
    constexpr auto rate = 48000.0;
    constexpr juce::int64 offset = 96000; // One 4/4 bar at 120 BPM.
    FLStudioTimeline timeline;
    const auto read = [&](juce::int64 samples, double ppq, double bpm)
    {
        juce::AudioPlayHead::PositionInfo pos;
        pos.setIsPlaying(true);
        pos.setTimeInSamples(samples);
        pos.setPpqPosition(ppq);
        pos.setBpm(bpm);
        timeline.correct(pos, rate);
        return *pos.getTimeInSamples();
    };
    CHECK(read(96000, 8.0, 120.0) == 96000 + offset);

    // A seconds-only block must use the same clock as capture and playback.
    juce::AudioPlayHead::PositionInfo partial;
    partial.setIsPlaying(true);
    partial.setTimeInSeconds(2.005);
    timeline.correct(partial, rate);
    CHECK(*partial.getTimeInSamples() == 96240 + offset);
    CHECK(*partial.getTimeInSeconds() == double(96240 + offset) / rate);

    // The instantaneous tempo doubles. PPQ * 60 / BPM now lies within 5 ms
    // of the raw clock although the missing bar still precedes this block.
    CHECK(read(96480, 8.02, 240.0) == 96480 + offset);
    CHECK(read(96960, 8.06, 240.0) == 96960 + offset);
    // The host switches to absolute samples while PPQ advances normally.
    CHECK(read(193440, 8.10, 240.0) == 193440);
    CHECK(read(48000, 8.0, 240.0) == 48000);

    // A real rewind starts a new tempo history. Stop may lack all clocks.
    CHECK(read(0, 0.0, 120.0) == 0);
    CHECK(read(0, 4.0, 120.0) == offset);
    juce::AudioPlayHead::PositionInfo stopped;
    timeline.correct(stopped, rate);
    juce::AudioPlayHead::PositionInfo samplesOnly;
    samplesOnly.setIsPlaying(true);
    samplesOnly.setTimeInSamples(512);
    timeline.correct(samplesOnly, rate);
    CHECK(*samplesOnly.getTimeInSamples() == 512);

    // Tempo may change on an update with no clocks, then change back. A
    // later whole-bar discrepancy is insufficient to infer a sleeping insert.
    CHECK(read(96000, 4.0, 120.0) == 96000);
    juce::AudioPlayHead::PositionInfo tempoOnly;
    tempoOnly.setIsPlaying(true);
    tempoOnly.setBpm(180.0);
    timeline.correct(tempoOnly, rate);
    CHECK(read(192000, 12.0, 120.0) == 192000);
}

void recoversFLTickWithoutChangingSeeks()
{
    FLStudioTimeline timeline;
    constexpr double rate = 48000.0;
    const auto tick = [&](juce::int64 samples, juce::int64 beatSample, int frames, double bpm = 145.0) {
        juce::AudioPlayHead::PositionInfo pos;
        pos.setIsPlaying(true);
        pos.setTimeInSamples(samples);
        pos.setTimeInSeconds(samples / rate);
        pos.setBpm(bpm);
        pos.setPpqPosition(beatSample * bpm / (60.0 * rate));
        timeline.correct(pos, rate, frames);
        CHECK(*pos.getTimeInSeconds() == *pos.getTimeInSamples() / rate);
        return *pos.getTimeInSamples();
    };
    // The actual FL export alternates between 206 and 207 frames, but the
    // frozen clock loses 207 once. Its PPQ and delivered frame count agree.
    CHECK(tick(723724, 723724, 207) == 723724);
    CHECK(tick(723931, 723931, 207) == 723931);
    CHECK(tick(723931, 724138, 206) == 724138);
    CHECK(tick(724137, 724344, 207) == 724344);
    CHECK(tick(724551, 724551, 207) == 724551);
    CHECK(tick(0, 0, 512) == 0);
    CHECK(tick(0, 512, 512) == 512);
    CHECK(tick(512, 1024, 512) == 1024);
    // A seek, a real loop and a host announcing a different tempo win.
    CHECK(tick(77888, 78400, 512) == 77888);
    CHECK(tick(1000, 1000, 512) == 1000);
    CHECK(tick(1000, 1000, 512) == 1000);
    CHECK(tick(1000, 1512, 512, 120.0) == 1000);
    // No adjustment after stop, a missing clock, or a first-block PDC gap.
    juce::AudioPlayHead::PositionInfo stopped;
    timeline.correct(stopped, rate, 512);
    CHECK(tick(0, 0, 512) == 0);
    timeline.breakContinuity();
    CHECK(tick(0, 512, 512) == 0);
    CHECK(tick(5000, 5000, 512) == 5000);
    CHECK(tick(5300, 5512, 512) == 5300);
}

void dropsQueuedMessagesAfterRemoval()
{
    juce::AudioPlayHead::PositionInfo info;
    info.setTimeInSeconds(1.0);
    info.setIsPlaying(true);
    info.setBpm(150.0);
    int staleCalls = 0;
    {
        PluginTransportController controller;
        controller.setPlayStateCallback([&](bool) { ++staleCalls; });
        controller.setPositionCallback([&](double) { ++staleCalls; });
        controller.setTempoCallback([&](const auto&) { ++staleCalls; });
        auto& sync = controller.getHostSyncService();
        sync.updateFromPositionInfo(info, 48000.0);
        sync.notifySeekPosition(2.0);
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
    CHECK(staleCalls == 0);

    HostSyncService sync;
    sync.setPositionCallback([&](double) { ++staleCalls; });
    sync.notifySeekPosition(3.0);
    sync.clearCallbacks();
    double delivered = 0.0;
    sync.setPositionCallback([&](double seconds) { delivered = seconds; });
    sync.notifySeekPosition(4.0);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
    CHECK(staleCalls == 0 && delivered == 4.0);
}
void coalescesRapidPlayAndStop()
{
    HostSyncService sync;
    HostSyncService::TransportState delivered;
    int notifications = 0;
    sync.setTransportCallback([&](const auto& state) {
        delivered = state;
        ++notifications;
    });

    juce::AudioPlayHead::PositionInfo playing;
    playing.setIsPlaying(true);
    sync.updateFromPositionInfo(playing, 48000.0);
    sync.updateFromPositionInfo(juce::AudioPlayHead::PositionInfo{}, 48000.0);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
    CHECK(notifications == 1 && !delivered.isPlaying);
}
void publishesCoherentSnapshots()
{
    HostSyncService sync;
    juce::AudioPlayHead::PositionInfo one;
    juce::AudioPlayHead::PositionInfo two;
    one.setBpm(100.0);
    one.setTimeSignature(juce::AudioPlayHead::TimeSignature{3, 4});
    two.setBpm(200.0);
    two.setTimeSignature(juce::AudioPlayHead::TimeSignature{7, 8});
    sync.updateFromPositionInfo(one, 44100.0);

    std::thread producer([&] {
        for (int i = 0; i < 10000; ++i)
        {
            sync.updateFromPositionInfo(two, 48000.0);
            sync.updateFromPositionInfo(one, 44100.0);
        }
    });
    for (int i = 0; i < 10000; ++i)
    {
        const auto state = sync.getCurrentState();
        CHECK((state.tempo.bpm == 100.0 && state.tempo.timeSigNumerator == 3 &&
               state.sampleRate == 44100.0) ||
              (state.tempo.bpm == 200.0 && state.tempo.timeSigNumerator == 7 &&
               state.sampleRate == 48000.0));
    }
    producer.join();
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    dropsQueuedMessagesAfterRemoval();
    recoversFLPlaylistPosition();
    recoversFLTickWithoutChangingSeeks();
    handlesFLTempoChangesAndPartialClocks();
    coldFLClockDoesNotRepositionAbsoluteTempoMappedAudio();
    coalescesRapidPlayAndStop();
    publishesCoherentSnapshots();
    HostSyncService sync;
    int notifications = 0;
    HostSyncService::TempoInfo delivered;
    sync.setTempoCallback([&](const auto& tempo) {
        ++notifications;
        delivered = tempo;
    });
    const auto drain = [] {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
    };

    // Even initial default-valued metadata must notify the editor.
    juce::AudioPlayHead::PositionInfo info;
    info.setBpm(120.0);
    sync.updateFromPositionInfo(info, 48000.0);
    drain();
    CHECK(notifications == 1 && delivered.hasBpm);
    CHECK(!delivered.hasTimeSignature);

    // Rapid changes must deliver the final tempo, not the first queued value.
    info.setBpm(140.0);
    sync.updateFromPositionInfo(info, 48000.0);
    info.setBpm(172.0);
    sync.updateFromPositionInfo(info, 48000.0);
    info.setTimeSignature(juce::AudioPlayHead::TimeSignature{3, 4});
    info.setIsPlaying(true);
    info.setIsRecording(true);
    sync.updateFromPositionInfo(info, 48000.0);
    drain();
    CHECK(notifications == 2);
    CHECK(delivered.bpm == 172.0 && delivered.hasTimeSignature);
    CHECK(delivered.timeSigNumerator == 3);

    // Stopping with omitted metadata must retain the recording's tempo/meter.
    juce::AudioPlayHead::PositionInfo stopped;
    sync.updateFromPositionInfo(stopped, 48000.0);
    drain();
    auto tempo = sync.getCurrentState().tempo;
    CHECK(tempo.hasBpm && tempo.bpm == 172.0);
    CHECK(tempo.hasTimeSignature && tempo.timeSigNumerator == 3);
    CHECK(notifications == 2);

    // Tempo-only changes while stopped still preserve the known meter.
    stopped.setBpm(95.0);
    sync.updateFromPositionInfo(stopped, 48000.0);
    drain();
    CHECK(notifications == 3 && delivered.bpm == 95.0);
    CHECK(delivered.timeSigNumerator == 3);

    stopped.setBpm(0.0);
    stopped.setTimeSignature(juce::AudioPlayHead::TimeSignature{0, 0});
    sync.updateFromPositionInfo(stopped, 48000.0);
    CHECK(sync.getCurrentState().tempo.bpm == 95.0);
    CHECK(sync.getCurrentState().tempo.timeSigNumerator == 3);
    stopped.setTimeInSeconds(3.0);
    stopped.setTimeInSamples(768000);
    sync.updateFromPositionInfo(stopped, 48000.0);
    CHECK(sync.getPositionSeconds() == 16.0);
    sync.updateFromPositionInfo(stopped, 0.0);
    CHECK(sync.getPositionSeconds() == 3.0);
    juce::AudioPlayHead::PositionInfo secondsOnly;
    secondsOnly.setTimeInSeconds(4.25);
    sync.updateFromPositionInfo(secondsOnly, 44100.0);
    CHECK(sync.getPositionSeconds() == 4.25);
    std::cout << "Host tempo sync regressions passed\n";
}
