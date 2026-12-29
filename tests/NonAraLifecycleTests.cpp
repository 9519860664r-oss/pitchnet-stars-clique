#include "../Source/Audio/RealtimePitchProcessor.h"
#include "../Source/Plugin/NonAraCaptureController.h"
#include "../Source/Plugin/PluginRenderState.h"
#include "../Source/Plugin/PendingRenderArchive.h"
#include "../Source/Utils/Constants.h"
#include "../Source/Utils/AudioResampler.h"
#include "TestAssert.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <thread>

namespace {
void captureStorageIsAllocatedOnlyWhenArmed() {
  NonAraCaptureController capture;
  capture.setMinCaptureSeconds(0.0);
  capture.prepare(48000.0, 2, 1);
  CHECK(capture.getState() == NonAraCaptureController::State::Idle);
  CHECK(capture.copyCapturedAudio(64).getNumSamples() == 0);

  capture.resetToWaiting();
  juce::AudioBuffer<float> input(2, 64);
  for (int i = 0; i < 64; ++i) {
    input.setSample(0, i, 0.25f);
    input.setSample(1, i, -0.5f);
  }
  capture.processBlock(input, true);
  capture.processBlock(input, false);
  CHECK(capture.shouldFinalize());
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.finalizeCapture(48000.0, result));
  CHECK(result.numSamples == 64 && result.numChannels == 2);
  auto recorded = capture.copyCapturedAudio(result.numSamples);
  CHECK(recorded.getSample(0, 63) == 0.25f);
  CHECK(recorded.getSample(1, 63) == -0.5f);
  capture.onAnalysisDispatched();

  // Re-arm after a host rate/layout change, and ensure the previous take is
  // neither retained as capture data nor mixed into a new silent recording.
  capture.prepare(44100.0, 1, 1);
  CHECK(capture.copyCapturedAudio(64).getNumSamples() == 0);
  capture.resetToWaiting();
  input.clear();
  capture.processBlock(input, true);
  capture.processBlock(input, false);
  CHECK(capture.finalizeCapture(44100.0, result));
  CHECK(result.numSamples == 64 && result.numChannels == 1);
  recorded = capture.copyCapturedAudio(result.numSamples);
  CHECK(recorded.getMagnitude(0, 64) == 0.0f);
}

void capturePreservesTimelineAndWaitsForStop() {
  NonAraCaptureController capture;
  capture.prepare(1000.0, 1, 1);
  capture.setMinCaptureSeconds(0.0);
  juce::AudioBuffer<float> input(1, 100);
  for (int i = 0; i < 100; ++i)
    input.setSample(0, i, 0.5f);
  capture.resetToWaiting();
  capture.processBlock(input, true, 2000);
  capture.processBlock(input, true, 2300); // two missing blocks
  CHECK(capture.getCapturedSampleCount() == 400);
  auto recorded = capture.copyCapturedAudio(400);
  CHECK(recorded.getSample(0, 99) == 0.5f);
  CHECK(recorded.getMagnitude(0, 100, 200) == 0.0f);
  CHECK(recorded.getSample(0, 300) == 0.5f);
  capture.processBlock(input, true, 2000); // loop back: the take ends here
  CHECK(capture.getHoldReason() == NonAraCaptureController::HoldReason::TimelineJump);
  CHECK(capture.getCapturedSampleCount() == 400);
  CHECK(capture.shouldFinalize());
  capture.processBlock(input, true, 2100); // still playing: nothing more recorded
  CHECK(capture.getCapturedSampleCount() == 400);
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.shouldFinalize());
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.numSamples == 400);
  capture.onAnalysisDispatched();

  capture.resetToWaiting();
  CHECK(capture.getHoldReason() == NonAraCaptureController::HoldReason::None);
  for (int i = 0; i < 12; ++i)
    capture.processBlock(input, true, i * 100);
  CHECK(capture.getCapturedSampleCount() == 1000);
  CHECK(capture.getHoldReason() == NonAraCaptureController::HoldReason::Capacity);
  CHECK(!capture.shouldFinalize());
  capture.processBlock(input, false);
  CHECK(capture.shouldFinalize());
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.numSamples == 1000);
  capture.onAnalysisDispatched();

  capture.resetToWaiting();
  capture.processBlock(input, true, 10000);
  capture.processBlock(input, true, 20000); // gap exceeds storage
  CHECK(capture.getCapturedSampleCount() == 1000);
  CHECK(capture.getHoldReason() == NonAraCaptureController::HoldReason::Capacity);
  CHECK(!capture.shouldFinalize());

  capture.resetToWaiting();
  capture.processBlock(input, true); // hosts without sample positions
  capture.processBlock(input, true);
  CHECK(capture.getCapturedSampleCount() == 200);
  CHECK(capture.getHoldReason() == NonAraCaptureController::HoldReason::None);
}

void captureKeepsUnwrittenChunksSilentAcrossTakes() {
  NonAraCaptureController capture;
  capture.prepare(48000.0, 2, 1);
  capture.setMinCaptureSeconds(0.0);

  juce::AudioBuffer<float> previous(2, 24000);
  for (int channel = 0; channel < previous.getNumChannels(); ++channel)
    for (int sample = 0; sample < previous.getNumSamples(); ++sample)
      previous.setSample(channel, sample, 0.9f);
  capture.resetToWaiting();
  capture.processBlock(previous, true, 100);
  capture.stop();
  CHECK(capture.copyCapturedAudio(24000).getNumSamples() == 0);

  juce::AudioBuffer<float> input(1, 128);
  for (int sample = 0; sample < input.getNumSamples(); ++sample)
    input.setSample(0, sample, 0.25f);
  capture.resetToWaiting();
  capture.processBlock(input, true, 100);
  capture.processBlock(input, true, 20100);

  const auto preview = capture.copyCapturedAudioRange(64, 20064);
  CHECK(preview.getNumSamples() == 20064);
  CHECK(preview.getSample(0, 63) == 0.25f);
  CHECK(preview.getMagnitude(0, 64, 19872) == 0.0f);
  CHECK(preview.getSample(0, 19936) == 0.25f);
  CHECK(preview.getMagnitude(1, 0, preview.getNumSamples()) == 0.0f);

  capture.processBlock(input, false);
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.finalizeCapture(48000.0, result));
  const auto recorded = capture.takeCapturedAudio();
  CHECK(recorded.getNumSamples() == 20128);
  const auto left = reinterpret_cast<std::uintptr_t>(recorded.getReadPointer(0));
  const auto right = reinterpret_cast<std::uintptr_t>(recorded.getReadPointer(1));
  CHECK(right - left < (20128 + 16) * sizeof(float));
  CHECK(recorded.getMagnitude(0, 128, 19872) == 0.0f);
  CHECK(recorded.getSample(0, 20127) == 0.25f);
  CHECK(recorded.getMagnitude(1, 0, recorded.getNumSamples()) == 0.0f);
  CHECK(capture.getState() == NonAraCaptureController::State::Idle);
  CHECK(capture.copyCapturedAudio(20128).getNumSamples() == 0);
  CHECK(capture.takeCapturedAudio().getNumSamples() == 0);
  capture.resetToWaiting();
  input.clear();
  capture.processBlock(input, true, 100);
  CHECK(recorded.getSample(0, 0) == 0.25f);
  NonAraCaptureController::FinalizeResult nextResult;
  CHECK(capture.finalizeCapture(48000.0, nextResult));
  CHECK(nextResult.takeId != result.takeId);
  CHECK(capture.takeCapturedAudio(result.takeId).getNumSamples() == 0);
  CHECK(capture.takeCapturedAudio(nextResult.takeId).getNumSamples() == 128);
}

void captureFinalizesWhenHostNeverSendsStoppedBlock() {
  // Adobe Audition deactivates the plug-in when the transport stops, so no
  // hostIsPlaying=false block ever arrives; releaseResources() finalizes.
  NonAraCaptureController capture;
  capture.prepare(1000.0, 1, 1);
  capture.setMinCaptureSeconds(0.0);
  juce::AudioBuffer<float> input(1, 100);
  input.clear();
  capture.resetToWaiting();
  capture.processBlock(input, true, 0);
  capture.processBlock(input, true, 100);
  CHECK(!capture.shouldFinalize());
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.numSamples == 200);
  // A second finalize (audio thread vs releaseResources) must not win too.
  NonAraCaptureController::FinalizeResult second;
  CHECK(!capture.finalizeCapture(1000.0, second));
  capture.onAnalysisDispatched();
  CHECK(capture.getState() == NonAraCaptureController::State::Idle);
}

void captureStartsAtTheActualTimelineOrigin() {
  NonAraCaptureController capture;
  capture.prepare(1000.0, 1, 1);
  capture.setMinCaptureSeconds(0.0);
  juce::AudioBuffer<float> input(1, 100);
  for (int i = 0; i < 100; ++i)
    input.setSample(0, i, static_cast<float>(i) / 100.0f);

  capture.resetToWaiting(11);
  capture.processBlock(input, true, -100);
  CHECK(capture.getCapturedSampleCount() == 0);
  capture.processBlock(input, true, -50);
  capture.processBlock(input, true, 50);
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.startSample == 0 && result.numSamples == 150);
  CHECK(capture.takeCapturedAudio().getSample(0, 0) == 0.5f);

  capture.resetToWaiting();
  capture.processBlock(input, true, 0);
  capture.processBlock(input, true, 0);
  CHECK(!capture.shouldFinalize());
  input.clear();
  capture.processBlock(input, true, 0);
  input.setSample(0, 0, 0.75f);
  capture.processBlock(input, true, 100);
  capture.processBlock(input, true, 0); // A real loop after playback advanced.
  CHECK(capture.shouldFinalize());
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.startSample == 0 && result.numSamples == 200);
  const auto take = capture.takeCapturedAudio();
  CHECK(take.getMagnitude(0, 100) == 0.0f);
  CHECK(take.getSample(0, 100) == 0.75f);
}

void playbackHonorsSmallHostSeeks() {
  Project project;
  auto &audio = project.getAudioData();
  audio.sampleRate = 44100;
  audio.waveform.setSize(1, 1000);
  for (int i = 0; i < 1000; ++i)
    audio.waveform.setSample(0, i, static_cast<float>(i) / 1000.0f);
  RealtimePitchProcessor processor;
  processor.prepareToPlay(44100.0, 64);
  processor.setProject(&project);
  processor.waitForPendingUpdate();
  juce::AudioBuffer<float> input(1, 64), output(1, 64);
  input.clear();
  juce::AudioPlayHead::PositionInfo position;
  position.setIsPlaying(true);
  position.setTimeInSamples(100);
  CHECK(processor.processBlock(input, output, &position));
  position.setTimeInSamples(132); // backwards seek smaller than a block
  CHECK(processor.processBlock(input, output, &position));
  CHECK(std::abs(output.getSample(0, 0) - 0.132f) < 0.00001f);
  position.setTimeInSamples(228); // forward seek smaller than a block
  CHECK(processor.processBlock(output, output, &position));
  CHECK(std::abs(output.getSample(0, 0) - 0.228f) < 0.00001f);
}

Project makeConstantProject(float value) {
  Project project;
  auto &audio = project.getAudioData();
  audio.sampleRate = 44100;
  audio.waveform.setSize(1, 44100);
  for (int i = 0; i < 44100; ++i)
    audio.waveform.setSample(0, i, value);
  return project;
}

void expectPlayback(RealtimePitchProcessor &processor, int sample, float value) {
  juce::AudioBuffer<float> input(1, 64), output(1, 64);
  input.clear();
  juce::AudioPlayHead::PositionInfo position;
  position.setTimeInSamples(sample);
  position.setIsPlaying(false);
  CHECK(processor.processBlock(input, output, &position));
  for (int i = 0; i < 64; ++i)
    CHECK(std::abs(output.getSample(0, i) - value) < 0.001f);
}

void cacheOwnsThePublishedProject()
{
  auto snapshot = std::make_shared<Project>(makeConstantProject(0.375f));
  std::weak_ptr<const Project> lifetime = snapshot;
  RealtimePitchProcessor processor;
  processor.prepareToPlay(44100.0, 64);
  processor.setProjectSnapshot(snapshot);
  snapshot.reset();
  CHECK(!lifetime.expired());
  expectPlayback(processor, 128, 0.375f);

  processor.prepareToPlay(48000.0, 64);
  processor.waitForPendingUpdate();
  expectPlayback(processor, 46000, 0.375f);

  processor.setProject(nullptr);
  CHECK(lifetime.expired());
  CHECK(!processor.isReady());
}

void playbackPublishesReplacementRangesWithAudio() {
  RealtimePitchProcessor processor;
  processor.prepareToPlay(48000.0, 64);
  auto first = std::make_shared<Project>(makeConstantProject(0.25f));
  first->getAudioData().waveform.setSize(1, 200000, true, true);
  const ReplaceRanges::List firstRanges{{0.0, 0.5}};
  first->setReplaceRanges(firstRanges);
  processor.setProjectSnapshot(first);
  processor.waitForPendingUpdate();

  juce::AudioBuffer<float> block(1, 64), dry(1, 64);
  block.clear();
  juce::AudioPlayHead::PositionInfo pos;
  pos.setTimeInSamples(256);
  {
    RealtimePitchProcessor::PlaybackBlock read(processor);
    CHECK(read.render(block, dry, pos, 100.0f, false));
    CHECK(read.ranges() && *read.ranges() == firstRanges);
  }

  auto second = std::make_shared<Project>(*first);
  const ReplaceRanges::List secondRanges{{0.1, 0.75}};
  second->setReplaceRanges(secondRanges);
  processor.setProjectSnapshot(second); // The waveform itself did not change.
  processor.waitForPendingUpdate();
  RealtimePitchProcessor::PlaybackBlock read(processor);
  CHECK(read.render(block, dry, pos, 100.0f, false));
  CHECK(read.ranges() && *read.ranges() == secondRanges);
  CHECK(std::abs(block.getSample(0, 0) - 0.25f) < 0.001f);
}

void playbackReclaimsOnlyCompletedFadesOnTheControlThread() {
  RealtimePitchProcessor processor;
  processor.prepareToPlay(44100.0, 512);
  auto first = std::make_shared<Project>(makeConstantProject(0.0f));
  auto second = std::make_shared<Project>(makeConstantProject(1.0f));
  std::weak_ptr<Project> outgoing = first, current = second;
  processor.setProjectSnapshot(std::move(first));
  processor.setProjectSnapshot(std::move(second));
  juce::AudioPlayHead::PositionInfo pos;
  pos.setIsPlaying(true);
  juce::AudioBuffer<float> block(1, 511);
  block.clear();
  pos.setTimeInSamples(44100); // Outside the edit. No fade samples consumed.
  CHECK(!processor.processBlock(block, block, &pos));
  processor.collectRetiredCaches();
  CHECK(!outgoing.expired());
  pos.setTimeInSamples(0);
  CHECK(processor.processBlock(block, block, &pos));
  CHECK(block.getSample(0, 0) == 0.0f && block.getSample(0, 256) == 0.5f);
  processor.collectRetiredCaches();
  CHECK(!outgoing.expired());
  pos.setTimeInSamples(511);
  block.setSize(1, 1);
  std::thread audio([&] { CHECK(processor.processBlock(block, block, &pos)); });
  audio.join();
  CHECK(!outgoing.expired()); // Completing the fade doesn't delete on audio.
  {
    RealtimePitchProcessor::PlaybackBlock stillReading(processor);
    processor.collectRetiredCaches();
    CHECK(!outgoing.expired());
  }
  processor.collectRetiredCaches();
  CHECK(outgoing.expired() && !current.expired());
  expectPlayback(processor, 0, 1.0f);

  // A delayed acknowledgement cannot consume the next revision's fade.
  auto third = std::make_shared<Project>(makeConstantProject(-0.5f));
  std::weak_ptr<Project> latestOutgoing = third;
  processor.setProjectSnapshot(std::move(third));
  processor.collectRetiredCaches();
  CHECK(!current.expired());
  pos.setTimeInSamples(0);
  CHECK(processor.processBlock(block, block, &pos));
  CHECK(block.getSample(0, 0) == 1.0f);
  processor.setProjectSnapshot(std::make_shared<Project>(makeConstantProject(0.25f)));
  processor.collectRetiredCaches();
  CHECK(current.expired() && !latestOutgoing.expired());
  block.setSize(1, 512);
  CHECK(processor.processBlock(block, block, &pos));
  CHECK(block.getSample(0, 0) == -0.5f && block.getSample(0, 256) == -0.125f);
  processor.collectRetiredCaches();
  CHECK(latestOutgoing.expired());
  expectPlayback(processor, 0, 0.25f);
}

void playbackPinsAudioAndMaskThroughPublication() {
  RealtimePitchProcessor processor;
  processor.prepareToPlay(44100.0, 64);
  auto first = std::make_shared<Project>(makeConstantProject(0.75f));
  first->setReplaceRanges({{0.0, 0.5}});
  std::weak_ptr<Project> retired = first;
  processor.setProjectSnapshot(std::move(first));
  juce::AudioBuffer<float> block(1, 64), dry(1, 64);
  block.clear();
  dry.clear();
  dry.setSample(0, 0, -1.0f);
  juce::AudioPlayHead::PositionInfo pos;
  pos.setTimeInSamples(64);
  {
    RealtimePitchProcessor::PlaybackBlock pinned(processor);
    auto next = std::make_shared<Project>(makeConstantProject(-0.75f));
    next->setReplaceRanges({{0.1, 0.5}});
    processor.setProjectSnapshot(std::move(next));
    processor.collectRetiredCaches();
    CHECK(!retired.expired());
    CHECK(pinned.render(block, dry, pos, 100.0f, false));
    pinned.applyReplaceMask(block, dry);
    CHECK(dry.getSample(0, 0) == -1.0f && block.getSample(0, 0) == 0.75f);
  }
  CHECK(!retired.expired());
  processor.collectRetiredCaches();
  CHECK(retired.expired());
  RealtimePitchProcessor::PlaybackBlock fresh(processor);
  CHECK(fresh.render(block, dry, pos, 100.0f, false));
  CHECK(dry.getSample(0, 0) == 0.75f && block.getSample(0, 0) == -0.75f);
  fresh.applyReplaceMask(block, dry);
  CHECK(block.getSample(0, 0) == 0.75f);
}

void playbackSkipsDryCopiesOnlyForEntireWetBlocks() {
  RealtimePitchProcessor processor;
  processor.prepareToPlay(1000.0, 16);
  auto project = std::make_shared<Project>(makeConstantProject(1.0f));
  project->getAudioData().sampleRate = 1000;
  project->setReplaceRanges({{0.1, 0.2}, {0.3, 0.4}});
  processor.setProjectSnapshot(std::move(project));
  const auto check = [&](int sample, float wet, bool trace, bool expectCopy,
                         bool seconds = false) {
    juce::AudioBuffer<float> block(1, 16), dry(1, 16);
    block.clear(); // A silent input still plays the edited cache.
    for (int i = 0; i < 16; ++i)
      dry.setSample(0, i, -1.0f);
    juce::AudioPlayHead::PositionInfo pos;
    pos.setIsPlaying(true);
    if (seconds)
      pos.setTimeInSeconds(sample / 1000.0);
    else
      pos.setTimeInSamples(sample);
    RealtimePitchProcessor::PlaybackBlock read(processor);
    CHECK(read.render(block, dry, pos, wet, trace));
    read.applyReplaceMask(block, dry);
    for (int i = 0; i < 16; ++i) {
      CHECK(dry.getSample(0, i) == (expectCopy ? 0.0f : -1.0f));
      const int t = sample + i;
      const int distance = std::min(std::max(100 - t, t - 200), std::max(300 - t, t - 400));
      const float expected = std::clamp(1.0f - distance / 5.0f, 0.0f, 1.0f);
      CHECK(std::abs(block.getSample(0, i) - expected) < 0.000001f);
    }
  };
  check(100, 100.0f, false, false);
  check(116, 75.0f, false, true); // Dry/wet automation changes on the next block.
  check(132, 100.0f, true, true); // Trace still compares against the dry signal.
  check(185, 100.0f, false, false);
  check(194, 100.0f, false, true);
  check(230, 100.0f, false, true);
  check(290, 100.0f, false, true, true);
  check(330, 100.0f, false, false, true);
  check(90, 100.0f, false, true); // Backward seek to a different fade.
}

void playbackHandlesShortSlicesAndMissingChannels() {
  RealtimePitchProcessor processor;
  processor.prepareToPlay(44100.0, 32);
  processor.setProjectSnapshot(std::make_shared<Project>(makeConstantProject(0.5f)));
  juce::AudioBuffer<float> storage(2, 24), dry(2, 32);
  storage.clear();
  dry.clear();
  juce::AudioPlayHead::PositionInfo pos;
  pos.setIsPlaying(true);
  const auto check = [&](int channels, int sample, bool copied, bool played) {
    juce::AudioBuffer<float> block(storage.getArrayOfWritePointers(), channels, 4, 16);
    for (int ch = 0; ch < channels; ++ch) {
      for (int i = 0; i < 16; ++i)
        block.setSample(ch, i, -0.25f);
      dry.setSample(ch, 0, 1.0f);
      dry.setSample(ch, 16, 1.0f);
    }
    pos.setTimeInSamples(sample);
    RealtimePitchProcessor::PlaybackBlock read(processor);
    CHECK(read.render(block, dry, pos, 100.0f, false) == played);
    if (played)
      read.applyReplaceMask(block, dry);
    for (int ch = 0; ch < channels; ++ch) {
      CHECK(storage.getSample(ch, 3) == 0.0f && storage.getSample(ch, 20) == 0.0f);
      CHECK(dry.getSample(ch, 0) == (copied ? -0.25f : 1.0f));
      CHECK(dry.getSample(ch, 16) == 1.0f);
      for (int i = 0; i < 16; ++i) {
        // Past the end of the take the track goes on as it came in.
        const float wet = ch > 0 ? 0.0f : sample + i < 44100 ? 0.5f : -0.25f;
        CHECK(block.getSample(ch, i) == (played ? wet : -0.25f));
      }
    }
  };
  check(1, 100, false, true);   // Whole-track replacement without a mask.
  check(2, 116, true, true);    // Mono source, stereo destination.
  check(1, 44092, true, true);  // Last eight frames are the live input.
  check(1, 44108, false, false);
  check(1, -4, false, false);
}

void collectionRetainsTheSourceForLocalResampling() {
  RealtimePitchProcessor processor;
  processor.prepareToPlay(48000.0, 512);
  auto initial = std::make_shared<Project>(makeConstantProject(0.25f));
  initial->getAudioData().waveform.setSize(1, 200000, true, true);
  auto edit = std::make_shared<Project>(*initial);
  edit->getAudioData().waveform.setSample(0, 88200, 0.75f);
  processor.setProjectSnapshot(std::move(initial));
  processor.waitForPendingUpdate();
  processor.setProjectSnapshot(edit);
  processor.waitForPendingUpdate();
  juce::AudioPlayHead::PositionInfo pos;
  pos.setTimeInSamples(256);
  juce::AudioBuffer<float> block(1, 512);
  block.clear();
  CHECK(processor.processBlock(block, block, &pos));
  processor.detachProject(edit.get());
  const auto expected = AudioResampler::resample(edit->getAudioData().waveform, 44100, 48000);
  std::weak_ptr<Project> source = edit;
  edit.reset();
  processor.collectRetiredCaches();
  CHECK(!source.expired()); // Only the incremental SRC source owns this project.
  pos.setTimeInSamples(95744);
  CHECK(processor.processBlock(block, block, &pos));
  for (int i = 0; i < 512; ++i)
    CHECK(std::abs(block.getSample(0, i) - expected.getSample(0, 95744 + i)) < 0.000001f);
  processor.setProject(nullptr);
  CHECK(source.expired());
}

void lifecycleCompletesPendingCacheAndDropsDetachedAudio() {
  auto original = makeConstantProject(0.25f);
  RealtimePitchProcessor processor;
  processor.setProject(&original);
  processor.prepareToPlay(48000.0, 64);
  processor.waitForPendingUpdate();
  CHECK(processor.isReady());
  // Near the end of the host-rate cache, beyond the source-rate length.
  expectPlayback(processor, 46000, 0.25f);

  // Detach while another resampling job may still be running. It must never
  // republish the old project's audio after the binding has been cleared.
  processor.invalidate();
  processor.setProject(nullptr);
  processor.waitForPendingUpdate();
  CHECK(!processor.isReady());
  juce::AudioBuffer<float> dry(1, 64), output(1, 64);
  dry.clear();
  dry.setSample(0, 0, 0.75f);
  CHECK(!processor.processBlock(dry, output, nullptr));
  CHECK(output.getSample(0, 0) == 0.75f);

  auto replacement = makeConstantProject(-0.5f);
  processor.setProject(&replacement);
  processor.waitForPendingUpdate();
  expectPlayback(processor, 1000, -0.5f);

  // A new host rate must not blend samples from the old-rate cache into the
  // start of an offline render, even when prepare is called repeatedly.
  processor.prepareToPlay(96000.0, 64);
  processor.prepareToPlay(44100.0, 64);
  processor.waitForPendingUpdate();
  expectPlayback(processor, 1000, -0.5f);
  processor.waitForPendingUpdate(); // safe when there is no worker

  Project empty;
  processor.setProject(&empty);
  CHECK(!processor.isReady());
}

void localizedResamplingMatchesFullConversion() {
  constexpr int samples = 432000;
  juce::AudioBuffer<float> original(2, samples);
  juce::Random random(1942);
  for (int ch = 0; ch < original.getNumChannels(); ++ch)
    for (int i = 0; i < samples; ++i)
      original.setSample(ch, i, random.nextFloat() - 0.5f);

  for (const auto rates : {std::pair{44100, 48000}, std::pair{48000, 44100},
                           std::pair{96000, 44100}}) {
    const auto [sourceRate, targetRate] = rates;
    const auto cache = AudioResampler::resample(original, sourceRate, targetRate);
    CHECK(!AudioResampler::updateResampled(original, original, cache, sourceRate, targetRate));
    for (const int edit : {3, 171261, samples - 79}) {
      juce::AudioBuffer<float> changed(original);
      changed.clear(1, edit, 60);
      auto localized = AudioResampler::updateResampled(changed, original, cache,
                                                       sourceRate, targetRate);
      const auto expected = AudioResampler::resample(changed, sourceRate, targetRate);
      CHECK(localized && localized->getNumSamples() == expected.getNumSamples());
      for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < expected.getNumSamples(); ++i)
          CHECK(std::abs(localized->getSample(ch, i) - expected.getSample(ch, i)) < 0.000001f);
    }
  }
}
} // namespace


void punchOutKeepsTheTake() {
  // Transfer off during playback ends the take and keeps it.
  NonAraCaptureController capture;
  capture.prepare(1000.0, 1, 1);
  capture.setMinCaptureSeconds(0.0);
  juce::AudioBuffer<float> input(1, 100);
  for (int i = 0; i < 100; ++i)
    input.setSample(0, i, 0.5f);
  capture.resetToWaiting();
  capture.processBlock(input, true, 5000); // punch in mid-song
  capture.processBlock(input, true, 5100);
  capture.requestPunchOut();
  capture.processBlock(input, true, 5200); // still playing
  CHECK(capture.shouldFinalize());
  CHECK(capture.getCapturedSampleCount() == 200);
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.numSamples == 200);
  capture.onAnalysisDispatched();
  // Next arm starts clean.
  capture.resetToWaiting();
  capture.processBlock(input, true, 0);
  CHECK(!capture.shouldFinalize());
  CHECK(capture.getCapturedSampleCount() == 100);
}

void replacingCaptureKeepsItsTokenThroughFinalization() {
  NonAraCaptureController capture;
  capture.prepare(1000.0, 1, 1);
  juce::AudioBuffer<float> input(1, 500);
  input.clear();

  capture.resetToWaiting(17);
  capture.processBlock(input, true, 3000);
  NonAraCaptureController::FinalizeResult result;
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.replacementToken == 17);
  NonAraCaptureController::FinalizeResult claimed;
  CHECK(capture.takeCapturedAudio(std::nullopt, &claimed).getNumSamples() == 500);
  CHECK(claimed.replacementToken == 17);
  CHECK(claimed.startSample == 3000);
  CHECK(claimed.sampleRate == 1000.0);
  CHECK(capture.takeCapturedAudio(result.takeId).getNumSamples() == 0);

  capture.resetToWaiting(18);
  input.setSize(1, 100);
  input.clear();
  capture.processBlock(input, true, 4000);
  NonAraCaptureController::FinalizeResult tooShort;
  CHECK(!capture.finalizeCapture(1000.0, tooShort));
  CHECK(tooShort.replacementToken == 18);
  CHECK(capture.getState() == NonAraCaptureController::State::Idle);

  capture.resetToWaiting(19);
  capture.stop();
  capture.resetToWaiting();
  input.setSize(1, 500);
  input.clear();
  capture.processBlock(input, true);
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.replacementToken == 0);
}

void replacingCaptureRejectsAnUnknownPositionOrForwardSeek() {
  NonAraCaptureController capture;
  capture.prepare(1000.0, 1, 2);
  juce::AudioBuffer<float> input(1, 600);
  input.clear();

  capture.resetToWaiting(21);
  capture.processBlock(input, true);
  CHECK(capture.shouldFinalize());
  NonAraCaptureController::FinalizeResult result;
  CHECK(!capture.finalizeCapture(1000.0, result));
  CHECK(result.replacementToken == 21);

  capture.resetToWaiting(22);
  capture.processBlock(input, true, 3000);
  capture.processBlock(input, true, 5000);
  CHECK(capture.shouldFinalize());
  CHECK(!capture.finalizeCapture(1000.0, result));
  CHECK(result.replacementToken == 22);

  capture.resetToWaiting(23);
  capture.processBlock(input, true, 3000);
  capture.processBlock(input, true, 3000); // A DAW loop closes the contiguous take.
  CHECK(capture.shouldFinalize());
  CHECK(capture.finalizeCapture(1000.0, result));
  CHECK(result.startSample == 3000);
  CHECK(result.numSamples == 600);
  capture.onAnalysisDispatched();

  capture.prepare(1000.0, 1, 1);
  capture.resetToWaiting(24);
  capture.processBlock(input, true, 3000);
  capture.processBlock(input, true, 3600); // A truncated take must not replace the old one.
  CHECK(capture.shouldFinalize());
  CHECK(!capture.finalizeCapture(1000.0, result));
  CHECK(result.replacementToken == 24);
  CHECK(result.numSamples == 0);
}

static void headlessCopyRequiresTheSamePublishedTake() {
  auto source = std::make_shared<Project>();
  auto &audio = source->getAudioData();
  audio.waveform.setSize(1, 64);
  audio.waveform.clear();
  audio.waveform.setSample(0, 10, 0.125f);
  audio.originalWaveform = audio.waveform;
  audio.melSpectrogram = {{0.25f}, {0.75f}};
  audio.f0 = {220.0f, 230.0f};
  audio.timelineOffsetSeconds = 1.25;
  source->addNote(Note(0, 2, 57.0f));
  HeadlessProjectCopy copy(source);
  copy.copyAudio();
  // A capture or a project load can finish while the copy is in flight.
  CHECK(!copy.takeFor(std::make_shared<Project>(*source)));
  source->setReplaceRanges({{1.0, 2.0}});
  auto backend = copy.takeFor(source);
  CHECK(backend && !copy.takeFor(source));
  CHECK(backend->getReplaceRanges() == source->getReplaceRanges());
  CHECK(backend->getAudioData().melSpectrogram == audio.melSpectrogram);
  CHECK(backend->getAudioData().f0 == audio.f0);
  CHECK(backend->getAudioData().timelineOffsetSeconds == 1.25);
  CHECK(backend->getAudioData().originalWaveform.getSample(0, 10) == 0.125f);
  CHECK(backend->getNotes().front().getMidiNote() == 57.0f);
  backend->getAudioData().waveform.setSample(0, 10, 0.75f);
  CHECK(audio.waveform.getSample(0, 10) == 0.125f);
}

static void saveBeforeRenderKeepsTheLatestEditAndItsDirtyRange() {
  constexpr int frames = 48;
  auto source = std::make_shared<Project>();
  source->setMacroParameters(std::make_shared<MacroParameters>());
  source->setReplaceRanges({{0.0, 0.5}});
  auto &audio = source->getAudioData();
  audio.sampleRate = SAMPLE_RATE;
  audio.waveform.setSize(1, frames * HOP_SIZE);
  audio.waveform.clear();
  audio.waveform.setSample(0, 100, 0.75f);
  audio.originalWaveform = audio.waveform;
  audio.originalWaveform.setSample(0, 100, 0.5f);
  audio.f0.assign(frames, 220.0f);
  audio.rawF0 = audio.cleanedF0 = audio.denseF0 = audio.baseF0 = audio.f0;
  audio.basePitch.assign(frames, 57.0f);
  audio.deltaPitch.assign(frames, 0.0f);
  audio.voicedMask.assign(frames, true);
  audio.vadMask.assign(frames, true);
  source->addNote(Note(2, 10, 57.0f));

  Project editor(*source);
  auto &note = editor.getNotes().front();
  note.setRenderedEdit(true);
  note.setRenderedFrames(1, 9);
  note.setPitchOffset(2.0f);
  note.setDirty(true);
  note.setSynthDirty(true);
  editor.setF0DirtyRange(1, 12);
  editor.getAudioData().deltaPitch[4] = 0.5f;
  PluginRenderState renders;
  auto waiting = renders.begin(editor, 3, {}, true, source);
  // A range edit while waiting for the lead must survive the transition
  // to synthesis, without replacing the request that owns the dirty flags.
  const std::vector<std::pair<double, double>> ranges{{0.125, 0.25}, {0.375, 0.5}};
  source->setReplaceRanges(ranges);
  const PendingRenderArchive::Metadata rangeUpdate(waiting, source);
  auto render = renders.begin(editor, 3, {}, false, source, waiting);
  CHECK(!renders.finish(waiting));
  CHECK(PendingRenderArchive::editFor(render, source) == waiting->edit);
  CHECK(!PendingRenderArchive::editFor(render, std::make_shared<Project>(*source)));
  const auto ranged = PendingRenderArchive::editFor(render, source, rangeUpdate);
  CHECK(ranged && ranged->getReplaceRanges() == ranges);
  CHECK(waiting->edit->getReplaceRanges() != ranges);

  // A shared-key refresh publishes a second revision during the same job.
  // A save that pinned either revision cannot read later live changes.
  source->setPitchReferenceHz(442);
  source->setProjectKey(7, ScaleMode::Minor);
  const PendingRenderArchive::Metadata keyUpdate(render, source);
  source->setPitchReferenceHz(435);
  source->setProjectKey(3, ScaleMode::Major);
  source->setReplaceRanges({});
  const PendingRenderArchive::Metadata clearedUpdate(render, source);
  const auto cleared = PendingRenderArchive::editFor(render, source, clearedUpdate);
  CHECK(cleared && cleared->getReplaceRanges().empty());
  const auto edit = PendingRenderArchive::editFor(render, source, keyUpdate);
  CHECK(edit && edit->getReplaceRanges() == ranges);
  CHECK(edit->getPitchReferenceHz() == 442 && edit->getProjectKeyRoot() == 7);
  CHECK(PendingRenderArchive::editFor(render, source, rangeUpdate)->getPitchReferenceHz() == 440);
  CHECK(renders.current() == render);
  // The renderer may already have overwritten its own samples and cleared
  // the flags by the time the host asks for a save.
  editor.getAudioData().waveform.clear();
  editor.clearAllDirty();
  editor.getAudioData().deltaPitch[4] = 1.0f;
  note.setPitchOffset(3.0f);

  juce::MemoryOutputStream out;
  const auto metadata = juce::JSON::toString(ProjectSerializer::toJson(*edit, false, false), false);
  CHECK(ProjectSerializer::toBinaryArchive(*edit, out,
      ProjectSerializer::BinaryArchiveMode::selfContained, metadata, &audio));
  const auto archiveBytes = out.getDataSize();
  CHECK(PendingRenderArchive::write(out, *edit));
  Project loaded;
  loaded.setMacroParameters(std::make_shared<MacroParameters>());
  CHECK(ProjectSerializer::fromBinaryArchive(loaded, out.getData(), archiveBytes));
  CHECK(loaded.getReplaceRanges() == ranges);
  CHECK(loaded.getPitchReferenceHz() == 442 && loaded.getProjectKeyRoot() == 7);
  CHECK(loaded.getProjectKeyMode() == ScaleMode::Minor);
  CHECK(loaded.getAudioData().waveform.getSample(0, 100) == 0.75f);
  CHECK(loaded.getAudioData().originalWaveform.getSample(0, 100) == 0.5f);
  CHECK(loaded.getAudioData().deltaPitch[4] == 0.5f);
  CHECK(loaded.getNotes().front().getPitchOffset() == 2.0f);
  const auto *tail = static_cast<const char *>(out.getData()) + archiveBytes;
  const auto bytes = out.getDataSize() - archiveBytes;
  CHECK(!PendingRenderArchive::restore(nullptr, 0, loaded)); // Older archive.
  CHECK(!PendingRenderArchive::restore(tail, bytes - 1, loaded));
  auto malformed = juce::MemoryBlock(tail, bytes);
  auto *data = static_cast<char *>(malformed.getData());
  data[4] = 2; // Unknown version.
  CHECK(!PendingRenderArchive::restore(data, bytes, loaded));
  data[4] = 1;
  data[PendingRenderArchive::headerBytes] = 4; // Unknown flag.
  CHECK(!PendingRenderArchive::restore(data, bytes, loaded));
  CHECK(!loaded.hasF0DirtyRange() && !loaded.hasDirtyNotes());
  CHECK(PendingRenderArchive::restore(tail, bytes, loaded));
  CHECK(loaded.getF0DirtyRange() == std::make_pair(1, 12));
  CHECK(loaded.getNotes().front().isDirty() && loaded.getNotes().front().isSynthDirty());
  CHECK(loaded.getNotes().front().getRenderedStartFrame() == 1);
  CHECK(loaded.getNotes().front().getRenderedEndFrame() == 9);
  auto outside = loaded.makeLightCopy(false, false);
  outside->getNotes().front().setRenderedFrames(-3, 9999);
  juce::MemoryOutputStream bounded;
  CHECK(PendingRenderArchive::write(bounded, *outside));
  CHECK(PendingRenderArchive::restore(bounded.getData(), bounded.getDataSize(), *outside));
  CHECK(outside->getNotes().front().getRenderedStartFrame() == 0);
  CHECK(outside->getNotes().front().getRenderedEndFrame() ==
        static_cast<int>(outside->getAudioData().f0.size()));
  CHECK(renders.finish(render));
  CHECK(!PendingRenderArchive::editFor(renders.current(), source));

  // A second host load must cancel the queued recovery before the old
  // delivery can run, even when a backend address happens to be reused.
  auto recovery = renders.begin(loaded, 0, {}, false, source);
  renders.clear();
  loaded.setReplaceRanges({});
  loaded.setPitchReferenceHz(435);
  auto replacement = renders.begin(loaded, 0, {}, false, source);
  CHECK(!renders.finish(recovery) && renders.current() == replacement);
  const auto latest = PendingRenderArchive::editFor(replacement, source, keyUpdate);
  CHECK(latest && latest == replacement->edit && latest->getReplaceRanges().empty());
  CHECK(latest->getPitchReferenceHz() == 435);
}

int main() {
  saveBeforeRenderKeepsTheLatestEditAndItsDirtyRange();
  headlessCopyRequiresTheSamePublishedTake();
  captureStorageIsAllocatedOnlyWhenArmed();
  capturePreservesTimelineAndWaitsForStop();
  captureKeepsUnwrittenChunksSilentAcrossTakes();
  captureFinalizesWhenHostNeverSendsStoppedBlock();
  captureStartsAtTheActualTimelineOrigin();
  playbackHonorsSmallHostSeeks();
  cacheOwnsThePublishedProject();
  playbackPublishesReplacementRangesWithAudio();
  playbackReclaimsOnlyCompletedFadesOnTheControlThread();
  playbackPinsAudioAndMaskThroughPublication();
  playbackSkipsDryCopiesOnlyForEntireWetBlocks();
  playbackHandlesShortSlicesAndMissingChannels();
  collectionRetainsTheSourceForLocalResampling();
  lifecycleCompletesPendingCacheAndDropsDetachedAudio();
  localizedResamplingMatchesFullConversion();
  punchOutKeepsTheTake();
  replacingCaptureKeepsItsTokenThroughFinalization();
  replacingCaptureRejectsAnUnknownPositionOrForwardSeek();
  std::cout << "Non-ARA lifecycle tests passed\n";
}
