#include "PluginProcessor.h"
#include "../Models/ProjectRegionSlice.h"
#include "../Utils/AnalysisChannel.h"
#include "UnisonCoordinator.h"
#include "KeyReceiver.h"
#include "../Utils/AudioResampler.h"
#include "../Audio/EditorController.h"
#include "../Audio/AnalysisLimits.h"
#include "../Undo/PitchUndoManager.h"
#include "../Models/ProjectModificationRanges.h"
#include "../Models/ProjectSerializer.h"
#include "../UI/IMainView.h"
#include "../Utils/Localization.h"
#include "../Utils/Constants.h"
#include "../Utils/TimelineFrameSnap.h"
#include "InstanceRegistry.h"
#include "../Models/ProjectTimelineOffset.h"
#include "../Utils/ReplaceRanges.h"
#include "../Utils/PerfTrace.h"
#include "../Utils/MelSpectrogram.h"
#include "../Utils/OnnxRuntime.h"
#include "../Utils/OnnxRuntimeLoader.h"
#include "ARADocumentController.h"
#include "AraDiagnostics.h"
#include "PitchNetAudioModification.h"
#include "PluginEditor.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {
// The project is stored in modification time and spans the whole modification.
// A region move must therefore change only which span is highlighted - never
// timelineOffsetSeconds, which would pad the synthesised waveform with leading
// silence and shift every published sample.
void stampSpanInModificationTime(Project &project,
                                 juce::int64 startSampleInModification,
                                 double lengthSeconds,
                                 double modificationRate) {
  auto &audioData = project.getAudioData();
  audioData.timelineOffsetSeconds = 0.0;
  if (modificationRate <= 0.0 || lengthSeconds <= 0.0) {
    audioData.playbackRegionRanges.clear();
    return;
  }

  const double start =
      static_cast<double>(startSampleInModification) / modificationRate;

  // Clamp to the audio that actually exists. The span marks which part of the
  // modification this region covers; it must never claim content past the end
  // of the take, because consumers size the canvas and the render from it. A
  // span reaching beyond the audio grows the rendered waveform by the excess,
  // which then publishes as leading silence and compounds on every edit.
  const double duration = audioData.getDuration();
  double end = start + lengthSeconds;
  if (duration > 0.0)
    end = std::min(end, duration);
  if (end <= start) {
    audioData.playbackRegionRanges.clear();
    return;
  }
  audioData.playbackRegionRanges = {{start, end}};
}

#if JucePlugin_Enable_ARA
void stampRegionSpanInModificationTime(Project &project,
                                       juce::ARAPlaybackRegion *region) {
  auto *modification = region != nullptr ? region->getAudioModification()
                                         : nullptr;
  auto *source = modification != nullptr ? modification->getAudioSource()
                                         : nullptr;
  stampSpanInModificationTime(
      project,
      region != nullptr ? region->getStartInAudioModificationSamples() : 0,
      region != nullptr ? std::max(0.0, region->getEndInPlaybackTime() -
                                            region->getStartInPlaybackTime())
                        : 0.0,
      source != nullptr ? source->getSampleRate() : 0.0);
}
#endif // JucePlugin_Enable_ARA
} // namespace

namespace {
constexpr std::uint32_t kPluginStateMagic = 0x504E5053u; // PNPS
constexpr int kPluginStateBinaryVersion = 1;

bool writeStateString(juce::OutputStream &out, const juce::String &text) {
  const auto bytes = text.getNumBytesAsUTF8();
  return out.writeInt64(static_cast<juce::int64>(bytes)) &&
         out.write(text.toRawUTF8(), bytes);
}

bool readStateString(juce::MemoryInputStream &in, juce::String &result) {
  if (in.getNumBytesRemaining() < 8)
    return false;
  const auto bytes = in.readInt64();
  if (bytes < 0 || bytes > in.getNumBytesRemaining() || bytes > std::numeric_limits<int>::max())
    return false;
  const auto *text = static_cast<const char *>(in.getData()) + in.getPosition();
  if (std::memchr(text, 0, static_cast<size_t>(bytes)) != nullptr ||
      !juce::CharPointer_UTF8::isValidString(text, static_cast<int>(bytes)))
    return false;
  result = juce::String::fromUTF8(text, static_cast<int>(bytes));
  return in.setPosition(in.getPosition() + bytes);
}

ProjectSerializer::BinaryArchiveMode stateArchiveMode(bool hostBackedARA) {
  using Mode = ProjectSerializer::BinaryArchiveMode;
  // The rollback launcher scopes this preference to a fresh host process.
  // It is never persisted in a project, and cannot change under the save cache.
  static const bool legacy =
      juce::SystemStats::getEnvironmentVariable("PITCHNET_SAVE_LEGACY_V10", {}) == "1";
  return hostBackedARA ? Mode::hostBackedARA
                       : legacy ? Mode::selfContained : Mode::compactSelfContained;
}

#if JucePlugin_Enable_ARA
// Bring synthesized output back to the persistent region Project without
// replacing the Project, its note vector, or the F0 vectors referenced by undo
// actions. Analysis/edit data remains authoritative in the persistent object.
void mergeRenderedState(Project &target, const Project &rendered) {
  auto &targetAudio = target.getAudioData();
  const auto &renderedAudio = rendered.getAudioData();
  targetAudio.waveform.makeCopyOf(renderedAudio.waveform);
  targetAudio.timelineOffsetSeconds = renderedAudio.timelineOffsetSeconds;
  targetAudio.playbackRegionRanges = renderedAudio.playbackRegionRanges;

  auto &targetNotes = target.getNotes();
  const auto &renderedNotes = rendered.getNotes();
  if (targetNotes.size() == renderedNotes.size()) {
    for (size_t i = 0; i < targetNotes.size(); ++i) {
      const auto &renderedNote = renderedNotes[i];
      targetNotes[i].setRenderedEdit(renderedNote.hasRenderedEdit());
      targetNotes[i].setSynthDirty(renderedNote.isSynthDirty());
    }
  }
}

// Some AAX hosts deactivate an effect as soon as a rendered block contains an
// invalid or out-of-range sample. Keep this as the final ARA handoff so it
// covers both normal preview and temporary drag-audition output.
// Elsewhere peaks above 0 dBFS are the mixer's to deal with.
void sanitiseARAOutput(juce::AudioBuffer<float> &buffer, bool clip) noexcept {
  for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
    auto *samples = buffer.getWritePointer(channel);
    for (int sample = 0; sample < buffer.getNumSamples(); ++sample) {
      const float value = samples[sample];
      samples[sample] = !std::isfinite(value) ? 0.0f
                        : clip ? juce::jlimit(-1.0f, 1.0f, value)
                               : value;
    }
  }
}

bool projectAppearsToCoverRegion(const Project &project, double regionStart,
                                 double regionEnd) {
  const auto &audioData = project.getAudioData();
  if (audioData.f0.empty())
    return false;

  constexpr double epsilon = 1.0e-3;
  if (std::abs(audioData.timelineOffsetSeconds - regionStart) <= epsilon)
    return true;

  for (const auto &[start, end] : audioData.playbackRegionRanges)
    if (std::abs(start - regionStart) <= epsilon &&
        std::abs(end - regionEnd) <= epsilon)
      return true;

  return false;
}

bool projectHasRestorableAnalysisData(const Project &project) {
  const auto &audioData = project.getAudioData();
  // Host-backed ARA region archives contain the analysis/edit shell but omit
  // project-level audio and mel buffers. Those are rebuilt from the ARA source
  // plus the processed-region render before the project becomes editable.
  if (audioData.f0.empty())
    return false;

  const int f0Size = static_cast<int>(audioData.f0.size());
  for (const auto &note : project.getNotes()) {
    if (note.getStartFrame() < 0 || note.getEndFrame() > f0Size)
      return false;
  }

  return true;
}

// archivedRegionKeyForLiveKey() lived here to bridge the two key families.
// There is one family now - the modification's live key - so every caller that
// tried the live slot and then the archived one collapses to a single lookup.

bool clearProcessedRegionAudio(PitchNetAudioModification *modification) {
  if (modification == nullptr)
    return false;

  const bool cleared = modification->hasProcessedAudio();
  modification->clearProcessedAudio();
  return cleared;
}
#endif
} // namespace

// ============================================================================
// Parameter Layout
// ============================================================================

juce::AudioProcessorValueTreeState::ParameterLayout
PitchNetAudioProcessor::createParameterLayout() {
  std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

  // Bypass — standard host bypass
  params.push_back(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{PARAM_BYPASS, 1}, "Bypass", false));

  // Output Gain — post-processing volume in dB
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{PARAM_OUTPUT_GAIN, 1}, "Output Gain",
      juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f));

  // Dry/Wet — blend between original and processed (0-100%)
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{PARAM_DRY_WET, 1}, "Dry/Wet",
      juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 100.0f));

  // Global Pitch Offset — semitone shift applied to entire project
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{PARAM_PITCH_OFFSET, 1}, "Pitch Offset",
      juce::NormalisableRange<float>(-24.0f, 24.0f, 0.01f), 0.0f));

  // Formant Shift — formant preservation shift in semitones
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{PARAM_FORMANT_SHIFT, 1}, "Formant Shift",
      juce::NormalisableRange<float>(-12.0f, 12.0f, 0.01f), 0.0f));

  return {params.begin(), params.end()};
}

// ============================================================================
// Constructor / Destructor
// ============================================================================

PitchNetAudioProcessor::PitchNetAudioProcessor()
#ifndef JucePlugin_PreferredChannelConfigurations
    : AudioProcessor(
          BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
#else
    :
#endif
      apvts(*this, nullptr, "PitchNetParameters", createParameterLayout()),
      tracePlayback(PerfTrace::file() != nullptr) {
  // The standalone app does this at startup; a plug-in instance has no such
  // entry point, so the saved (or system) language is applied here instead.
  Localization::loadFromSettings();

  OnnxRuntimeLoader::ensureLoadedFromLocalDirectory();

  juce::String onnxRuntimeError;
  if (!OnnxRuntime::initialise(&onnxRuntimeError))
  {
    DBG("PitchNet: failed to initialise ONNX Runtime: " + onnxRuntimeError);
    jassertfalse;
  }

  // Cache raw parameter pointers for lock-free audio-thread access
  bypassParamValue = apvts.getRawParameterValue(PARAM_BYPASS);
  outputGainParamValue = apvts.getRawParameterValue(PARAM_OUTPUT_GAIN);
  dryWetParamValue = apvts.getRawParameterValue(PARAM_DRY_WET);
  pitchOffsetParamValue = apvts.getRawParameterValue(PARAM_PITCH_OFFSET);
  formantShiftParamValue = apvts.getRawParameterValue(PARAM_FORMANT_SHIFT);
  araAnalysisController = makeRenderController();
  undoManager = std::make_unique<PitchUndoManager>(100);
  instanceRegistryId = InstanceRegistry::get().add(this);
  UnisonCoordinator::retain();
  KeyReceiver::retain();
}

void PitchNetAudioProcessor::setDoubleGroup(const juce::String &groupId, int role) {
  // Kept in the parameter state, so it is saved with the host project.
  apvts.state.setProperty("doubleGroup", role == InstanceRegistry::None ? juce::String() : groupId,
                          nullptr);
  apvts.state.setProperty("doubleRole", groupId.isEmpty() ? 0 : role, nullptr);
  if (role != InstanceRegistry::Lead)
  {
    apvts.state.setProperty("unisonOn", false, nullptr);
    apvts.state.setProperty("timingOn", false, nullptr);
  }
  InstanceRegistry::get().setGroup(instanceRegistryId, groupId, role);
  if (role != InstanceRegistry::Lead)
  {
    InstanceRegistry::get().setUnison(instanceRegistryId, false, 1.0f);
    InstanceRegistry::get().setTiming(instanceRegistryId, false, 1.0f);
  }
  UnisonCoordinator::poke();
}

std::unique_ptr<EditorController> PitchNetAudioProcessor::makeRenderController() {
  return std::make_unique<EditorController>(false);
}

bool PitchNetAudioProcessor::needsHeadlessBackend() const {
  return !araAnalysisController || !araAnalysisController->getProject();
}

std::shared_ptr<juce::ThreadPool> PitchNetAudioProcessor::acquireHeadlessWorkers() {
  // Join workers when the last client is destroyed. A process-lifetime
  // pool would try to stop its threads under the DLL loader lock.
  static std::mutex poolMutex;
  static std::weak_ptr<juce::ThreadPool> sharedPool;
  const std::lock_guard<std::mutex> lock(poolMutex);
  auto pool = sharedPool.lock();
  if (!pool) {
    pool = std::make_shared<juce::ThreadPool>(AnalysisLimits::system().hostJobs);
    sharedPool = pool;
  }
  return pool;
}

bool PitchNetAudioProcessor::prepareHeadlessBackendAsync() {
  if (mainComponent || !araAnalysisProjectSnapshot || !needsHeadlessBackend())
    return false;
  if (preparingHeadlessBackend.exchange(true))
    return true;

  // A long capture can take tens of milliseconds to copy. Never give a
  // worker the editor or the mutable backend. Only install a complete copy
  // if this exact take still needs it when we return to the message thread.
  auto copy = std::make_shared<HeadlessProjectCopy>(araAnalysisProjectSnapshot);
  if (!headlessCopyPool)
    headlessCopyPool = acquireHeadlessWorkers();
  headlessCopyPool->addJob([delivery = captureDelivery, copy, id = instanceRegistryId] {
    {
      PerfTrace::Scope scope("headless audio worker #" + juce::String((juce::int64)id));
      copy->copyAudio();
    }
    juce::MessageManager::callAsync([delivery, copy] {
      const std::lock_guard<std::mutex> lock(delivery->mutex);
      auto *owner = delivery->owner;
      if (!owner)
        return;
      owner->preparingHeadlessBackend.store(false);
      if (owner->mainComponent || !owner->needsHeadlessBackend())
        return;
      if (auto backend = copy->takeFor(owner->araAnalysisProjectSnapshot)) {
        if (!owner->araAnalysisController)
          owner->araAnalysisController = makeRenderController();
        owner->araAnalysisController->setProject(std::move(backend));
        owner->headlessBackendCurrent = true;
      }
    });
  });
  return true;
}

void PitchNetAudioProcessor::editAndRenderHeadless(
    const std::function<bool(Project &)> &edit) {
  if (mainComponent != nullptr || araAnalysisProjectSnapshot == nullptr)
    return;
  if (!araAnalysisController)
    araAnalysisController = makeRenderController();
  // The snapshot is what this track plays; the render backend takes it over
  // (one copy, the same one requestPluginProjectRender would make).
  if (auto *synth = araAnalysisController->getIncrementalSynth();
      synth->isSynthesizing())
    synth->waitForProjectRelease();
  auto *backend = araAnalysisController->getProject();
  if (backend == nullptr) {
    PerfTrace::Scope copyScope("headless materialize #" + juce::String((juce::int64) instanceRegistryId));
    araAnalysisController->setProject(std::make_unique<Project>(*araAnalysisProjectSnapshot));
    backend = araAnalysisController->getProject();
  } else if (!headlessBackendCurrent) {
    PerfTrace::Scope perfScope("headless backend copy #" + juce::String((juce::int64) instanceRegistryId));
    *backend = *araAnalysisProjectSnapshot;
  }
  headlessBackendCurrent = backend != nullptr;
  if (backend && backend->getAudioData().deferredMel)
    ProjectSerializer::restoreMel(backend->getAudioData());
  if (backend != nullptr && edit(*backend))
    requestPluginProjectRender(*backend);
}

void PitchNetAudioProcessor::rerenderForEngineSwitch() {
  pitchHistory = {};
  if (mainComponent != nullptr) {
    mainComponent->refreshSynthesisEngine();
    if (auto *project = mainComponent->getProject();
        project != nullptr && project->markEditedNotesForResynthesis())
      mainComponent->notifyProjectEditedExternally(true);
    return;
  }
  editAndRenderHeadless([](Project &project) { return project.markEditedNotesForResynthesis(); });
}

void PitchNetAudioProcessor::setUnison(bool on, float strength) {
  apvts.state.setProperty("unisonOn", on, nullptr);
  apvts.state.setProperty("unisonStrength", strength, nullptr);
  InstanceRegistry::get().setUnison(instanceRegistryId, on, strength);
  UnisonCoordinator::poke();
}

void PitchNetAudioProcessor::setTiming(bool on, float strength) {
  apvts.state.setProperty("timingOn", on, nullptr);
  apvts.state.setProperty("timingStrength", strength, nullptr);
  InstanceRegistry::get().setTiming(instanceRegistryId, on, strength);
  UnisonCoordinator::poke();
}

void PitchNetAudioProcessor::restoreDoubleGroupFromState() {
  const auto &state = apvts.state;
  InstanceRegistry::get().setGroup(instanceRegistryId,
                                   state.getProperty("doubleGroup", juce::String()).toString(),
                                   static_cast<int>(state.getProperty("doubleRole", 0)));
  InstanceRegistry::get().setUnison(instanceRegistryId,
                                    static_cast<bool>(state.getProperty("unisonOn", false)),
                                    static_cast<float>(state.getProperty("unisonStrength", 1.0)));
  InstanceRegistry::get().setTiming(instanceRegistryId,
                                    static_cast<bool>(state.getProperty("timingOn", false)),
                                    static_cast<float>(state.getProperty("timingStrength", 1.0)));
}

void PitchNetAudioProcessor::updateTrackProperties(
    const TrackProperties &properties) {
  // The host's track / mixer-channel name and colour, for the track list
  // other instances show. May arrive on any thread; the registry locks.
  const juce::String name = properties.name.value_or(juce::String());
  // A fully transparent value means "no colour" (some hosts send 0).
  const bool hasColour = properties.colourARGB.has_value() &&
                         juce::Colour(*properties.colourARGB).getAlpha() > 0;
  InstanceRegistry::get().setTrackInfo(
      instanceRegistryId, name,
      hasColour ? juce::Colour(*properties.colourARGB).withAlpha(1.0f)
                : juce::Colour(),
      hasColour);
}

// Destructor is defined at the bottom of this file, after ARADocumentController.h
// is included, so the ARA build can detach the document-controller binding.

// ============================================================================
// AudioProcessor Info
// ============================================================================

const juce::String PitchNetAudioProcessor::getName() const {
  return JucePlugin_Name;
}

bool PitchNetAudioProcessor::acceptsMidi() const {
#if JucePlugin_WantsMidiInput
  return true;
#else
  return false;
#endif
}

bool PitchNetAudioProcessor::producesMidi() const {
#if JucePlugin_ProducesMidiOutput
  return true;
#else
  return false;
#endif
}

bool PitchNetAudioProcessor::isMidiEffect() const {
#if JucePlugin_IsMidiEffect
  return true;
#else
  return false;
#endif
}

#if JucePlugin_Enable_ARA
juce::AudioProcessorARAExtension *
PitchNetAudioProcessor::getARAClientExtensions() {
  return this;
}
#endif

// ============================================================================
// Prepare / Release
// ============================================================================

void PitchNetAudioProcessor::prepareToPlay(double sampleRate,
                                            int samplesPerBlock) {
  // Re-activation in the middle of a take means the host stopped. Finish the
  // take at the rate it was recorded at instead of letting prepare() below
  // discard it and silently re-arm.
  finalizeCaptureForHostStop();

  reportPlayback();
  hostSampleRate = sampleRate;
  lastOutputGain = lastWetAmount = -1.0f;
  flTimeline = {};
  realtimeProcessor.prepareToPlay(sampleRate, samplesPerBlock);
  playbackDryScratch.setSize(getMainBusNumOutputChannels(),
                             std::max(1, samplesPerBlock), false, false, true);

  // Report zero latency — PitchNet uses pre-computed audio buffers,
  // so output at time T corresponds to input at time T (no analysis delay).
  setLatencySamples(0);

#if JucePlugin_Enable_ARA
  prepareToPlayForARA(sampleRate, samplesPerBlock,
                      getMainBusNumOutputChannels(), getProcessingPrecision());

  // Rebuild the headless playback buffer now that the host sample rate is known
  // and the ARA renderers exist. This makes UI-closed playback ready at the
  // correct rate (fixing the buzz that came from falling back to the raw ARA
  // source) regardless of whether state restore ran before or after this.
  if (isPlaybackRenderer())
    ensureHeadlessAraBinding();
#endif

  // Non-ARA capture controller.
  //
  // prepare() resizes the capture buffer and returns the controller to Idle,
  // which silently disarms a capture the user has already asked for. Hosts
  // call prepareToPlay whenever they (re)activate the plug-in, and several do
  // so between arming and the first block of audio - Audacity activates on
  // play, so an armed capture never saw a single sample there. Arming is the
  // user's intent, not DSP state, so carry it across.
  const bool wasArmed = isCaptureArmed();
  captureController->prepare(sampleRate, getMainBusNumOutputChannels(),
                             MAX_CAPTURE_SECONDS);
  if (wasArmed)
    captureController->resetToWaiting(activeReplacement.load());
  triggerAsyncUpdate();

  // Preparing the processor is a lifecycle operation, so this is the safe
  // place to rebuild a UI-closed playback buffer for the current host rate.
  // Never defer this to processBlock(): setProject() copies/resamples the
  // complete project waveform and takes a lock.
#if JucePlugin_Enable_ARA
  // ARA playback renderers were already handled by ensureHeadlessAraBinding()
  // above; this branch is for an ordinary/non-ARA instance of the same binary.
  if (!isPlaybackRenderer() && !mainComponent && araAnalysisProjectSnapshot)
    bindRealtimeProcessorHeadless();
#else
  if (!mainComponent && araAnalysisProjectSnapshot)
    bindRealtimeProcessorHeadless();
#endif

  // Non-ARA offline rendering may start immediately after preparation. The
  // cache worker only resamples a private waveform snapshot and never waits
  // for host/message-thread work, so it is safe to finish here, not in DSP.
#if JucePlugin_Enable_ARA
  if (!isPlaybackRenderer())
#endif
    realtimeProcessor.waitForPendingUpdate();
}

void PitchNetAudioProcessor::reportPlayback() const {
  if (tracePlayback)
    PerfTrace::mark("playback #" + juce::String((juce::int64) instanceRegistryId) +
                    " playing " + juce::String((juce::int64) playingBlocks.load()) +
                    " cached " + juce::String((juce::int64) cacheBlocks.load()) +
                    " changed " + juce::String((juce::int64) changedBlocks.load()) +
                    " FL " + juce::String(int(flStudioVst3)));
}

void PitchNetAudioProcessor::releaseResources() {
  reportPlayback();
  realtimeProcessor.collectRetiredCaches();
  // Adobe Audition deactivates the plug-in when the transport stops and never
  // delivers a stopped block, so the take must be finished here.
  finalizeCaptureForHostStop();
#if JucePlugin_Enable_ARA
  releaseResourcesForARA();
#endif
}

// ============================================================================
// Bus Layout
// ============================================================================

#if !JucePlugin_PreferredChannelConfigurations
bool PitchNetAudioProcessor::isBusesLayoutSupported(
    const BusesLayout &layouts) const {
  if (layouts.getMainOutputChannelSet() != layouts.getMainInputChannelSet())
    return false;
  auto out = layouts.getMainOutputChannelSet();
  return out == juce::AudioChannelSet::mono() ||
         out == juce::AudioChannelSet::stereo();
}
#endif

// ============================================================================
// Mode Detection
// ============================================================================

bool PitchNetAudioProcessor::isARAModeActive() const {
#if JucePlugin_Enable_ARA
  if (auto *editor = getActiveEditor()) {
    if (auto *araEditor =
            dynamic_cast<juce::AudioProcessorEditorARAExtension *>(editor)) {
      if (auto *editorView = araEditor->getARAEditorView()) {
        return editorView->getDocumentController() != nullptr;
      }
    }
  }
#endif
  return false;
}

HostCompatibility::HostInfo PitchNetAudioProcessor::getHostInfo() const {
  return HostCompatibility::detectHost(
      const_cast<PitchNetAudioProcessor *>(this));
}

juce::String PitchNetAudioProcessor::getHostStatusMessage() const {
  auto hostInfo = getHostInfo();
  bool araActive = isARAModeActive();

  if (hostInfo.type != HostCompatibility::HostType::Unknown) {
    if (araActive)
      return hostInfo.name + " - ARA Mode";
    if (hostInfo.supportsARA)
      return hostInfo.name + " - Non-ARA (ARA Available)";
    return hostInfo.name + " - Non-ARA Mode";
  }
  return araActive ? "ARA Mode" : "Non-ARA Mode";
}

// ============================================================================
// Output Processing (Bypass, Dry/Wet, Gain)
// ============================================================================

void PitchNetAudioProcessor::applyOutputProcessing(
    juce::AudioBuffer<float> &processedBuffer,
    const juce::AudioBuffer<float> &dryBuffer, float dryWetPercent) {
  const int numSamples = processedBuffer.getNumSamples();
  const int numChannels = processedBuffer.getNumChannels();

  // Apply dry/wet mix
  const float wetAmount = dryWetPercent / 100.0f;
  const float wetBefore = lastWetAmount < 0.0f ? wetAmount : lastWetAmount;
  lastWetAmount = wetAmount;
  if (wetAmount < 1.0f || wetBefore < 1.0f) {
    const float wetStep = numSamples > 0 ? (wetAmount - wetBefore) / numSamples : 0.0f;
    const int dryChannels =
        std::min(numChannels, dryBuffer.getNumChannels());
    const int drySamples =
        std::min(numSamples, dryBuffer.getNumSamples());

    for (int ch = 0; ch < dryChannels; ++ch) {
      // processed = dry * dryAmount + wet * wetAmount
      const float *dryData = dryBuffer.getReadPointer(ch);
      float *wetData = processedBuffer.getWritePointer(ch);
      for (int i = 0; i < drySamples; ++i) {
        const float wet = wetBefore + wetStep * static_cast<float>(i + 1);
        wetData[i] = dryData[i] * (1.0f - wet) + wetData[i] * wet;
      }
    }
  }

  applyOutputGain(processedBuffer);
}

void PitchNetAudioProcessor::applyOutputGain(juce::AudioBuffer<float> &buffer) {
  const float db = outputGainParamValue->load();
  const float gain = std::abs(db) > 0.01f ? std::pow(10.0f, db / 20.0f) : 1.0f;
  const float before = lastOutputGain < 0.0f ? gain : lastOutputGain;
  lastOutputGain = gain;
  if (gain != 1.0f || before != 1.0f)
    buffer.applyGainRamp(0, buffer.getNumSamples(), before, gain);
}

// ============================================================================
// Parameter Change Detection (Audio Thread -> Message Thread)
// ============================================================================

void PitchNetAudioProcessor::updateEditorAutomation() {
  // The editor calls this on the message thread. Only the APVTS values are
  // shared with the host, so automation never follows an editor pointer from
  // the audio thread or queues work for a window that is closing.
  if (!mainComponent || isPluginRenderBusy() ||
      (regionCanvasController && regionCanvasController->getIncrementalSynth()->isSynthesizing()))
    return;
  auto *project = mainComponent->getProject();
  if (!project)
    return;

  const float pitch = pitchOffsetParamValue->load();
  const float formant = formantShiftParamValue->load();
  const bool pitchChanged = std::abs(pitch - cachedPitchOffset.load()) > 0.001f;
  const bool formantChanged = std::abs(formant - cachedFormantShift.load()) > 0.001f;
  if (!pitchChanged && !formantChanged)
    return;
  cachedPitchOffset.store(pitch);
  cachedFormantShift.store(formant);

  if (std::abs(project->getGlobalPitchOffset() - pitch) <= 0.001f &&
      std::abs(project->getFormantShift() - formant) <= 0.001f)
    return;
  project->setGlobalPitchOffset(pitch);
  project->setFormantShift(formant);
  mainComponent->triggerResynthesis();
}

// ============================================================================
// Process Block
// ============================================================================

void PitchNetAudioProcessor::processBlock(juce::AudioBuffer<float> &buffer,
                                           juce::MidiBuffer &midiMessages) {
  juce::ignoreUnused(midiMessages);
  juce::ScopedNoDenormals noDenormals;
  const auto position = transportController.processBlock(
      getPlayHead(), hostSampleRate, flStudioVst3 ? &flTimeline : nullptr, buffer.getNumSamples());

  // Check bypass — if bypassed, pass through input unchanged
  const bool bypassed = bypassParamValue->load() >= 0.5f;
  if (bypassed)
    return; // Input buffer passes through unchanged

#if JucePlugin_Enable_ARA
  // ARA mode: let ARA renderer handle audio, then apply output processing.
  // Do not call isARAModeActive() here; it queries the editor and must only run
  // on the message thread.
  {
    if (processBlockForARA(buffer, isRealtime(), getPlayHead())) {
      // ARA playback has no meaningful input/dry buffer. The playback renderer
      // replaces the buffer from ARA audio modifications or original sources,
      // so mixing against the host input can mute playback when that input is
      // silent. Keep only the final output gain here.
      applyOutputGain(buffer);
      sanitiseARAOutput(buffer, wrapperType == wrapperType_AAX);
      return;
    }
  }
#endif

  // Unknown transport is not evidence that recording stopped.
  if (position)
    processNonARAMode(buffer, *position);
}

void PitchNetAudioProcessor::processBlockBypassed(
    juce::AudioBuffer<float> &buffer, juce::MidiBuffer &midiMessages) {
  juce::ignoreUnused(buffer, midiMessages);

  // Transport sync still runs when bypassed so cursor stays in sync
  transportController.processBlock(getPlayHead(), hostSampleRate,
                                   flStudioVst3 ? &flTimeline : nullptr, buffer.getNumSamples());

  // Input passes through unchanged (buffer already contains input)
}

void PitchNetAudioProcessor::processNonARAMode(
    juce::AudioBuffer<float> &buffer,
    const juce::AudioPlayHead::PositionInfo &posInfo) {
  const bool hostIsPlaying = posInfo.getIsPlaying();
  if (!hostIsPlaying) {
    // Let capture observe transport stop while preserving live monitoring.
    const bool captureWasRunning =
        captureController->getState() ==
        NonAraCaptureController::State::Capturing;
    captureController->processBlock(buffer, false);

    if (captureController->shouldFinalize())
      queueCaptureAnalysis();

    if (captureWasRunning)
      disarmCaptureUi();

    // Audition the synthesized edit for the selected range while stopped.
    // Only fires when a project is analyzed and ready, so it never interferes
    // with capture finalization above.
    processPluginPreview(buffer);
    return;
  }

  if (tracePlayback)
    playingBlocks.fetch_add(1, std::memory_order_relaxed);

  if (!isCaptureArmed()) {
    if (realtimeProcessor.isReady())
      processProjectPlayback(buffer, posInfo);
    return;
  }

  // Capture mode
  const auto stateBeforeCapture = captureController->getState();
  std::optional<juce::int64> captureHostPosition;
  if (auto samples = posInfo.getTimeInSamples())
    captureHostPosition = *samples;
  else if (auto seconds = posInfo.getTimeInSeconds())
    captureHostPosition = static_cast<juce::int64>(
        std::llround(*seconds * hostSampleRate));
  if (stateBeforeCapture == NonAraCaptureController::State::WaitingForAudio) {
    liveCaptureSampleRate.store(hostSampleRate);
    liveCaptureTimelineOffsetSeconds.store(std::max(
        0.0, static_cast<double>(captureHostPosition.value_or(0)) / hostSampleRate));
  }
  captureController->processBlock(buffer, hostIsPlaying, captureHostPosition);
  if (captureController->shouldFinalize()) {
    queueCaptureAnalysis();
    disarmCaptureUi();
  }

  // Passthrough during capture
}

void PitchNetAudioProcessor::processProjectPlayback(
    juce::AudioBuffer<float> &buffer,
    const juce::AudioPlayHead::PositionInfo &position) {
  const auto channels = buffer.getNumChannels();
  const auto capacity = playbackDryScratch.getNumSamples();
  if (capacity <= 0 || playbackDryScratch.getNumChannels() < channels)
    return;

  const auto dryWet = dryWetParamValue->load();
  // Every mix, mask and trace operation is bounded by the current block.
  // Reuse the prepared scratch directly, including for a shorter final slice.
  auto &dry = playbackDryScratch;
  for (int offset = 0; offset < buffer.getNumSamples();) {
    const int length = std::min(capacity, buffer.getNumSamples() - offset);
    // These views use the existing channels. PitchNet supports mono or stereo.
    juce::AudioBuffer<float> block(buffer.getArrayOfWritePointers(), channels,
                                   offset, length);
    auto blockPosition = position;
    if (offset != 0) {
      if (auto sample = position.getTimeInSamples())
        blockPosition.setTimeInSamples(*sample + offset);
      if (auto seconds = position.getTimeInSeconds())
        blockPosition.setTimeInSeconds(*seconds + offset / hostSampleRate);
    }
    RealtimePitchProcessor::PlaybackBlock playback(realtimeProcessor);
    // While the mix still glides to fully wet the input is needed too.
    const float leastWet = lastWetAmount < 0.0f ? dryWet : std::min(dryWet, lastWetAmount * 100.0f);
    if (playback.render(block, dry, blockPosition, leastWet, tracePlayback)) {
      applyOutputProcessing(block, dry, dryWet);
      playback.applyReplaceMask(block, dry);
      if (tracePlayback) {
        cacheBlocks.fetch_add(1, std::memory_order_relaxed);
        for (int ch = 0; ch < channels; ++ch)
          if (std::memcmp(block.getReadPointer(ch), dry.getReadPointer(ch),
                          sizeof(float) * static_cast<size_t>(length)) != 0) {
            changedBlocks.fetch_add(1, std::memory_order_relaxed);
            break;
          }
      }
    }
    offset += length;
  }
}

// ============================================================================
// Non-ARA Capture Control
// ============================================================================

void PitchNetAudioProcessor::handleAsyncUpdate() {
  if (wrapperType == wrapperType_AudioUnit)
    updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}
                          .withTailLengthChanged(true));
}

void PitchNetAudioProcessor::startCapture() {
  if (isReplacingCapture() || araAnalysisLoading ||
      captureDeliveryPending.load() == captureEpoch.load() ||
      isPluginRenderBusy() || captureController->getState() != NonAraCaptureController::State::Idle)
    return;
  armCapture(0);
}

bool PitchNetAudioProcessor::canReplaceCapture() const {
  return !isARAModeActive() && !isReplacingCapture() && araAnalysisReady &&
         !araAnalysisLoading && captureDeliveryPending.load() != captureEpoch.load() &&
         !isPluginRenderBusy() &&
         captureController->getState() == NonAraCaptureController::State::Idle &&
         araAnalysisProjectSnapshot && araAnalysisProjectSnapshot->hasSingleCapture() &&
         araAnalysisProjectSnapshot->getReplaceRanges().size() == 1;
}

void PitchNetAudioProcessor::toggleCaptureReplacement() {
  if (const auto token = activeReplacement.load(); token != 0) {
    captureController->stop();
    if (araAnalysisController && araAnalysisController->isLoading())
      araAnalysisController->requestCancelLoading();
    finishCaptureReplacement(token, TR("capture.replace_cancelled"));
    handleAsyncUpdate();
    return;
  }
  if (!canReplaceCapture())
    return;

  const auto token = ++nextReplacementToken;
  activeReplacement.store(token);
  armCapture(token);
  if (mainComponent)
    mainComponent->setStatusMessage(TR("capture.replace_armed"));
}

void PitchNetAudioProcessor::finishCaptureReplacement(std::uint64_t token,
                                                       const juce::String &status) {
  if (!activeReplacement.compare_exchange_strong(token, 0))
    return;
  if (mainComponent)
    mainComponent->setStatusMessage(status);
}

void PitchNetAudioProcessor::armCapture(std::uint64_t replacementToken) {
  liveCaptureSentSamples = 0;
  liveCaptureHold = NonAraCaptureController::HoldReason::None;
  lastLiveCaptureUpdateMs = 0;
  captureController->resetToWaiting(replacementToken);
  handleAsyncUpdate();
}

void PitchNetAudioProcessor::stopCapture() {
  if (isReplacingCapture())
    return;
  // Transfer off during a take is a punch out - keep the take.
  // Off while still waiting for Play just disarms.
  const auto state = captureController->getState();
  if (state == NonAraCaptureController::State::Capturing)
    captureController->requestPunchOut();
  else if (state == NonAraCaptureController::State::WaitingForAudio)
    captureController->stop();
  else
    return;
  handleAsyncUpdate();
}

void PitchNetAudioProcessor::setReplaceRanges(
    const std::vector<std::pair<double, double>> &ranges) {
  if (araAnalysisProjectSnapshot && araAnalysisProjectSnapshot->getReplaceRanges() != ranges) {
    // The audio and notes remain immutable for a host save. Ranges live in
    // the frozen metadata, which is republished as one revision with the audio.
    araAnalysisProjectSnapshot->setReplaceRanges(ranges);
    if (const auto current = std::atomic_load(&archiveSnapshot);
        current && current->project.get() == araAnalysisProjectSnapshot.get())
      publishArchiveSnapshot(araAnalysisProjectSnapshot);
    bindPublishedRealtimeProject();
  }
  // A pending render also becomes the next snapshot. Its completion must
  // keep range edits made after synthesis started.
  if (araAnalysisController != nullptr)
    if (auto *backend = araAnalysisController->getProject();
        backend && (headlessBackendCurrent || pluginRender.covers(*backend)))
      backend->setReplaceRanges(ranges);
}

bool PitchNetAudioProcessor::bindPublishedRealtimeProject() {
  if (!araAnalysisProjectSnapshot || isARAModeActive())
    return false;
  realtimeProcessor.setProjectSnapshot(araAnalysisProjectSnapshot);
  return true;
}

void PitchNetAudioProcessor::bindRealtimeProcessorHeadless() {
  if (mainComponent != nullptr)
    return; // an open editor drives the binding
  if (!araAnalysisProjectSnapshot)
    return; // nothing analyzed yet
  realtimeProcessor.setProjectSnapshot(araAnalysisProjectSnapshot);
}

void PitchNetAudioProcessor::startPluginPreview(double startSeconds,
                                                double endSeconds) {
  pluginPreview.startSeconds.store(std::max(0.0, startSeconds));
  pluginPreview.endSeconds.store(std::max(0.0, endSeconds));
  pluginPreview.restart.store(true);
  pluginPreview.active.store(true);
}

void PitchNetAudioProcessor::stopPluginPreview() {
  pluginPreview.active.store(false);
}

void PitchNetAudioProcessor::startPluginAudition(
    const juce::AudioBuffer<float> &buffer, double sampleRate) {
  if (buffer.getNumSamples() <= 0)
    return;

  // Drag and piano-key audition buffers are produced at the Project's sample
  // rate, which is not necessarily the current host rate (for example after a
  // session-rate change or when restoring captured state). The audio-thread
  // loop below deliberately uses integer cursors, so publish host-rate audio
  // here rather than letting one source sample incorrectly equal one host
  // sample.
  const double sourceRate =
      std::isfinite(sampleRate) && sampleRate > 0.0 ? sampleRate : 44100.0;
  const double targetRate =
      std::isfinite(hostSampleRate) && hostSampleRate > 0.0
          ? hostSampleRate
          : sourceRate;
  auto preview = std::make_shared<juce::AudioBuffer<float>>();

  if (juce::approximatelyEqual(sourceRate, targetRate)) {
    preview->makeCopyOf(buffer);
  } else {
    const int sourceSamples = buffer.getNumSamples();
    const auto scaledLength = static_cast<juce::int64>(std::llround(
        static_cast<double>(sourceSamples) * targetRate / sourceRate));
    const int outputSamples = static_cast<int>(juce::jlimit<juce::int64>(
        1, std::numeric_limits<int>::max(), scaledLength));
    preview->setSize(buffer.getNumChannels(), outputSamples);

    const double sourceStep = sourceRate / targetRate;
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
      const auto *source = buffer.getReadPointer(channel);
      auto *output = preview->getWritePointer(channel);
      for (int sample = 0; sample < outputSamples; ++sample) {
        const double sourcePosition = std::min(
            static_cast<double>(sourceSamples - 1), sample * sourceStep);
        const int left = static_cast<int>(sourcePosition);
        const int right = std::min(sourceSamples - 1, left + 1);
        const float fraction = static_cast<float>(sourcePosition - left);
        output[sample] =
            source[left] + fraction * (source[right] - source[left]);
      }
    }
  }

  std::atomic_store(&pluginAuditionBuffer, std::move(preview));
  pluginPreview.restart.store(true);
  pluginPreview.active.store(true);
}

void PitchNetAudioProcessor::stopPluginAudition() {
  std::atomic_store(&pluginAuditionBuffer,
                    std::shared_ptr<juce::AudioBuffer<float>>{});
  stopPluginPreview();
}

bool PitchNetAudioProcessor::processPluginPreview(
    juce::AudioBuffer<float> &buffer) {
  // Only an audition that is still sounding has something to fade out of.
  const bool wasSounding = std::exchange(auditionSounding, false);
  if (!pluginPreview.active.load())
    return false;

  const int numSamples = buffer.getNumSamples();
  const int numChannels = buffer.getNumChannels();

  // A fresh preview request restarts playback from the start of the range.
  if (pluginPreview.restart.exchange(false))
    pluginPreviewCursor = 0;

  if (auto audition = std::atomic_load(&pluginAuditionBuffer)) {
    buffer.clear();
    auditionSounding = true;
    if (audition != activePluginAuditionBuffer) {
      previousPluginAuditionBuffer = activePluginAuditionBuffer;
      previousPluginAuditionCursor = pluginAuditionCursor;
      activePluginAuditionBuffer = audition;
      pluginAuditionCursor = 0;
      pluginAuditionTransitionTotal = 4096;
      pluginAuditionTransitionRemaining =
          previousPluginAuditionBuffer && wasSounding ? pluginAuditionTransitionTotal : 0;
    }

    const int sourceSamples = activePluginAuditionBuffer->getNumSamples();
    const int sourceChannels = activePluginAuditionBuffer->getNumChannels();
    if (sourceSamples <= 0 || sourceChannels <= 0)
      return true;

    // Audition snippets are normally mono.  A host still supplies a stereo
    // (or wider) output buffer, so mirror a mono snippet to every output
    // channel instead of leaving everything after channel 0 silent.
    const int channels = sourceChannels == 1
                             ? numChannels
                             : std::min(numChannels, sourceChannels);

    auto renderLoopSample = [](const juce::AudioBuffer<float> &source,
                               juce::int64 cursor, int channel) {
      const int length = source.getNumSamples();
      const int overlap = std::min(8192, std::max(1, length / 2));
      const int overlapStart = length - overlap;
      const int position = static_cast<int>(cursor);
      float value = source.getSample(channel, position);
      if (position >= overlapStart) {
        const float t = static_cast<float>(position - overlapStart) / overlap;
        value = value * std::cos(t * juce::MathConstants<float>::halfPi) +
                source.getSample(channel, position - overlapStart) *
                    std::sin(t * juce::MathConstants<float>::halfPi);
      }
      return value;
    };
    auto advanceLoopCursor = [](const juce::AudioBuffer<float> &source,
                                juce::int64 &cursor) {
      const int length = source.getNumSamples();
      const int overlap = std::min(8192, std::max(1, length / 2));
      if (++cursor >= length)
        cursor -= length - overlap;
    };

    for (int sample = 0; sample < numSamples; ++sample) {
      for (int ch = 0; ch < channels; ++ch) {
        const int sourceChannel = sourceChannels == 1 ? 0 : ch;
        float value = renderLoopSample(*activePluginAuditionBuffer,
                                       pluginAuditionCursor, sourceChannel);
        if (pluginAuditionTransitionRemaining > 0 &&
            previousPluginAuditionBuffer &&
            (previousPluginAuditionBuffer->getNumChannels() == 1 ||
             ch < previousPluginAuditionBuffer->getNumChannels())) {
          const int previousSourceChannel =
              previousPluginAuditionBuffer->getNumChannels() == 1 ? 0 : ch;
          const float oldValue = renderLoopSample(
              *previousPluginAuditionBuffer, previousPluginAuditionCursor,
              previousSourceChannel);
          const float t = 1.0f - static_cast<float>(pluginAuditionTransitionRemaining) /
                                      static_cast<float>(pluginAuditionTransitionTotal);
          value = oldValue * std::cos(t * juce::MathConstants<float>::halfPi) +
                  value * std::sin(t * juce::MathConstants<float>::halfPi);
        }
        buffer.setSample(ch, sample, value);
      }
      advanceLoopCursor(*activePluginAuditionBuffer, pluginAuditionCursor);
      if (pluginAuditionTransitionRemaining > 0 && previousPluginAuditionBuffer)
        advanceLoopCursor(*previousPluginAuditionBuffer,
                          previousPluginAuditionCursor);
      if (pluginAuditionTransitionRemaining > 0)
        --pluginAuditionTransitionRemaining;
    }
    return true;
  }

  if (!realtimeProcessor.isReady())
    return false;

  const double sr = hostSampleRate > 0.0 ? hostSampleRate : 44100.0;
  const auto startSample = static_cast<juce::int64>(
      std::llround(pluginPreview.startSeconds.load() * sr));
  const auto endSample = static_cast<juce::int64>(
      std::llround(pluginPreview.endSeconds.load() * sr));
  const juce::int64 total = endSample - startSample;

  // Active but nothing (more) to play: hold silence until re-triggered or
  // stopped. This mirrors the ARA editor renderer's play-once behaviour.
  buffer.clear();
  if (total <= 0 || pluginPreviewCursor >= total)
    return true;

  // Read the synthesized timeline at the absolute preview position. isPlaying
  // is false so the realtime processor treats this as a one-shot render and
  // does not disturb its streaming cursor.
  const juce::int64 readStart = startSample + pluginPreviewCursor;
  juce::AudioPlayHead::PositionInfo pos;
  pos.setTimeInSamples(readStart);
  pos.setTimeInSeconds(static_cast<double>(readStart) / sr);
  pos.setIsPlaying(false);

  if (!realtimeProcessor.processBlock(buffer, buffer, &pos))
    return true; // not ready / no data -> silence

  const int toCopy = static_cast<int>(
      std::min<juce::int64>(numSamples, total - pluginPreviewCursor));
  if (toCopy < numSamples)
    buffer.clear(toCopy, numSamples - toCopy);

  // The other tracks the Editing Mix Fader lets in.
  if (auto bed = std::atomic_load(&previewMixBed)) {
    const int bedChannels = bed->getNumChannels();
    const int available = static_cast<int>(std::max<juce::int64>(
        0, std::min<juce::int64>(toCopy, bed->getNumSamples() - pluginPreviewCursor)));
    if (bedChannels > 0 && available > 0)
      for (int ch = 0; ch < numChannels; ++ch)
        buffer.addFrom(ch, 0, *bed, std::min(ch, bedChannels - 1),
                       static_cast<int>(pluginPreviewCursor), available);
  }

  pluginPreviewCursor += toCopy;
  return true;
}

void PitchNetAudioProcessor::disarmCaptureUi() {
  // The editor refreshes the aggregate Capture state with the track list.
  triggerAsyncUpdate();
}

void PitchNetAudioProcessor::queueCaptureAnalysis() {
  const auto epoch = captureEpoch.load();
  NonAraCaptureController::FinalizeResult result;
  const bool finalized = captureController->finalizeCapture(hostSampleRate, result);
  if (!finalized && result.takeId == 0)
    return;
  if (finalized && result.replacementToken == 0)
    captureDeliveryPending.store(epoch);
  juce::MessageManager::callAsync(
      [delivery = captureDelivery, controller = captureController, result, epoch] {
        const std::lock_guard<std::mutex> lock(delivery->mutex);
        if (auto *owner = delivery->owner; owner && owner->captureEpoch.load() == epoch) {
          if (result.numSamples == 0) {
            controller->releaseDiscardedTake(result.takeId);
            if (result.replacementToken == 0)
              return;
          }
          auto captured = controller->takeCapturedAudio(result.takeId);
          if (captured.getNumSamples() == 0 && result.numSamples != 0)
            return; // The host-stop path already claimed this take.
          owner->requestCapturedAudioAnalysis(std::move(captured), result.sampleRate,
                                              static_cast<double>(result.startSample.value_or(0)) /
                                                  result.sampleRate,
                                              result.replacementToken);
        }
      });
}

void PitchNetAudioProcessor::finalizeCaptureForHostStop() {
  const auto epoch = captureEpoch.load();
  NonAraCaptureController::FinalizeResult result;
  captureController->finalizeCapture(hostSampleRate, result);
  if (!isReplacingCapture() && captureController->getState() ==
                                NonAraCaptureController::State::Complete)
    captureDeliveryPending.store(epoch);
  // Claim completed audio even when the transport-stop block posted a message
  // first. prepareToPlay() may reset the controller before that message runs.
  auto captured = captureController->takeCapturedAudio(std::nullopt, &result);
  if (captured.getNumSamples() == 0 && result.takeId != 0 && result.numSamples == 0)
    captureController->releaseDiscardedTake(result.takeId);
  if (captured.getNumSamples() == 0 &&
      (result.replacementToken == 0 || result.numSamples != 0))
    return;
  juce::MessageManager::callAsync(
      [delivery = captureDelivery, captured = std::move(captured), result, epoch]() mutable {
        const std::lock_guard<std::mutex> lock(delivery->mutex);
        if (auto *owner = delivery->owner; owner && owner->captureEpoch.load() == epoch)
          owner->requestCapturedAudioAnalysis(std::move(captured), result.sampleRate,
                                              static_cast<double>(result.startSample.value_or(0)) /
                                                  result.sampleRate,
                                              result.replacementToken);
      });
  disarmCaptureUi();
}

void PitchNetAudioProcessor::stopCaptureDelivery() {
  const std::lock_guard<std::mutex> lock(captureDelivery->mutex);
  captureDelivery->owner = nullptr;
}

void PitchNetAudioProcessor::updateLiveCapturePreview() {
  if (mainComponent == nullptr || isReplacingCapture() || !isCapturing())
    return;

  // The editor pulls at 30 Hz. The audio thread never posts a waveform UI
  // message or takes a pointer to the editor for recording feedback.
  const auto now = juce::Time::getMillisecondCounter();
  if (now - lastLiveCaptureUpdateMs < 33)
    return;
  lastLiveCaptureUpdateMs = now;

  const auto hold = captureController->getHoldReason();
  if (hold != liveCaptureHold) {
    liveCaptureHold = hold;
    if (hold != NonAraCaptureController::HoldReason::None)
      mainComponent->setStatusMessage(TR(
          hold == NonAraCaptureController::HoldReason::Capacity
              ? "progress.capture_limit" : "progress.capture_timeline_jump"));
  }

  const int available = captureController->getCapturedSampleCount() - liveCaptureSentSamples;
  if (available <= 0)
    return;
  constexpr int maxPreviewSamples = 16384;
  auto chunk = captureController->copyCapturedAudioRange(
      liveCaptureSentSamples, std::min(available, maxPreviewSamples));
  if (chunk.getNumSamples() == 0 || !isCapturing())
    return;
  if (liveCaptureSentSamples == 0) {
    mainComponent->beginLiveRecording(liveCaptureSampleRate.load(),
                                       liveCaptureTimelineOffsetSeconds.load());
    if (hold == NonAraCaptureController::HoldReason::None)
      mainComponent->setStatusMessage(TR("progress.recording"));
  }
  mainComponent->appendLiveRecordingAudio(chunk);
  liveCaptureSentSamples += chunk.getNumSamples();
}

void PitchNetAudioProcessor::requestCapturedAudioAnalysis(
    juce::AudioBuffer<float> capturedBuffer, double sampleRate,
    double requestedOffsetSeconds, std::uint64_t replacementToken) {
  if (replacementToken == 0)
    captureDeliveryPending.store(0);
  if (replacementToken != 0 && activeReplacement.load() != replacementToken)
    return;
  if (capturedBuffer.getNumSamples() <= 0 || sampleRate <= 0.0) {
    if (replacementToken != 0)
      finishCaptureReplacement(replacementToken, TR("capture.replace_failed"));
    return;
  }

  // Start the capture on an analysis frame (see TimelineFrameSnap); an
  // offset between frames made resynthesised audio play up to ~5.8 ms off.
  const auto snap =
      TimelineFrameSnap::snapToFrameGrid(requestedOffsetSeconds, sampleRate);
  const double timelineOffsetSeconds = snap.offsetSeconds;
  const int leadSamples = snap.leadSamples;
  juce::AudioBuffer<float> buffer;
  if (leadSamples > 0) {
    buffer.setSize(capturedBuffer.getNumChannels(),
                   capturedBuffer.getNumSamples() + leadSamples);
    buffer.clear(0, leadSamples);
    for (int ch = 0; ch < capturedBuffer.getNumChannels(); ++ch)
      buffer.copyFrom(ch, leadSamples, capturedBuffer, ch, 0,
                      capturedBuffer.getNumSamples());
  } else {
    buffer = std::move(capturedBuffer);
  }

  if (replacementToken != 0) {
    if (!araAnalysisController)
      araAnalysisController = makeRenderController();
    if (mainComponent)
      mainComponent->setStatusMessage(TR("progress.analyzing"));
    const double takeSeconds = buffer.getNumSamples() / sampleRate;
    araAnalysisController->setHostAudioAsync(
        std::move(buffer), sampleRate, {}, {},
        [this, replacementToken, timelineOffsetSeconds, takeSeconds](
            std::unique_ptr<Project> result) {
          afterPluginRender([this, replacementToken, timelineOffsetSeconds, takeSeconds,
                             held = std::make_shared<std::unique_ptr<Project>>(std::move(result))] {
          auto project = std::move(*held);
          if (activeReplacement.load() != replacementToken)
            return;
          if (!project || std::none_of(project->getNotes().begin(), project->getNotes().end(),
                                      [](const Note &note) { return !note.isRest(); })) {
            finishCaptureReplacement(replacementToken, TR("capture.replace_failed"));
            return;
          }

          if (const auto *previous = araAnalysisProjectSnapshot.get()) {
            project->uiWidth = previous->uiWidth;
            project->uiHeight = previous->uiHeight;
            project->thumbnailVisible = previous->thumbnailVisible;
          }
          attachMacroParameters(*project);
          project->setSingleCapture(true);
          project->setReplaceRanges(ReplaceRanges::add(
              {}, timelineOffsetSeconds, timelineOffsetSeconds + takeSeconds));
          ProjectTimelineOffset::apply(*project, timelineOffsetSeconds);
          undoManager->clear();
          commitCapturedProject(std::move(project));
          finishCaptureReplacement(replacementToken, TR("capture.replace_done"));
          });
        });
    return;
  }

  // Keep the current take available for playback and saving until analysis
  // succeeds. Capture cannot be rearmed while this candidate is in flight.
  if (!araAnalysisController)
    araAnalysisController = makeRenderController();
  araAnalysisSourceKey = 0;
  araAnalysisLoading = true;

  juce::Component::SafePointer<juce::Component> safeMain(
      mainComponent ? mainComponent->getComponent() : nullptr);
  if (mainComponent) {
    mainComponent->setStatusMessage(TR("progress.analyzing"));
    mainComponent->showAnalysisProgress(0.0);
  }

  const double takeSeconds = buffer.getNumSamples() / sampleRate;
  araAnalysisController->setHostAudioAsync(
      std::move(buffer), sampleRate,
      [safeMain](double progress, const juce::String &msg) {
        juce::MessageManager::callAsync([safeMain, progress, msg]() {
          if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent())) {
            view->setStatusMessage(msg);
            view->showAnalysisProgress(progress);
          }
        });
      }, {},
      [this, timelineOffsetSeconds, takeSeconds, epoch = captureEpoch.load()](
          std::unique_ptr<Project> result) {
        afterPluginRender([this, timelineOffsetSeconds, takeSeconds, epoch,
                           held = std::make_shared<std::unique_ptr<Project>>(std::move(result))] {
        auto analyzedProject = std::move(*held);
        if (captureEpoch.load() != epoch)
          return;
        if (!analyzedProject) {
          araAnalysisLoading = false;
          if (mainComponent) {
            mainComponent->hideAnalysisProgress();
            mainComponent->setStatusMessage(TR("capture.analysis_failed"));
          }
          return;
        }

        const auto previousCapturedProject = araAnalysisProjectSnapshot;
        if (analyzedProject->getAudioData().digitalSilence) {
          araAnalysisLoading = false;
          if (mainComponent) {
            mainComponent->hideAnalysisProgress();
            mainComponent->setStatusMessage(TR(previousCapturedProject
                                                   ? "capture.silent_take_kept_previous"
                                                   : "capture.silent_take_empty"));
          }
          return;
        }
        undoManager->clear();
        attachMacroParameters(*analyzedProject);

        std::unique_ptr<Project> completedProject;
        const bool hasPreviousCapture =
            previousCapturedProject &&
            previousCapturedProject->getAudioData().waveform.getNumSamples() >
                0;
        auto ranges = hasPreviousCapture
            ? previousCapturedProject->getReplaceRanges()
            : std::vector<std::pair<double, double>>{};
        bool coversPreviousTake = false;
        if (hasPreviousCapture) {
          const auto &previous = previousCapturedProject->getAudioData();
          coversPreviousTake = previous.sampleRate > 0 &&
              timelineOffsetSeconds <= previous.timelineOffsetSeconds &&
              timelineOffsetSeconds + takeSeconds >=
                  previous.waveform.getNumSamples() / static_cast<double>(previous.sampleRate);
        }
        if (hasPreviousCapture && ranges.empty()) {
          const auto &prev = previousCapturedProject->getAudioData();
          if (prev.sampleRate > 0)
            ranges.emplace_back(std::max(0.0, prev.timelineOffsetSeconds),
                                prev.waveform.getNumSamples() /
                                    static_cast<double>(prev.sampleRate));
        }

        if (hasPreviousCapture) {
          completedProject =
              std::make_unique<Project>(*previousCapturedProject);
          auto &dst = completedProject->getAudioData();
          // A take loaded with its window closed has no spectrum yet, and the
          // merge below would leave zeros in its place.
          if (dst.deferredMel)
            ProjectSerializer::restoreMel(dst);
          auto &src = analyzedProject->getAudioData();
          const int dstRate = std::max(1, dst.sampleRate);
          const int sampleOffset = std::max(
              0, static_cast<int>(std::llround(timelineOffsetSeconds *
                                               dstRate)));
          const int frameOffset = std::max(
              0, static_cast<int>(std::llround(
                     timelineOffsetSeconds * dstRate /
                     static_cast<double>(HOP_SIZE))));
          const int captureFrames = std::max(
              1, static_cast<int>(std::ceil(
                     src.waveform.getNumSamples() /
                     static_cast<double>(HOP_SIZE))));
          const int captureEndFrame = frameOffset + captureFrames;

          auto mergeBuffer = [sampleOffset](juce::AudioBuffer<float> &to,
                                             const juce::AudioBuffer<float> &from) {
            const int channels =
                std::max(to.getNumChannels(), from.getNumChannels());
            const int required = sampleOffset + from.getNumSamples();
            const int oldChannels = to.getNumChannels();
            const int oldSamples = to.getNumSamples();
            const int newSamples = std::max(oldSamples, required);
            if (oldChannels < channels || oldSamples < newSamples) {
              to.setSize(channels, newSamples, true, false);
              for (int ch = 0; ch < channels; ++ch) {
                const int initialized = ch < oldChannels ? oldSamples : 0;
                if (ch < from.getNumChannels()) {
                  if (initialized < sampleOffset)
                    to.clear(ch, initialized, sampleOffset - initialized);
                  const int written = std::max(initialized, required);
                  if (written < newSamples)
                    to.clear(ch, written, newSamples - written);
                } else {
                  to.clear(ch, initialized, newSamples - initialized);
                }
              }
            }
            for (int ch = 0; ch < from.getNumChannels(); ++ch)
              to.copyFrom(ch, sampleOffset, from, ch, 0,
                          from.getNumSamples());
          };
          mergeBuffer(dst.waveform, src.waveform);
          mergeBuffer(dst.originalWaveform, src.originalWaveform);

          auto mergeFloats = [frameOffset](std::vector<float> &to,
                                            const std::vector<float> &from) {
            to.resize(std::max(to.size(), static_cast<size_t>(frameOffset) +
                                             from.size()),
                      0.0f);
            std::copy(from.begin(), from.end(), to.begin() + frameOffset);
          };
          auto mergeBools = [frameOffset](std::vector<bool> &to,
                                           const std::vector<bool> &from) {
            to.resize(std::max(to.size(), static_cast<size_t>(frameOffset) +
                                             from.size()),
                      false);
            for (size_t i = 0; i < from.size(); ++i)
              to[static_cast<size_t>(frameOffset) + i] = from[i];
          };
          mergeFloats(dst.rawF0, src.rawF0);
          mergeFloats(dst.cleanedF0, src.cleanedF0);
          mergeFloats(dst.denseF0, src.denseF0);
          mergeFloats(dst.f0, src.f0);
          mergeFloats(dst.baseF0, src.baseF0);
          mergeFloats(dst.basePitch, src.basePitch);
          mergeFloats(dst.deltaPitch, src.deltaPitch);
          mergeBools(dst.voicedMask, src.voicedMask);
          mergeBools(dst.vadMask, src.vadMask);
          dst.melSpectrogram.resize(
              std::max(dst.melSpectrogram.size(),
                       static_cast<size_t>(frameOffset) +
                           src.melSpectrogram.size()));
          std::move(src.melSpectrogram.begin(), src.melSpectrogram.end(),
                    dst.melSpectrogram.begin() + frameOffset);
          dst.alignFeatures.clear();

          removeCapturedFramesFromNotes(completedProject->getNotes(),
                                        {frameOffset, captureEndFrame});
          for (auto note : analyzedProject->getNotes()) {
            note.setStartFrame(note.getStartFrame() + frameOffset);
            note.setEndFrame(note.getEndFrame() + frameOffset);
            note.setSrcStartFrame(note.getSrcStartFrame() + frameOffset);
            note.setSrcEndFrame(note.getSrcEndFrame() + frameOffset);
            note.setRenderedFrames(note.getRenderedStartFrame() + frameOffset,
                                   note.getRenderedEndFrame() + frameOffset);
            completedProject->addNote(std::move(note));
          }

          dst.segmentChunkRanges.erase(
              std::remove_if(dst.segmentChunkRanges.begin(),
                             dst.segmentChunkRanges.end(),
                             [frameOffset, captureEndFrame](const auto &range) {
                               return range.first < captureEndFrame &&
                                      range.second > frameOffset;
                             }),
              dst.segmentChunkRanges.end());
          for (auto range : src.segmentChunkRanges)
            dst.segmentChunkRanges.emplace_back(range.first + frameOffset,
                                                range.second + frameOffset);

          dst.segmentDebugChunks.erase(
              std::remove_if(dst.segmentDebugChunks.begin(),
                             dst.segmentDebugChunks.end(),
                             [frameOffset, captureEndFrame](const auto &chunk) {
                               return chunk.startFrame < captureEndFrame &&
                                      chunk.endFrame > frameOffset;
                             }),
              dst.segmentDebugChunks.end());
          for (auto &chunk : src.segmentDebugChunks) {
            chunk.startFrame += frameOffset;
            chunk.endFrame += frameOffset;
            for (auto &event : chunk.events) {
              event.startFrame += frameOffset;
              event.endFrame += frameOffset;
              event.attachedStartFrame += frameOffset;
            }
            dst.segmentDebugChunks.push_back(std::move(chunk));
          }

          dst.timelineOffsetSeconds =
              std::min(std::max(0.0, dst.timelineOffsetSeconds),
                       std::max(0.0, timelineOffsetSeconds));
        } else {
          completedProject = std::move(analyzedProject);
        }

        completedProject->setSingleCapture(!hasPreviousCapture || coversPreviousTake);
        completedProject->setReplaceRanges(ReplaceRanges::add(
            ranges, timelineOffsetSeconds, timelineOffsetSeconds + takeSeconds));

        if (!hasPreviousCapture)
          ProjectTimelineOffset::apply(*completedProject, timelineOffsetSeconds);

        commitCapturedProject(std::move(completedProject));
        });
      });
}

void PitchNetAudioProcessor::afterPluginRender(std::function<void()> next) {
  if (!isPluginRenderBusy()) {
    next();
    return;
  }
  juce::Timer::callAfterDelay(30, [delivery = captureDelivery, next = std::move(next)]() mutable {
    const std::lock_guard<std::mutex> lock(delivery->mutex);
    if (delivery->owner != nullptr)
      delivery->owner->afterPluginRender(std::move(next));
  });
}

void PitchNetAudioProcessor::commitCapturedProject(std::unique_ptr<Project> project) {
  if (mainComponent)
    mainComponent->endTransientEdits();
  pluginRender.clear();
  pitchHistory = {};
  if (araAnalysisProjectSnapshot)
    realtimeProcessor.detachProject(araAnalysisProjectSnapshot.get());
  araAnalysisProjectSnapshot = std::move(project);
  headlessBackendCurrent = false;
  invalidateAraAnalysisProjectJson();
  araAnalysisLoading = false;
  araAnalysisReady = araAnalysisProjectSnapshot != nullptr;

  if (mainComponent && araAnalysisReady) {
    // restoreProjectSnapshot fills the editor's existing project in place.
    if (!mainComponent->getProject())
      araAnalysisController->setProject(std::make_unique<Project>());
    const auto captured = araAnalysisProjectSnapshot;
    mainComponent->restoreProjectSnapshot(*captured);
    // An attached editor normally publishes and binds its positioned snapshot
    // during the restore notification. Avoid copying and publishing it twice.
    if (araAnalysisProjectSnapshot == captured) {
      if (auto *positionedProject = mainComponent->getProject()) {
        araAnalysisProjectSnapshot = std::make_unique<Project>(*positionedProject);
        invalidateAraAnalysisProjectJson();
      }
      publishPersistentProjectSnapshot(*araAnalysisProjectSnapshot);
      if (!bindPublishedRealtimeProject())
        mainComponent->bindRealtimeProcessor(realtimeProcessor);
    }
    mainComponent->hideAnalysisProgress();
  } else if (mainComponent) {
    mainComponent->hideAnalysisProgress();
  } else if (araAnalysisProjectSnapshot) {
    // A take can be captured from another instance or outlive its editor.
    publishPersistentProjectSnapshot(*araAnalysisProjectSnapshot);
    bindRealtimeProcessorHeadless();
  }
}

PitchUndoManager* PitchNetAudioProcessor::getTrackUndoManager(const juce::String& key)
{
  activeUndoTrackKey = key;
  auto& manager = trackUndoManagers[key];
  if (!manager) manager = std::make_unique<PitchUndoManager>(100);
  return manager.get();
}

void PitchNetAudioProcessor::releaseTrackHistoryView()
{
  for (auto& entry : trackUndoManagers) entry.second->releaseView();
}

void PitchNetAudioProcessor::bindAraUndoManager(PitchUndoManager* fallback)
{
  if (!mainComponent) return;
  auto* manager = onAraUndoManagerRequested ? onAraUndoManagerRequested(activeRegionKey) : nullptr;
  mainComponent->bindUndoManager(manager ? manager : fallback);
}

void PitchNetAudioProcessor::requestPluginProjectRender(
    const Project &projectToRender, PitchNetAudioModification* target) {
  requestPluginProjectRenderImpl(projectToRender, target, {});
}

bool PitchNetAudioProcessor::isPluginRenderBusy() const {
  return (preparingHeadlessBackend.load() && !mainComponent && needsHeadlessBackend()) ||
         (araAnalysisController &&
          araAnalysisController->getIncrementalSynth()->isSynthesizing());
}

void PitchNetAudioProcessor::flushDeferredPluginRender() {
  const auto staged = pluginRender.current();
  if (staged && staged->deferred && araAnalysisController &&
      araAnalysisController->getProject() == staged->project)
    requestPluginProjectRenderImpl(*staged->project, nullptr, staged);
}

void PitchNetAudioProcessor::requestPluginProjectRenderImpl(
    const Project &projectToRender, PitchNetAudioModification *target,
    PluginRenderState::Ticket staged) {
  bool renderActiveAraRegion = false;
#if JucePlugin_Enable_ARA
  renderActiveAraRegion =
      target != nullptr || (canvasShowsActiveAraRegion && activeRegionKey.isNotEmpty());
#endif

  if (renderActiveAraRegion) {
    if (!regionCanvasController)
      regionCanvasController = makeRenderController();
  } else if (!araAnalysisController) {
    araAnalysisController = makeRenderController();
  }

  auto *controller = renderActiveAraRegion ? regionCanvasController.get()
                                           : araAnalysisController.get();
  juce::String targetKey;
#if JucePlugin_Enable_ARA
  if (target != nullptr) {
    targetKey = pitchnetModificationKey(*target);
    auto& state = modificationRenders[targetKey];
    if (!state.controller) state.controller = makeRenderController();
    controller = state.controller.get();
  }
#endif
  if (controller == nullptr)
    return;

  // Other tracks (doubles in unison) can follow these notes now, while
  // this one renders, instead of after.
  bool sharesThroughRegistry = target == nullptr && !renderActiveAraRegion;
#if JucePlugin_Enable_ARA
  sharesThroughRegistry = sharesThroughRegistry && araDocumentController == nullptr;
#endif
  std::uint64_t stagedRevision = 0;
  if (sharesThroughRegistry)
    stagedRevision = staged ? staged->notesRevision
                            : InstanceRegistry::get().publishNotes(instanceRegistryId, projectToRender);
  auto *backendProject = controller->getProject();
  {
    PerfTrace::Scope copyScope("render copy #" + juce::String((juce::int64) instanceRegistryId));
    if (!backendProject)
    {
      controller->setProject(std::make_unique<Project>(projectToRender));
      backendProject = controller->getProject();
    }
    else if (backendProject != &projectToRender)
    {
      controller->getIncrementalSynth()->waitForProjectRelease();
      *backendProject = projectToRender;
    }
    if (backendProject->getAudioData().deferredMel)
      ProjectSerializer::restoreMel(backendProject->getAudioData());
  }

  auto &spliceCache = target ? modificationRenders[targetKey].splices
                             : renderActiveAraRegion ? regionCanvasSplices : pluginSplices;
  auto preview = staged ? staged->preview : spliceCache.forRender(projectToRender, *backendProject);
  const auto engine = controller->getSynthesisEngineType();
  PluginRenderState::Ticket request;
  if (sharesThroughRegistry) {
    const bool defer = !staged && UnisonCoordinator::deferRenderForDouble(instanceRegistryId);
    request = pluginRender.begin(*backendProject, stagedRevision, preview, defer,
                                 araAnalysisProjectSnapshot, staged);
    if (defer) {
      // The editor may be editing the render backend itself. Cancel the old
      // job before it can clear the new dirty range while the group catches up.
      controller->deferIncrementalRender(araRenderPendingRerun);
      if (mainComponent == nullptr)
        headlessBackendCurrent = true;
      return;
    }
  }

  const double perfRenderStart = PerfTrace::now();
  PerfTrace::mark("render request #" + juce::String((juce::int64) instanceRegistryId) +
                  " engine " + juce::String(static_cast<int>(controller->getSynthesisEngineType())));

  juce::Component::SafePointer<juce::Component> safeMain(
      mainComponent ? mainComponent->getComponent() : nullptr);

  const auto renderRegionKey = target != nullptr ? targetKey : activeRegionKey;
  const auto renderRegionRevision =
      renderActiveAraRegion ? araRegions[renderRegionKey].revision : 0;
  auto *renderModification = target != nullptr ? target : activeModification;
  const auto renderStartSampleInModification = target != nullptr ? 0 : activeStartSampleInModification;
  const double renderRegionStartSeconds = target != nullptr ? 0.0 : activeRegionStartSeconds;
  const double renderRegionEndSeconds = target != nullptr
      ? projectToRender.getAudioData().waveform.getNumSamples() /
          double(std::max(1, projectToRender.getAudioData().sampleRate))
      : activeRegionEndSeconds;
  std::vector<juce::Range<int>> renderChangedSampleRanges;
#if JucePlugin_Enable_ARA
  if (renderActiveAraRegion) {
    const auto &audioData = projectToRender.getAudioData();
    const double renderRate =
        audioData.sampleRate > 0 ? static_cast<double>(audioData.sampleRate)
                                 : hostSampleRate;
    renderChangedSampleRanges =
        collectDirtyModificationSampleRanges(projectToRender, renderRate);
  }
#endif
  auto &pendingRerun =
      target != nullptr ? modificationRenders[targetKey].pending
      : renderActiveAraRegion ? regionCanvasRenderPendingRerun : araRenderPendingRerun;
  const auto stateRevision = stateLoadRevision.load();

  auto finishRender =
      [this, controller, renderActiveAraRegion, renderRegionKey, renderRegionRevision,
       stateRevision,
       renderModification, renderStartSampleInModification,
       renderRegionStartSeconds, renderRegionEndSeconds,
       renderChangedSampleRanges, target, perfRenderStart, stagedRevision, request](bool success) {
        if (stateLoadRevision.load() != stateRevision || (request && pluginRender.current() != request))
          return;
        PerfTrace::mark("render done #" + juce::String((juce::int64) instanceRegistryId) +
                        " after " + juce::String(PerfTrace::now() - perfRenderStart, 1) + " ms");
        PerfTrace::Scope doneScope("render finish #" + juce::String((juce::int64) instanceRegistryId));
        if (renderActiveAraRegion) {
          const auto current = araRegions.find(renderRegionKey);
          if (current == araRegions.end() ||
              current->second.revision != renderRegionRevision) {
            if (target != nullptr) modificationRenders[renderRegionKey].pending.store(false);
            else regionCanvasRenderPendingRerun.store(false);
            return; // The host split/replaced this project's note and audio data.
          }
        }
        auto *renderedProject = controller != nullptr ? controller->getProject()
                                                     : nullptr;

        if (success && renderedProject) {
#if JucePlugin_Enable_ARA
          if (renderActiveAraRegion && renderRegionKey.isNotEmpty()) {
            auto *renderSource = renderModification != nullptr
                                     ? renderModification->getAudioSource()
                                     : nullptr;
            stampSpanInModificationTime(
                *renderedProject, renderStartSampleInModification,
                std::max(0.0,
                         renderRegionEndSeconds - renderRegionStartSeconds),
                renderSource != nullptr ? renderSource->getSampleRate() : 0.0);
            auto &audioData = renderedProject->getAudioData();

            Project *persistentProject = nullptr;
            if (renderRegionKey == activeRegionKey &&
                canvasShowsActiveAraRegion && mainComponent != nullptr)
              persistentProject = mainComponent->getProject();
            if (persistentProject == nullptr)
              persistentProject = araRegions[renderRegionKey].project.get();

            if (persistentProject != nullptr)
              mergeRenderedState(*persistentProject, *renderedProject);
            else
              araRegions[renderRegionKey].project =
                  std::make_unique<Project>(*renderedProject);
            if (renderRegionKey == activeRegionKey)
              publishPersistentProjectSnapshot(*renderedProject);

            if (renderModification != nullptr) {
              persistAraRegionProject(*renderModification);
            }

            if (renderModification != nullptr &&
                projectHasRegionEdits(*renderedProject) &&
                audioData.waveform.getNumSamples() > 0) {
              const double processedRate =
                  audioData.sampleRate > 0
                      ? static_cast<double>(audioData.sampleRate)
                      : hostSampleRate;
              // The project is stored in modification time and spans the
              // whole modification, so publish it whole. Each region maps its
              // own span out of it via getStartInAudioModificationSamples().
              juce::AudioBuffer<float> processedSlice;
              processedSlice.makeCopyOf(audioData.waveform);
              if (!renderChangedSampleRanges.empty()) {
                juce::AudioBuffer<float> previousProcessed;
                double previousRate = 0.0;
                juce::int64 previousStart = 0;
                const bool hasPrevious =
                    renderModification->copyProcessedAudio(
                        previousProcessed, previousRate, previousStart);
                if (hasPrevious)
                  preserveProcessedAudioOutsideRanges(
                      processedSlice, processedRate,
                      /*startSampleInModification*/ 0, previousProcessed,
                      previousRate, previousStart, renderChangedSampleRanges);
              }
              ARA_DIAG("publish[render] mod=" + ARA_DIAG_PTR(renderModification) +
                       " key=" + renderRegionKey + " samples=" +
                       juce::String(processedSlice.getNumSamples()) +
                       " rate=" + juce::String(processedRate, 1) + " offset=0" +
                       " fp=" + juce::String(araDiagFingerprint(processedSlice), 6) +
                       " changedRanges=" +
                       juce::String(static_cast<int>(renderChangedSampleRanges.size())));
              renderModification->setProcessedAudio(
                  processedSlice, processedRate,
                  /*startSampleInModification*/ 0);
              renderModification->notifyContentChanged(
                  juce::ARAContentUpdateScopes::samplesAreAffected(), true);
              for (auto *region : renderModification->getPlaybackRegions())
                if (region != nullptr)
                  region->notifyContentChanged(
                      juce::ARAContentUpdateScopes::samplesAreAffected(), true);
            } else if (ARA_DIAG("clear[render] mod=" +
                                ARA_DIAG_PTR(renderModification) + " key=" +
                                renderRegionKey),
                       clearProcessedRegionAudio(renderModification)) {
              renderModification->notifyContentChanged(
                  juce::ARAContentUpdateScopes::samplesAreAffected(), true);
              for (auto *region : renderModification->getPlaybackRegions())
                if (region != nullptr)
                  region->notifyContentChanged(
                      juce::ARAContentUpdateScopes::samplesAreAffected(), true);
            }
          } else
#endif
          {
            // Non-ARA captures are already positioned, including any leading
            // silence. Keep the offset of this render's own buffers.
            {
              PerfTrace::Scope copyScope("playback snapshot #" + juce::String((juce::int64) instanceRegistryId));
              araAnalysisProjectSnapshot = std::make_shared<Project>(*renderedProject);
            }
            // The snapshot is now a copy of the backend that rendered it.
            headlessBackendCurrent =
                araAnalysisController != nullptr &&
                renderedProject == araAnalysisController->getProject();
            invalidateAraAnalysisProjectJson();
            araAnalysisReady = true;
            publishPersistentProjectSnapshot(*renderedProject, stagedRevision);
          }
        }

        // A host save racing publication sees either the pending edit plus
        // its previous buffers or the complete new archive, never a gap.
        if (request && (success || !request->edit))
          pluginRender.finish(request);

        if (target != nullptr) {
          if (auto it = araRegions.find(renderRegionKey); it != araRegions.end())
            ++it->second.revision;
          return;
        }
        juce::Component::SafePointer<juce::Component> renderSafeMain(
            mainComponent ? mainComponent->getComponent() : nullptr);
        juce::MessageManager::callAsync(
             [delivery = captureDelivery, renderSafeMain, success, renderActiveAraRegion,
              stateRevision]() {
              const std::lock_guard<std::mutex> lock(delivery->mutex);
              auto *owner = delivery->owner;
               if (owner == nullptr || owner->stateLoadRevision.load() != stateRevision)
                return;
              PerfTrace::Scope perfScope("after render #" +
                  juce::String((juce::int64) owner->instanceRegistryId));
              if (auto *view = dynamic_cast<IMainView *>(renderSafeMain.getComponent());
                  view != nullptr && view == owner->mainComponent) {
                if (success) {
                  // A render can finish after the editor has switched tracks.
                  // Never repad the visible project's waveform and notes here.
                  // ARA modification time is stamped above during the merge.
                  if (!owner->bindPublishedRealtimeProject())
                    view->bindRealtimeProcessor(owner->realtimeProcessor);
                }
                view->finishBackendRender(success);
                view->setStatusMessage({});
              } else if (success && !renderActiveAraRegion &&
                         owner->araAnalysisProjectSnapshot) {
                // The render finished after its editor closed. Refresh once on
                // the message thread; bindRealtimeProcessorHeadless() will
                // no-op if a replacement editor has since attached.
                owner->bindRealtimeProcessorHeadless();
              }
            });
      };

  // Non-ARA lead and linked tracks share this path, even with closed editors.
  // Keep publication, registry updates and editor notifications identical.
  const auto restoreBeforeRender = [this, sharesThroughRegistry, backendProject, engine, stateRevision] {
    if (!sharesThroughRegistry || stateLoadRevision.load() != stateRevision)
      return false;
    // Resolve Undo before admitting the outgoing render. A long take may
    // leave room for just one snapshot, and admission can evict that very take.
    const bool restored = pitchHistory.restore(*backendProject, engine);
    pitchHistory.rememberBeforeEdit(araAnalysisProjectSnapshot, engine, *backendProject);
    if (restored)
      PerfTrace::mark("pitch history restored #" + juce::String((juce::int64) instanceRegistryId));
    return restored;
  };
  controller->resynthesizeIncrementalAsync(
      *backendProject,
      [safeMain](const juce::String &message) {
        juce::MessageManager::callAsync([safeMain, message]() {
          if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
            view->setStatusMessage(message);
        });
      },
      std::move(finishRender), pendingRerun, true, restoreBeforeRender, std::move(preview));
}

bool PitchNetAudioProcessor::updateProjectStateFromEditor(
    const Project &project) {
  if (restoringPublishedSnapshot || pluginRender.covers(project) ||
      (araAnalysisController && araAnalysisController->getProject() == &project &&
       isPluginRenderBusy()) ||
      (regionCanvasController && regionCanvasController->getProject() == &project &&
       regionCanvasController->getIncrementalSynth()->isSynthesizing()))
    return false; // The completion callback publishes the coherent render result.

  PerfTrace::Scope perfScope("state from editor #" + juce::String((juce::int64) instanceRegistryId));
  ++araCanvasEditSerial;
  std::unique_ptr<Project> araRegionScopedProject;
#if JucePlugin_Enable_ARA
  if (canvasShowsActiveAraRegion && activeRegionKey.isNotEmpty()) {
    araRegionScopedProject = std::make_unique<Project>(project);
    stampActiveRegionSpan(*araRegionScopedProject);

    if (mainComponent != nullptr) {
      if (auto *uiProject = mainComponent->getProject()) {
        stampActiveRegionSpan(*uiProject);
        if (auto *component = mainComponent->getComponent())
          component->repaint();
      }
    }
  }
#endif

  const Project &stateProject =
      araRegionScopedProject != nullptr ? *araRegionScopedProject : project;

  araAnalysisProjectSnapshot = std::make_unique<Project>(stateProject);
  headlessBackendCurrent = false;
  invalidateAraAnalysisProjectJson();
  araAnalysisReady =
      stateProject.getAudioData().waveform.getNumSamples() > 0 &&
      !stateProject.getAudioData().f0.empty();
  cachedPitchOffset = stateProject.getGlobalPitchOffset();
  cachedFormantShift = stateProject.getFormantShift();
  publishPersistentProjectSnapshot(stateProject);

#if JucePlugin_Enable_ARA
  // Publish per-region state only when the canvas actually holds the ACTIVE
  // REGION's own project. This callback also fires when the composite/document
  // analysis lands in the canvas; caching or publishing that project under the
  // region's key stored the whole-timeline waveform as the region's processed
  // audio, so the renderer played the composite's leading silence at the
  // region position (the old realtime-processor safety net masked this).
  if (canvasShowsActiveAraRegion && activeRegionKey.isNotEmpty()) {
    if (activeModification != nullptr) {
      persistAraRegionProject(*activeModification);
    }

    // Resynth-on-edit: republish the active region's freshly synthesised
    // waveform onto its modification so per-region data (headless playback,
    // persistence, timeline clips) reflects the edit instead of the
    // analysis-time audio. Only for regions that were actually CHANGED —
    // an unedited region stores nothing and keeps playing its original source.
    if (activeModification != nullptr && projectHasRegionEdits(stateProject)) {
      const auto &processed = stateProject.getAudioData().waveform;
      const double processedRate =
          stateProject.getAudioData().sampleRate > 0
              ? static_cast<double>(stateProject.getAudioData().sampleRate)
              : hostSampleRate;
      if (processed.getNumSamples() > 0) {
        // Modification-scoped project: publish it whole at offset zero.
        ARA_DIAG("publish[edit] mod=" + ARA_DIAG_PTR(activeModification) +
                 " key=" + activeRegionKey + " samples=" +
                 juce::String(processed.getNumSamples()) + " rate=" +
                 juce::String(processedRate, 1) + " offset=0" +
                 " fp=" + juce::String(araDiagFingerprint(processed), 6));
        activeModification->setProcessedAudio(processed, processedRate,
                                              /*startSampleInModification*/ 0);

        // Tell the host the rendered samples changed (ARAPluginDemo pattern).
        // ARA hosts prefetch/pre-render playback-renderer output ahead of the
        // playhead; without this notification they keep playing the stale
        // pre-edit render, so edits seemed to "not take effect" until the
        // host happened to re-render on its own.
        activeModification->notifyContentChanged(
            juce::ARAContentUpdateScopes::samplesAreAffected(), true);
        for (auto *region : activeModification->getPlaybackRegions())
          if (region != nullptr)
            region->notifyContentChanged(
                juce::ARAContentUpdateScopes::samplesAreAffected(), true);
      }
    } else if (activeModification != nullptr) {
      ARA_DIAG("clear[edit] mod=" + ARA_DIAG_PTR(activeModification) +
               " key=" + activeRegionKey + " reason=noRegionEdits");
      if (clearProcessedRegionAudio(activeModification)) {
        activeModification->notifyContentChanged(
            juce::ARAContentUpdateScopes::samplesAreAffected(), true);
        for (auto *region : activeModification->getPlaybackRegions())
          if (region != nullptr)
            region->notifyContentChanged(
                juce::ARAContentUpdateScopes::samplesAreAffected(), true);
      }
    }
  }
#endif
  return true;
}

#if JucePlugin_Enable_ARA
bool PitchNetAudioProcessor::projectHasRegionEdits(const Project &project) {
  if (project.getGlobalPitchOffset() != 0.0f ||
      project.getFormantShift() != 0.0f)
    return true;

  // Compare each note against the original rather than trusting
  // hasRenderedEdit(). That flag is historical: it records that a note once
  // contributed to the persisted composite, and it is only refreshed for
  // commit anchors, so resetting one note cleared its own flag while every
  // other previously-edited note kept the whole region on the resynthesis
  // path. A fully reset region therefore never fell back to the untouched ARA
  // source, and stayed on a re-synthesised blob whose splice boundaries are
  // audible as a click on every syllable.
  //
  // isNeutralForOriginalWaveform() checks timing, pitch, baked delta, offset,
  // formant, volume, tilt, vibrato, drift, smoothing and delta scale, so a
  // note it calls neutral is one the original audio already represents
  // exactly.
  for (const auto &note : project.getNotes())
    if (!note.isRest() && !note.isNeutralForOriginalWaveform())
      return true;

  return false;
}
#endif
void PitchNetAudioProcessor::publishArchiveSnapshot(std::shared_ptr<const Project> project) {
  auto archive = std::make_shared<const ArchiveSnapshot>(
      std::move(project), archiveRevision.fetch_add(1) + 1, pluginRender.current());
  std::atomic_store(&archiveSnapshot, std::move(archive));
}

void PitchNetAudioProcessor::refreshPersistentMacroMetadata() {
  if (const auto current = std::atomic_load(&archiveSnapshot))
    publishArchiveSnapshot(current->project);
}

bool PitchNetAudioProcessor::serializePersistentProjectState(
    juce::MemoryBlock &destData, bool hostBackedARA) const {
  destData.setSize(0);
  juce::MemoryOutputStream out(destData, false);
  return serializePersistentProjectState(out, hostBackedARA);
}

bool PitchNetAudioProcessor::serializePersistentProjectState(
    juce::OutputStream &out, bool hostBackedARA) const {
  const auto archive = std::atomic_load(&archiveSnapshot);
  if (!archive)
    return false;
  const auto mode = stateArchiveMode(hostBackedARA);
  return ProjectSerializer::toBinaryArchive(*archive->project, out, mode, archive->metadata.json());
}

const juce::String &PitchNetAudioProcessor::getAraAnalysisProjectJson() const {
  if (!araAnalysisProjectJsonValid) {
    araAnalysisProjectJson =
        araAnalysisProjectSnapshot
            ? juce::JSON::toString(ProjectSerializer::toJson(*araAnalysisProjectSnapshot), false)
            : juce::String();
    araAnalysisProjectJsonValid = true;
  }
  return araAnalysisProjectJson;
}

void PitchNetAudioProcessor::invalidateAraAnalysisProjectJson() {
  araAnalysisProjectJson.clear();
  araAnalysisProjectJsonValid = false;
}

void PitchNetAudioProcessor::setAraAnalysisProjectJson(juce::String json) {
  araAnalysisProjectJson = std::move(json);
  araAnalysisProjectJsonValid = true;
}

bool PitchNetAudioProcessor::installRestoredProject(std::unique_ptr<Project> restoredProject) {
  if (mainComponent)
    mainComponent->endTransientEdits();
  adoptMacroParameters(*restoredProject);
  invalidateAraAnalysisProjectJson();
  araAnalysisProjectSnapshot = std::move(restoredProject);
  const auto restored = araAnalysisProjectSnapshot;
  headlessBackendCurrent = false;
  araAnalysisLoading = false;
  araAnalysisReady =
      restored->getAudioData().waveform.getNumSamples() > 0 &&
      !restored->getAudioData().f0.empty();
  cachedPitchOffset = restored->getGlobalPitchOffset();
  cachedFormantShift = restored->getFormantShift();

  // Closed mixer inserts play the shared snapshot. Materialise a writable
  // backend only when an editor opens or a linked edit actually needs it.
  if (mainComponent
#if JucePlugin_Enable_ARA
      || isPlaybackRenderer()
#endif
  ) {
    if (!araAnalysisController)
      araAnalysisController = makeRenderController();
    // The open non-ARA editor fills this very backend below. Copying the
    // recording here as well would duplicate the entire take on the UI.
    if (mainComponent && !isARAModeActive())
      araAnalysisController->setProject(std::make_unique<Project>());
    else
      araAnalysisController->setProject(std::make_unique<Project>(*restored));
  } else if (araAnalysisController) {
    araAnalysisController->setProject(nullptr);
  }
  publishPersistentProjectSnapshot(*restored);

  if (mainComponent) {
    const bool reusePlayback = !isARAModeActive();
    const juce::ScopedValueSetter<bool> restoring(restoringPublishedSnapshot, reusePlayback);
    const bool loaded = mainComponent->restoreProjectSnapshot(*restored);
    headlessBackendCurrent = loaded && reusePlayback;
    if (!loaded || !bindPublishedRealtimeProject())
      mainComponent->bindRealtimeProcessor(realtimeProcessor);
  } else {
    // Loaded with the UI closed: bind the realtime processor to the restored
    // snapshot so ARA playback works without ever opening the editor. The
    // document-controller pointer is established in didBindToARA().
    bindRealtimeProcessorHeadless();
  }
#if JucePlugin_Enable_ARA
  if (!isPlaybackRenderer())
#endif
    realtimeProcessor.waitForPendingUpdate();
  return true;
}

bool PitchNetAudioProcessor::restorePersistentProjectState(
    const void *data, size_t sizeInBytes) {
  if (!data || sizeInBytes == 0)
    return false;

  auto restoredProject = std::make_unique<Project>();
  if (!ProjectSerializer::fromBinaryArchive(*restoredProject, data, sizeInBytes) &&
      !ProjectSerializer::fromLegacyJson(*restoredProject, data, sizeInBytes))
    return false;
  return installRestoredProject(std::move(restoredProject));
}

// ============================================================================
// Editor Connection
// ============================================================================

void PitchNetAudioProcessor::setMainComponent(IMainView *mc) {
  reportPlayback();
#if JucePlugin_Enable_ARA
  if (mainComponent != mc) {
    cancelAraTrackAnalysisQueue();
    trackAnalysisCancelled = false;
    trackAnalysisAttempted.clear();
  }
#endif
  if (mainComponent != nullptr && mainComponent != mc) {
    // First, so a preview is never what gets stored.
    mainComponent->endTransientEdits();
    if (auto *project = mainComponent->getProject())
      updateProjectStateFromEditor(*project);
    viewportState = mainComponent->getViewportState();
#if JucePlugin_Enable_ARA
    if (canvasShowsActiveAraRegion && activeRegionKey.isNotEmpty())
      araRegions[activeRegionKey].project =
          mainComponent->exchangeProject(nullptr);
#endif
    mainComponent->bindUndoManager(nullptr);
    mainComponent->bindBackendController(nullptr);
  }

  // A new (or no) canvas starts without the active region's project loaded.
  if (mainComponent != mc) {
    canvasShowsActiveAraRegion = false;
    liveCaptureSentSamples = 0;
    liveCaptureHold = NonAraCaptureController::HoldReason::None;
  }

  mainComponent = mc;
  if (mc) {
    if (!araAnalysisController)
      araAnalysisController = makeRenderController();
    mc->bindBackendController(araAnalysisController.get());
    mc->bindUndoManager(undoManager.get());
    // A fresh backend is empty until the saved take is restored below. Binding
    // it here would discard the playback cache simply by opening the editor.
    // Editor callbacks are not connected yet, so restoration cannot rebind it.
    bool restorePlayback = araAnalysisProjectSnapshot != nullptr;
#if JucePlugin_Enable_ARA
    restorePlayback = restorePlayback && !isPlaybackRenderer();
#endif
    if (!restorePlayback)
      mc->bindRealtimeProcessor(realtimeProcessor);

    bool restoredPersistentProject = false;
    bool reusedPlayback = false;
#if JucePlugin_Enable_ARA
    if (regionCanvasAnalysisPending.load()) {
      // An ARA host may replace the editor while region analysis is running.
      // Recreate the same empty/modal state in the replacement editor and let
      // subsequent progress callbacks target this current binding.
      auto displaced = mc->exchangeProject(nullptr);
      juce::ignoreUnused(displaced);
      mc->setStatusMessage(TR("progress.analyzing"));
      mc->showAnalysisProgress(0.0);
      restoredPersistentProject = true;
    } else if (activeRegionKey.isNotEmpty()) {
      auto activeIt = araRegions.find(activeRegionKey);
      if (activeModification != nullptr && !araProjectIsCurrent(*activeModification)) {
        // Edited from another window since: the selection made once the editor
        // is up reads the clip again. Until then there is nothing to show.
        auto displaced = mc->exchangeProject(nullptr);
        juce::ignoreUnused(displaced);
        restoredPersistentProject = true;
      } else if (activeIt != araRegions.end() && activeIt->second.project) {
        auto displaced =
            mc->exchangeProject(std::move(activeIt->second.project));
        juce::ignoreUnused(displaced);
        bindAraUndoManager(activeIt->second.ensureUndoManager());
        mc->bindRealtimeProcessor(realtimeProcessor);
        canvasShowsActiveAraRegion = true;
        restoredPersistentProject = true;
      }
    }
#endif
    if (!restoredPersistentProject && araAnalysisProjectSnapshot) {
      if (!mc->getProject())
        araAnalysisController->setProject(std::make_unique<Project>());
      // Reopening a window or switching back to a linked track must not
      // overwrite a backend while its latest edit is still being rendered.
      const bool nonAra = !isARAModeActive();
      if (nonAra && mc->getProject() && pluginRender.covers(*mc->getProject())) {
        restoredPersistentProject = reusedPlayback = true;
      } else {
        const juce::ScopedValueSetter<bool> restoring(restoringPublishedSnapshot, nonAra);
        restoredPersistentProject = mc->restoreProjectSnapshot(*araAnalysisProjectSnapshot);
        reusedPlayback = restoredPersistentProject && nonAra;
      }
    } else if (!restoredPersistentProject &&
               getAraAnalysisProjectJson().isNotEmpty()) {
      restoredPersistentProject =
          mc->restoreProjectJson(getAraAnalysisProjectJson());
    }

    // Sync current APVTS parameter values to project
    if (auto *project = mc->getProject()) {
      if (restoredPersistentProject)
        adoptMacroParameters(*project);
      else
        attachMacroParameters(*project);

      const float po = pitchOffsetParamValue->load();
      const float fs = formantShiftParamValue->load();
      // A take keeps the offsets it was rendered with; a host value changed
      // while the window was closed then renders on the next editor tick.
      const bool hostLeads = restoredPersistentProject && !isARAModeActive();
      if (hostLeads) {
        cachedPitchOffset = project->getGlobalPitchOffset();
        cachedFormantShift = project->getFormantShift();
      } else {
        if (std::abs(po) > 0.001f)
          project->setGlobalPitchOffset(po);
        if (std::abs(fs) > 0.001f)
          project->setFormantShift(fs);
      }

      if (restoredPersistentProject && !hostLeads) {
        apvts.getParameter(PARAM_PITCH_OFFSET)
            ->setValueNotifyingHost(apvts.getParameter(PARAM_PITCH_OFFSET)
                                       ->convertTo0to1(
                                           project->getGlobalPitchOffset()));
        apvts.getParameter(PARAM_FORMANT_SHIFT)
            ->setValueNotifyingHost(apvts.getParameter(PARAM_FORMANT_SHIFT)
                                       ->convertTo0to1(
                                           project->getFormantShift()));
      }
      if (restoredPersistentProject) {
        // The published copy is already bound to the registry and host
        // archive. Republishing unchanged notes wakes every linked track.
        if (reusedPlayback && (pluginRender.covers(*project) ||
            (project->getGlobalPitchOffset() == araAnalysisProjectSnapshot->getGlobalPitchOffset() &&
             project->getFormantShift() == araAnalysisProjectSnapshot->getFormantShift()))) {
          headlessBackendCurrent = true;
        } else {
          araAnalysisProjectSnapshot = std::make_unique<Project>(*project);
          headlessBackendCurrent = false;
          invalidateAraAnalysisProjectJson();
          araAnalysisReady =
              project->getAudioData().waveform.getNumSamples() > 0 &&
              !project->getAudioData().f0.empty();
          publishPersistentProjectSnapshot(*project);
        }
      }
    }

    if (restorePlayback && (!restoredPersistentProject || !bindPublishedRealtimeProject()))
      mc->bindRealtimeProcessor(realtimeProcessor);
    mc->restoreViewportState(viewportState);

#if JucePlugin_Enable_ARA
    // The active region is normally set before the editor exists, so every
    // push on that path found mainComponent null and returned without doing
    // anything. Push once here so the ruler lines up with the host timeline
    // as soon as the canvas opens, rather than only after the clip is moved.
    pushTimelineDisplayOffset();
#endif
  } else {
    // The editor is closing, but ARA playback/bounce must keep working
    // headlessly. Re-point the realtime processor at the persistent backend
    // project snapshot (which holds the edited, synthesized waveform) and the
    // processor-owned vocoder, instead of nulling it and falling back to the
    // raw, unedited ARA source (which would lose edits and buzz from per-block
    // resampling).
    if (araAnalysisProjectSnapshot) {
      bindRealtimeProcessorHeadless();
    } else {
      realtimeProcessor.setProject(nullptr);
    }
  }
}

void PitchNetAudioProcessor::prepareEditorAnalysis() {
  if (!araAnalysisProjectSnapshot || !araAnalysisProjectSnapshot->getAudioData().deferredMel)
    return;
  if (!headlessCopyPool)
    headlessCopyPool = acquireHeadlessWorkers();
  // Start during window construction, before model/UI setup. A writable
  // copy can finish the same job itself if the pool is occupied by doubles.
  headlessCopyPool->addJob([source = std::weak_ptr<const Project>(araAnalysisProjectSnapshot)] {
    if (auto current = source.lock())
      ProjectSerializer::sourceMel(current->getAudioData());
  });
}

juce::AudioProcessorEditor *PitchNetAudioProcessor::createEditor() {
  prepareEditorAnalysis();
  return new PitchNetAudioProcessorEditor(*this);
}

// ============================================================================
// State Save / Load (versioned envelope)
// ============================================================================

namespace {
const juce::Identifier kKeyWithoutProject("keyWithoutProject");
}

void PitchNetAudioProcessor::getStateInformation(
    juce::MemoryBlock &destData) {
  destData.setSize(0);

  auto apvtsState = apvts.copyState();
  auto apvtsXml = apvtsState.createXml();
  // The request first: a render that finishes in between publishes its archive
  // and then clears the request, and one of the two must hold the edit.
  const auto request = pluginRender.current();
  const auto archive = std::atomic_load(&archiveSnapshot);
  if (apvtsXml) {
    // A key set or sent before anything is recorded has no project to be
    // saved in, so it travels with the parameters.
    apvtsXml->removeAttribute(kKeyWithoutProject);
    bool ara = false;
#if JucePlugin_Enable_ARA
    ara = araDocumentController != nullptr;
#endif
    if (!archive && !ara && macroParameters->projectKeyInitialized) {
      Project keyOnly;
      keyOnly.setMacroParameters(macroParameters);
      apvtsXml->setAttribute(kKeyWithoutProject,
                             juce::JSON::toString(ProjectSerializer::toJson(keyOnly, false, false), true));
    }
  }
  const juce::String parametersXml = apvtsXml ? apvtsXml->toString()
                                              : juce::String();

  bool hostBackedARA = false;
#if JucePlugin_Enable_ARA
  // When this processor is attached to an ARA document, the host already owns
  // the immutable source and the ARA object stream persists ProcessedRegionData
  // for edited playback. Keep ordinary/non-ARA plugin state self-contained.
  hostBackedARA = araDocumentController != nullptr;
#endif

  // The renderer writes to its working Project. Host saves pin the last
  // published project and never read an editor or a buffer being rendered.
  const auto edit = archive && !hostBackedARA
      ? PendingRenderArchive::editFor(request, archive->project, archive->pendingMetadata) : nullptr;
  const auto revision = archive ? archive->revision : 0;
  const std::lock_guard<std::mutex> cacheLock(stateSaveMutex);
  if (!edit && revision == cachedArchiveRevision && cachedParametersXml == parametersXml &&
      cachedHostBackedARA == hostBackedARA && cachedPluginStateBlock.getSize() > 0) {
    destData = cachedPluginStateBlock;
    return;
  }
  // Write the archive straight into the host's block and back-patch its length
  // rather than staging it in a second MemoryBlock first, which doubled both
  // the peak footprint and the copying.
  // The stream is made only here: on destruction it trims the host's block to
  // what it wrote, so one made before the cached return above cut the cached
  // state to zero bytes - every save with nothing changed since the last one
  // stored an empty plug-in.
  juce::MemoryOutputStream out(destData, false);
  out.writeInt(static_cast<int>(kPluginStateMagic));
  out.writeInt(kPluginStateBinaryVersion);
  writeStateString(out, parametersXml);

  const auto lengthFieldPosition = out.getPosition();
  out.writeInt64(0);
  const auto archiveStart = out.getPosition();
  if (archive) {
    const auto archiveMode = stateArchiveMode(hostBackedARA);
    if (edit) {
      const auto metadata = juce::JSON::toString(ProjectSerializer::toJson(*edit, false, false), false);
      ProjectSerializer::toBinaryArchive(*edit, out, archiveMode, metadata, &archive->project->getAudioData());
    } else {
      ProjectSerializer::toBinaryArchive(archive->project, out, archiveMode, archive->metadata.json(),
                                         waveformPlanCache);
    }
  }
  const auto archiveEnd = out.getPosition();

  out.setPosition(lengthFieldPosition);
  out.writeInt64(archiveEnd - archiveStart);
  out.setPosition(archiveEnd);
  if (edit) {
    PendingRenderArchive::write(out, *edit);
    out.flush();
    return; // Never cache a pending edit under the completed revision.
  }
  out.flush();

  cachedArchiveRevision = revision;
  cachedParametersXml = parametersXml;
  cachedHostBackedARA = hostBackedARA;
  // Keep the fast repeated-save path for small presets. Long captures already
  // have an immutable archive and cached JSON; retaining another full copy of
  // every host block would cost almost a GiB for fourteen 68 MB inserts.
  constexpr size_t maxCachedBytes = 8 * 1024 * 1024;
  // Large takes can become small on disk (silent sections, duplicated
  // channels). The block plan is sufficient for these even under 8 MiB.
  const bool planned = archive && waveformPlanCache.matches(archive->project);
  if (!planned && destData.getSize() <= maxCachedBytes)
    cachedPluginStateBlock = destData;
  else
    cachedPluginStateBlock.reset();
}

void PitchNetAudioProcessor::resumeSavedRender(const void *data, size_t bytes) {
  if (!araAnalysisProjectSnapshot || !araAnalysisController || bytes < PendingRenderArchive::headerBytes)
    return;
#if JucePlugin_Enable_ARA
  if (araDocumentController || isPlaybackRenderer())
    return;
#endif
  auto *backend = araAnalysisController->getProject();
  if (!backend) {
    auto edit = araAnalysisProjectSnapshot->makeLightCopy(false, false);
    if (!PendingRenderArchive::restore(data, bytes, *edit))
      return;
    edit->getAudioData() = araAnalysisProjectSnapshot->getAudioData();
    araAnalysisController->setProject(std::make_unique<Project>(std::move(*edit)));
    backend = araAnalysisController->getProject();
  } else if (!PendingRenderArchive::restore(data, bytes, *backend)) {
    return;
  }

  // Hosts can load off the message thread. Reserve the edit immediately so a
  // second save or editor open cannot drop it before the first callback.
  headlessBackendCurrent = true;
  const auto request = pluginRender.begin(*backend, 0, {}, false, araAnalysisProjectSnapshot);
  juce::MessageManager::callAsync([delivery = captureDelivery, request] {
    const std::lock_guard<std::mutex> lock(delivery->mutex);
    auto *owner = delivery->owner;
    if (!owner || owner->pluginRender.current() != request || !owner->araAnalysisController ||
        owner->araAnalysisController->getProject() != request->project)
      return;
    owner->requestPluginProjectRender(*request->project);
  });
}

void PitchNetAudioProcessor::setStateInformation(const void *data,
                                                   int sizeInBytes) {
  if (!data || sizeInBytes <= 0)
    return;
  const auto beginRestore = [this]() {
    stateLoadRevision.fetch_add(1);
    pluginRender.clear();
    araRenderPendingRerun.store(false);
    regionCanvasRenderPendingRerun.store(false);
    captureEpoch.fetch_add(1);
    activeReplacement.store(0);
    captureController->stop();
    if (araAnalysisController)
      araAnalysisController->requestCancelLoading();
    araAnalysisLoading = false;
    pitchHistory = {};
    // Incoming state replaces whatever this processor held, so the blob
    // cached for the previous project must not outlive it - a later save
    // could otherwise hand the host the state we just replaced.
    std::atomic_store(&archiveSnapshot, std::shared_ptr<const ArchiveSnapshot>{});
    {
      const std::lock_guard<std::mutex> cacheLock(stateSaveMutex);
      cachedPluginStateBlock.reset();
      waveformPlanCache = {};
    }

    undoManager->clear();
    for (auto &[regionKey, regionState] : araRegions) {
      juce::ignoreUnused(regionKey);
      if (regionState.undoManager)
        regionState.undoManager->clear();
    }
    araRegions.clear();
#if JucePlugin_Enable_ARA
    activeRegionKey.clear();
    activeRegionSelector.clear();
    activeModification = nullptr;
    canvasShowsActiveAraRegion = false;
#endif
    if (mainComponent)
      mainComponent->bindUndoManager(undoManager.get());
  };

  const auto parseParameters = [](const juce::String &xmlText) -> juce::ValueTree {
    if (auto xml = juce::parseXML(xmlText); xml && xml->hasTagName("PitchNetParameters"))
      return juce::ValueTree::fromXml(*xml);
    return {};
  };
  const auto restoreParameters = [this](const juce::ValueTree &tree) {
    if (tree.isValid()) {
      apvts.replaceState(tree);
      restoreDoubleGroupFromState();
    }
  };
  const auto clearNonAraProject = [this]() {
#if JucePlugin_Enable_ARA
    if (araDocumentController != nullptr)
      return;
#endif
    stopPluginAudition();
    realtimeProcessor.setProject(nullptr);
    if (araAnalysisController)
      araAnalysisController->setProject(nullptr);
    araAnalysisProjectSnapshot.reset();
    araAnalysisReady = false;
    headlessBackendCurrent = false;
    invalidateAraAnalysisProjectJson();
    Project empty;
    attachMacroParameters(empty);
    if (mainComponent) {
      mainComponent->exchangeProject(std::make_unique<Project>(empty));
      mainComponent->hideAnalysisProgress();
    }
    InstanceRegistry::get().publish(instanceRegistryId, empty);
  };

  {
    juce::MemoryInputStream in(data, static_cast<size_t>(sizeInBytes), false);
    if (static_cast<std::uint32_t>(in.readInt()) == kPluginStateMagic) {
      if (in.readInt() != kPluginStateBinaryVersion)
        return;

      juce::String parametersXml;
      if (!readStateString(in, parametersXml) || in.getNumBytesRemaining() < 8)
        return;
      const auto parameters = parseParameters(parametersXml);
      if (!parameters.isValid())
        return;
      const auto projectBytes = in.readInt64();
      if (projectBytes < 0 || projectBytes > std::numeric_limits<int>::max() ||
          projectBytes > in.getNumBytesRemaining())
        return;
      const auto *projectData = static_cast<const char *>(data) + in.getPosition();
      const auto tail = static_cast<size_t>(in.getNumBytesRemaining() - projectBytes);
      std::unique_ptr<Project> decoded;
      // Validate the host's bytes before retiring a playing project, losing
      // undo history, staging an edit or changing any shared controls.
      if (projectBytes > 0) {
        decoded = std::make_unique<Project>();
        bool deferMel = !mainComponent && tail == 0;
#if JucePlugin_Enable_ARA
        deferMel = deferMel && !araDocumentController && !isPlaybackRenderer();
#endif
        if (!ProjectSerializer::fromBinaryArchive(
                *decoded, projectData, static_cast<size_t>(projectBytes),
                deferMel ? ProjectSerializer::MelRestore::deferred
                         : ProjectSerializer::MelRestore::immediate)) {
          // Older envelopes could embed a JSON project. Never reinterpret
          // damaged binary audio or an unknown binary version as UTF-8.
          if (!ProjectSerializer::fromLegacyJson(*decoded, projectData,
                                                 static_cast<size_t>(projectBytes)))
            return;
        }
      }
      beginRestore();
      restoreParameters(parameters);
      if (!decoded) {
        restoreKeyWithoutProject(parameters.getProperty(kKeyWithoutProject).toString());
        clearNonAraProject();
      }
      else if (installRestoredProject(std::move(decoded)) && tail != 0)
        resumeSavedRender(projectData + projectBytes, tail);
      return;
    }
  }

  // Legacy JSON can contain an envelope or a bare project. Parse the
  // complete object into a temporary before clearing the playing take.
  auto parsed = ProjectSerializer::parseLegacyObject(data, static_cast<size_t>(sizeInBytes));
  if (!parsed.isObject())
    return;
  const bool envelope = parsed.hasProperty("pluginStateVersion");
  const auto xml = envelope ? parsed.getProperty("parametersXml", "").toString() : juce::String{};
  const auto parameters = parseParameters(xml);
  if (xml.isNotEmpty() && !parameters.isValid())
    return;
  const auto state = envelope ? parsed.getProperty("projectState", {}) : parsed;
  std::unique_ptr<Project> decoded;
  if (!state.isVoid()) {
    decoded = std::make_unique<Project>();
    if (!ProjectSerializer::fromLegacyJson(*decoded, state))
      return;
  } else if (!parameters.isValid()) {
    return;
  }

  beginRestore();
  restoreParameters(parameters);
  if (!decoded) {
    clearNonAraProject();
    return;
  }
  const float pitch = decoded->getGlobalPitchOffset();
  const float formant = decoded->getFormantShift();
  if (installRestoredProject(std::move(decoded)) && !envelope) {
    // Bare project JSON predates host parameter storage.
    auto *pitchParam = apvts.getParameter(PARAM_PITCH_OFFSET);
    auto *formantParam = apvts.getParameter(PARAM_FORMANT_SHIFT);
    pitchParam->setValueNotifyingHost(pitchParam->convertTo0to1(pitch));
    formantParam->setValueNotifyingHost(formantParam->convertTo0to1(formant));
  }
}

// ============================================================================
// Plugin Filter Factory
// ============================================================================

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
  return new PitchNetAudioProcessor();
}

#if JucePlugin_Enable_ARA

const ARA::ARAFactory *JUCE_CALLTYPE createARAFactory() {
  return juce::ARADocumentControllerSpecialisation::createARAFactory<
      PitchNetDocumentController>();
}

std::unique_ptr<Project> PitchNetAudioProcessor::copyAraRegionProject(
    const juce::String &key) const {
  if (key == activeRegionKey && canvasShowsActiveAraRegion && mainComponent)
    if (auto *project = mainComponent->getProject())
      return std::make_unique<Project>(*project);
  const auto it = araRegions.find(key);
  return it != araRegions.end() && it->second.project
             ? std::make_unique<Project>(*it->second.project) : nullptr;
}

const Project *PitchNetAudioProcessor::getAraProjectForPreview(
    PitchNetAudioModification *modification, std::uint64_t &revision,
    bool &fromCanvas) {
  revision = 0;
  fromCanvas = false;
  if (modification == nullptr)
    return nullptr;
  const auto modificationKey = pitchnetModificationKey(*modification);
  if (modificationKey == activeRegionKey && canvasShowsActiveAraRegion) {
    fromCanvas = true;
    revision = araCanvasEditSerial;
    return mainComponent != nullptr ? mainComponent->getProject() : nullptr;
  }
  auto it = araRegions.find(modificationKey);
  // Opening the editor does not select/hydrate every modification. Clones
  // and restored inactive regions can therefore have an archive but no entry
  // in this processor's project cache. Read their edit shell without changing
  // selection or launching analysis. Active analysis owns its own completion.
  if ((it == araRegions.end() || !it->second.project || !araProjectIsCurrent(*modification)) &&
      modificationKey != activeRegionKey) {
    juce::MemoryBlock archive;
    if (modification->copyProjectArchive(archive)) {
      restoreAraRegionProject(modificationKey, archive.getData(), archive.getSize(),
                              modification->getArchiveRevision());
      it = araRegions.find(modificationKey);
    }
  }
  if (it == araRegions.end() || !it->second.project)
    return nullptr;

  // Host-backed project archives omit waveforms. The separately saved render
  // supplies the inactive edited waveform without reading the source or
  // computing mel. Normal activation still hydrates originalWaveform/mel.
  auto &audio = it->second.project->getAudioData();
  if (audio.waveform.getNumSamples() == 0) {
    juce::AudioBuffer<float> processed;
    double rate = 0.0;
    juce::int64 start = 0;
    if (modification->copyProcessedAudio(processed, rate, start) && start == 0) {
      const double projectRate = audio.sampleRate > 0 ? audio.sampleRate : rate;
      if (juce::approximatelyEqual(rate, projectRate))
        audio.waveform.makeCopyOf(processed);
      else
        audio.waveform = AudioResampler::resample(processed, rate, projectRate);
      audio.sampleRate = juce::roundToInt(projectRate);
      ++it->second.revision;
    }
  }
  revision = it->second.revision;
  return it->second.project.get();
}

void PitchNetAudioProcessor::installAraRegionProject(
    juce::ARAPlaybackRegion *region, std::unique_ptr<Project> project) {
  const auto key = pitchnetRegionKey(*region);
  if (pendingRegionCanvasAnalysisKey == key) {
    // Host edits can finish while the editor is closed. Installing preserved
    // state must retire a pending job even when no canvas can be attached.
    regionCanvasAnalysisGeneration.fetch_add(1);
    if (regionCanvasController)
      regionCanvasController->requestCancelLoading();
    pendingRegionCanvasAnalysisKey.clear();
    regionCanvasAnalysisPending.store(false);
  }
  auto &state = araRegions[key];
  ++state.revision;
  // Old undo actions hold pointers to the previous notes and must not survive
  // replacement of that project. The host owns undo of region split/glue.
  state.ensureUndoManager()->clear();
  for (auto& entry : trackUndoManagers) entry.second->removeContext(key);
  if (key == activeRegionKey && mainComponent && canvasShowsActiveAraRegion) {
    auto previous = mainComponent->exchangeProject(nullptr);
    canvasShowsActiveAraRegion = false;
  }
  state.project = std::move(project);
  if (key == activeRegionKey) {
    updateActiveAraRegionProperties(region);
    showAraRegionProjectIfActive(key);
  }
}

void PitchNetAudioProcessor::setActiveAraRegion(
    juce::ARAPlaybackRegion *region) {
  if (region == nullptr)
    return;

  const auto key = pitchnetRegionKey(*region);
  if (key.isEmpty())
    return;

  const auto selector = pitchnetRegionSelector(*region);

  if (key != activeRegionKey && trackAnalysisRunning) {
    // A host selection can change even while our modal overlay is visible.
    // Retire the old job before selection code assigns a new pending key.
    cancelAraTrackAnalysisQueue();
    trackAnalysisCancelled = false;
    trackAnalysisAttempted.clear();
  }

  if (key == activeRegionKey) {
    // Studio One Event FX can bind and select the playback region before the
    // editor exists. That headless call records activeRegionKey but cannot
    // attach a Project or request region-canvas analysis. When the editor later
    // selects the same region, resume the missing UI initialisation instead of
    // treating the matching key as a completed activation.
    const bool analysisAlreadyPendingForRegion =
        regionCanvasAnalysisPending.load() &&
        pendingRegionCanvasAnalysisKey == key;
    if (mainComponent == nullptr || canvasShowsActiveAraRegion ||
        analysisAlreadyPendingForRegion) {
      // Same modification, so ownership is unchanged and the Project stays
      // bound - but a different window onto it needs its placement refreshed,
      // or the ruler, playhead and stamped span keep describing the sibling
      // that was selected before.
      if (selector != activeRegionSelector) {
        activeRegionSelector = selector;
        updateActiveAraRegionProperties(region);
      }
      bindAraUndoManager(araRegions[key].ensureUndoManager());
      return;
    }
  }

  // Return the outgoing region's actual Project to its store. Undo actions
  // retain pointers into this object, so copying a snapshot here would leave
  // that region's history pointing at destroyed notes and F0 arrays.
  if (activeRegionKey.isNotEmpty() && mainComponent != nullptr &&
      canvasShowsActiveAraRegion) {
    auto outgoing = mainComponent->exchangeProject(nullptr);
    if (outgoing) {
      stampActiveRegionSpan(*outgoing);
      araRegions[activeRegionKey].project = std::move(outgoing);
    }
  }

  activeRegionKey = key;
  activeRegionSelector = selector;
  activeModification = region->getAudioModification<PitchNetAudioModification>();
  activeRegionStartSeconds = std::max(0.0, region->getStartInPlaybackTime());
  activeRegionEndSeconds = std::max(activeRegionStartSeconds,
                                    region->getEndInPlaybackTime());
  activeStartSampleInModification =
      region->getStartInAudioModificationSamples();

  auto &incomingState = araRegions[key];
  auto *incomingUndoManager = incomingState.ensureUndoManager();
  if (mainComponent != nullptr)
    bindAraUndoManager(incomingUndoManager);

  // Show the incoming region's project. A project analysed in this session is
  // ready immediately. A restored ARA archive has all analysis/edit data but
  // deliberately lacks project waveforms and mel, so it takes the source-read
  // path below to rebuild them without neural analysis.
  if (mainComponent != nullptr) {
    auto it = araRegions.find(key);
    if (activeModification != nullptr &&
        (it == araRegions.end() || !it->second.project ||
         !araProjectIsCurrent(*activeModification))) {
      juce::MemoryBlock archive;
      if (activeModification->copyProjectArchive(archive)) {
        restoreAraRegionProject(key, archive.getData(), archive.getSize(),
                                activeModification->getArchiveRevision());
        // Restoring the archive can synchronously hydrate and move the Project
        // into the canvas. Its map slot is then empty by design, not evidence
        // that anything further needs loading.
        if (canvasShowsActiveAraRegion && mainComponent->getProject() != nullptr)
          return;
        it = araRegions.find(key);
      }
    }
    // The archived-key fallback that stood here loaded state filed under the
    // modification's persistent ID when the live lookup missed. Restored state
    // is now filed under the live key in the first place, so a miss here means
    // there is genuinely nothing to show and analysis should run.

    const bool needsSourceHydration =
        it != araRegions.end() && it->second.project &&
        araRegionProjectNeedsSourceHydration(key);
    if (it != araRegions.end() && it->second.project &&
        !needsSourceHydration) {
      regionCanvasAnalysisGeneration.fetch_add(1);
      if (regionCanvasController)
        regionCanvasController->requestCancelLoading();
      pendingRegionCanvasAnalysisKey.clear();
      regionCanvasAnalysisPending.store(false);
      attachMacroParameters(*it->second.project);
      auto displaced =
          mainComponent->exchangeProject(std::move(it->second.project));
      juce::ignoreUnused(displaced);
      mainComponent->updateHostAudioTimelineOffset(0.0);
      pushTimelineDisplayOffset();
      if (auto *shown = mainComponent->getProject())
        stampActiveRegionSpan(*shown);
      mainComponent->bindRealtimeProcessor(realtimeProcessor);
      canvasShowsActiveAraRegion = true;
      mainComponent->hideAnalysisProgress();
    } else if (araDocumentController != nullptr) {
      // The host selected a region that either has no project yet or has a
      // restored project waiting for its pristine ARA source. Do not expose a
      // partially hydrated project to editing.
      if (mainComponent->getProject() != nullptr) {
        auto displaced = mainComponent->exchangeProject(nullptr);
        juce::ignoreUnused(displaced);
      }
      canvasShowsActiveAraRegion = false;
      // Another clip may still be analysed for a window that has moved on.
      if (isAraCanvasWorkerRunning() && pendingRegionCanvasAnalysisKey != key) {
        regionCanvasAnalysisGeneration.fetch_add(1);
        regionCanvasController->requestCancelLoading();
      }
      pendingRegionCanvasAnalysisKey = key;
      regionCanvasAnalysisPending.store(true);
      mainComponent->setStatusMessage(TR("progress.analyzing"));
      mainComponent->showAnalysisProgress(0.0);
      // requestRegionCanvasAnalysis() hydrates restored state when possible,
      // otherwise it starts analysis. It may have to wait for sample access.
      araDocumentController->requestRegionCanvasAnalysis(region, this);
    }
  }
}

std::pair<double, double>
PitchNetAudioProcessor::activeRegionSpanInModificationTime() const {
  auto *source = activeModification != nullptr
                     ? activeModification->getAudioSource()
                     : nullptr;
  const double rate = source != nullptr ? source->getSampleRate() : 0.0;
  const double length =
      std::max(0.0, activeRegionEndSeconds - activeRegionStartSeconds);
  if (rate <= 0.0)
    return {0.0, length};
  const double start =
      static_cast<double>(activeStartSampleInModification) / rate;
  return {start, start + length};
}

void PitchNetAudioProcessor::pushTimelineDisplayOffset() const {
  if (mainComponent == nullptr)
    return;

  // regionStartInPlaybackTime - regionStartInModificationTime. Deliberately
  // unclamped: a region windowing the back of a take, placed near the start of
  // the timeline, legitimately yields a negative offset.
  const auto span = activeRegionSpanInModificationTime();
  const double offset =
      activeModification != nullptr ? activeRegionStartSeconds - span.first
                                    : 0.0;
  mainComponent->setTimelineDisplayOffset(offset);
}

void PitchNetAudioProcessor::stampActiveRegionSpan(Project &project) const {
  auto *source = activeModification != nullptr
                     ? activeModification->getAudioSource()
                     : nullptr;
  stampSpanInModificationTime(
      project, activeStartSampleInModification,
      std::max(0.0, activeRegionEndSeconds - activeRegionStartSeconds),
      source != nullptr ? source->getSampleRate() : 0.0);
}

void PitchNetAudioProcessor::updateActiveAraRegionProperties(
    juce::ARAPlaybackRegion *region) {
  if (region == nullptr)
    return;

  const auto key = pitchnetRegionKey(*region);
  const auto newStart = std::max(0.0, region->getStartInPlaybackTime());
  if (key.isEmpty() || key != activeRegionKey)
    return;
  // Siblings share the modification key, so the key alone would let an
  // unselected sibling's move or resize overwrite the selected region's
  // placement - and reselecting the selected region then returns early in
  // setActiveAraRegion(), leaving the ruler and seek mapping on the sibling.
  // Only the selected window updates the placement.
  if (activeRegionSelector.isNotEmpty() &&
      pitchnetRegionSelector(*region) != activeRegionSelector)
    return;

  activeModification = region->getAudioModification<PitchNetAudioModification>();
  activeRegionStartSeconds = newStart;
  activeRegionEndSeconds =
      std::max(activeRegionStartSeconds, region->getEndInPlaybackTime());
  activeStartSampleInModification =
      region->getStartInAudioModificationSamples();

  if (mainComponent != nullptr && canvasShowsActiveAraRegion) {
    mainComponent->updateHostAudioTimelineOffset(0.0);
    pushTimelineDisplayOffset();

    if (auto *project = mainComponent->getProject()) {
      stampRegionSpanInModificationTime(*project, region);

      publishPersistentProjectSnapshot(*project);

      if (araAnalysisReady)
        mainComponent->bindRealtimeProcessor(realtimeProcessor);
    }
  } else if (auto it = araRegions.find(key);
             it != araRegions.end() && it->second.project) {
    stampRegionSpanInModificationTime(*it->second.project, region);
  }
}

bool PitchNetAudioProcessor::isAraCanvasWorkerRunning() const {
  // A cancelled job may still be winding down; it can no longer publish, so it
  // must not hold up the next one.
  return regionCanvasAnalysisPending.load() && regionCanvasController &&
         regionCanvasController->isLoading() &&
         !regionCanvasController->isLoadCancelled();
}

void PitchNetAudioProcessor::cancelAraTrackAnalysisQueue() {
  if (trackAnalysisRunning) {
    regionCanvasAnalysisGeneration.fetch_add(1);
    if (regionCanvasController)
      regionCanvasController->requestCancelLoading();
    pendingRegionCanvasAnalysisKey.clear();
    regionCanvasAnalysisPending.store(false);
    if (mainComponent) {
      mainComponent->hideAnalysisProgress();
    }
  }
  trackAnalysisRunning = false;
  trackAnalysisCancelled = true;
}

void PitchNetAudioProcessor::updateAraTrackAnalysisQueue(
    const std::vector<juce::ARAPlaybackRegion *> &regions) {
  if (!mainComponent || !mainComponent->isTrackViewMode()) {
    cancelAraTrackAnalysisQueue();
    trackAnalysisCancelled = false;
    trackAnalysisAttempted.clear();
    return;
  }
  if (trackAnalysisCancelled || !araDocumentController ||
      araDocumentController->isHostEditing())
    return;

  juce::ARARegionSequence *sequence = nullptr;
  for (auto *region : regions)
    if (region && pitchnetRegionSelector(*region) == activeRegionSelector)
      sequence = region->getRegionSequence();
  if (!sequence) {
    cancelAraTrackAnalysisQueue();
    trackAnalysisCancelled = false;
    return;
  }

  // Resolve only live host objects on each tick. Split/copy siblings share a
  // modification and therefore one analysis, while independent takes do not.
  std::set<juce::String> seen;
  std::vector<juce::ARAPlaybackRegion *> missing;
  for (auto *region : regions) {
    if (!region || region->getRegionSequence() != sequence)
      continue;
    const auto key = pitchnetRegionKey(*region);
    if (!seen.insert(key).second || trackAnalysisAttempted.count(key))
      continue;
    std::uint64_t revision = 0;
    bool fromCanvas = false;
    if (getAraProjectForPreview(
            region->getAudioModification<PitchNetAudioModification>(),
            revision, fromCanvas))
      continue; // Includes restored edit archives: never replace their edits.
    auto *source = region->getAudioModification()->getAudioSource();
    if (!source || !source->isSampleAccessEnabled() || source->getSampleRate() <= 0)
      continue; // Retry when the host makes samples available.
    if (key == activeRegionKey)
      missing.insert(missing.begin(), region);
    else
      missing.push_back(region);
  }

  const bool busy = isAraCanvasWorkerRunning();
  // Rendering uses this controller's Project too. Let existing synthesis and
  // model reloads finish before starting a job that replaces that Project.
  if (!busy && regionCanvasController && regionCanvasController->isInferenceBusy())
    return;
  if (!trackAnalysisRunning && (busy || !missing.empty())) {
    trackAnalysisRunning = true;
    trackAnalysisFinished = 0;
    trackAnalysisFailed = 0;
  }
  if (!trackAnalysisRunning)
    return;
  if (busy) {
    trackAnalysisAttempted.insert(pendingRegionCanvasAnalysisKey);
    missing.erase(std::remove_if(missing.begin(), missing.end(), [this](auto *region) {
      return pitchnetRegionKey(*region) == pendingRegionCanvasAnalysisKey;
    }), missing.end());
  }
  trackAnalysisTotal = trackAnalysisFinished + (busy ? 1 : 0) + (int)missing.size();
  if (!busy && missing.empty()) {
    trackAnalysisRunning = false;
    mainComponent->hideAnalysisProgress();
    if (trackAnalysisFailed > 0)
      mainComponent->setStatusMessage(TR("error.inference_failed") + " (" +
          juce::String(trackAnalysisFailed) + ")");
    return;
  }
  if (busy)
    return;

  auto *next = missing.front();
  trackAnalysisAttempted.insert(pitchnetRegionKey(*next));
  mainComponent->showAnalysisProgress((double)trackAnalysisFinished /
                                      std::max(1, trackAnalysisTotal));
  araDocumentController->requestRegionCanvasAnalysis(next, this);
  if (!isAraCanvasWorkerRunning()) {
    ++trackAnalysisFinished; // A read failure must not stall the entire queue.
    if (!hasAraRegionProject(pitchnetRegionKey(*next))) {
      ++trackAnalysisFailed;
      pendingRegionCanvasAnalysisKey.clear();
      regionCanvasAnalysisPending.store(false);
    }
  }
}

void PitchNetAudioProcessor::analyzeAraRegionForCanvas(
    const juce::String &regionKey, PitchNetAudioModification *modification,
    juce::int64 startSampleInModification, double timelineOffsetSeconds,
    const juce::AudioBuffer<float> &buffer, double sampleRate) {
  if (regionKey.isEmpty() || buffer.getNumSamples() <= 0 || sampleRate <= 0.0)
    return;

  // No audio is published at analysis time (unedited regions play their raw
  // source), but the editable analysis project is cached on the ARA
  // modification so Cubase can archive it using the same object-level model as
  // JUCE's ARAPluginDemo/VocalNet.
  if (!regionCanvasController)
    regionCanvasController = makeRenderController();

  const bool backgroundAnalysis = regionKey != activeRegionKey;
  const auto analysisGeneration =
      regionCanvasAnalysisGeneration.fetch_add(1) + 1;
  pendingRegionCanvasAnalysisKey = regionKey;
  regionCanvasAnalysisPending.store(true);

  if (mainComponent) {
    mainComponent->setStatusMessage(TR("progress.analyzing"));
    mainComponent->showAnalysisProgress(trackAnalysisRunning
        ? (double)trackAnalysisFinished / std::max(1, trackAnalysisTotal) : 0.0);
  }

  regionCanvasController->setHostAudioAsync(
      buffer, sampleRate,
      [this, analysisGeneration](double progress, const juce::String &msg) {
        if (regionCanvasAnalysisGeneration.load() != analysisGeneration)
          return;
        juce::MessageManager::callAsync(
            [this, analysisGeneration, progress, msg]() {
              if (regionCanvasAnalysisGeneration.load() !=
                      analysisGeneration ||
                  !regionCanvasAnalysisPending.load() ||
                  mainComponent == nullptr)
                return;

              // Resolve the current editor only after reaching the message
              // thread. The editor that launched this job may have been
              // replaced by the host, but mainComponent now points at the live
              // replacement and cannot be destroyed concurrently here.
              mainComponent->setStatusMessage(msg);
              mainComponent->showAnalysisProgress(trackAnalysisRunning
                  ? (trackAnalysisFinished + progress) / std::max(1, trackAnalysisTotal)
                  : progress);
            });
      },
      [this, regionKey, modification, startSampleInModification,
       analysisGeneration, sampleRate, backgroundAnalysis,
       timelineOffsetSeconds]() {
        if (!regionCanvasController ||
            regionCanvasAnalysisGeneration.load() != analysisGeneration)
          return;
        auto *project = regionCanvasController->getProject();
        if (!project || !projectHasRestorableAnalysisData(*project)) {
          pendingRegionCanvasAnalysisKey.clear();
          regionCanvasAnalysisPending.store(false);
          if (trackAnalysisRunning) {
            ++trackAnalysisFinished;
            ++trackAnalysisFailed;
          }
          else if (mainComponent)
            mainComponent->hideAnalysisProgress();
          return;
        }

        // Analysis is modification-scoped now: the project covers the
        // whole modification and the caller passes zero for the offset.
        juce::ignoreUnused(timelineOffsetSeconds);
        // Length, not absolute end: the span starts at the region's offset
        // into the modification, so pass what remains of the take from there.
        stampSpanInModificationTime(
            *project, startSampleInModification,
            std::max(0.0, project->getAudioData().getDuration() -
                              static_cast<double>(startSampleInModification) /
                                  std::max(1.0, sampleRate)),
            sampleRate);

        attachMacroParameters(*project);

        // Cache this region's analysis so re-selecting it is instant and its
        // edits persist across switches.
        auto &regionState = araRegions[regionKey];
        regionState.project = std::make_unique<Project>(*project);
        auto *regionUndoManager = regionState.ensureUndoManager();
        regionUndoManager->clear();
        const bool completedPendingRegion =
            pendingRegionCanvasAnalysisKey == regionKey;

        // State/editor reconstruction can clear activeRegionKey while leaving
        // this exact region analysis pending.  In that case the pending key is
        // still the authoritative selection, so restore its active placement
        // before deciding whether to attach the completed Project.
        if (!backgroundAnalysis && completedPendingRegion && activeRegionKey.isEmpty()) {
          activeRegionKey = regionKey;
          activeModification = modification;
          // Placement is the live region's, in host time, exactly as
          // setActiveAraRegion() records it. The analysis offset is always
          // zero and the project spans the whole modification, so neither can
          // stand in for the region's position or length.
          juce::ARAPlaybackRegion *placement = nullptr;
          if (araDocumentController != nullptr) {
            auto *current = araDocumentController->getCurrentPlaybackRegion();
            if (current != nullptr && pitchnetRegionKey(*current) == regionKey)
              placement = current;
          }
          if (placement == nullptr && modification != nullptr) {
            const auto &regions =
                modification->getPlaybackRegions<juce::ARAPlaybackRegion>();
            if (!regions.empty())
              placement = regions.front();
          }
          if (placement != nullptr) {
            activeRegionSelector = pitchnetRegionSelector(*placement);
            activeRegionStartSeconds =
                std::max(0.0, placement->getStartInPlaybackTime());
            activeRegionEndSeconds = std::max(
                activeRegionStartSeconds, placement->getEndInPlaybackTime());
            activeStartSampleInModification =
                placement->getStartInAudioModificationSamples();
          } else {
            activeRegionStartSeconds = 0.0;
            activeRegionEndSeconds = project->getAudioData().getDuration();
            activeStartSampleInModification = startSampleInModification;
          }
        }

        // Paint it onto the canvas if it is still the active region.
        if (regionKey == activeRegionKey && mainComponent) {
          // The canvas is in modification time; the placement is host time.
          const auto latestSpan = activeRegionSpanInModificationTime();
          auto displaced = mainComponent->exchangeProject(
              std::move(araRegions[regionKey].project));
          juce::ignoreUnused(displaced);
          bindAraUndoManager(regionUndoManager);
          // The host may move the region while analysis is running. The
          // analyzed Project is anchored at the position captured at launch;
          // repad every waveform/F0/note array to the latest host position
          // before exposing it, so content and boundary move together.
          mainComponent->updateHostAudioTimelineOffset(0.0);
          pushTimelineDisplayOffset();
          if (auto *positionedProject = mainComponent->getProject())
            stampActiveRegionSpan(*positionedProject);
          mainComponent->bindRealtimeProcessor(realtimeProcessor);
          canvasShowsActiveAraRegion = true;

          // Once the newly analysed project is on the canvas, bring its ARA
          // region into view instead of leaving the viewport at the prior one.
          mainComponent->focusTimelineRange(latestSpan.first, latestSpan.second);
        }

        if (modification != nullptr) {
          persistAraRegionProject(*modification);
        }

        // No audio is published on analysis: an unedited region plays its raw
        // ARA source (VocalNet's model). resynth-on-edit publishes processed
        // audio only for regions the user actually edits — no full re-synthesis
        // of unchanged audio.
        if (completedPendingRegion) {
          pendingRegionCanvasAnalysisKey.clear();
          regionCanvasAnalysisPending.store(false);
        }
        if (trackAnalysisRunning)
          ++trackAnalysisFinished;
        if (mainComponent && !trackAnalysisRunning &&
            (regionKey == activeRegionKey || completedPendingRegion))
          mainComponent->hideAnalysisProgress();
      });
}

void PitchNetAudioProcessor::releaseAraModificationCanvas(
    PitchNetAudioModification *modification) {
  if (modification == nullptr || activeModification != modification)
    return;

  if (mainComponent != nullptr && canvasShowsActiveAraRegion &&
      activeRegionKey.isNotEmpty()) {
    // Deactivation is reversible - redo can reactivate this same object - so
    // the edited project has to survive in the region cache. Discarding it here
    // lost every edit made since the last save whenever a track version was
    // deactivated.
    araRegions[activeRegionKey].project =
        mainComponent->exchangeProject(nullptr);
    mainComponent->bindUndoManager(activeUndoTrackKey.isNotEmpty()
        ? getTrackUndoManager(activeUndoTrackKey) : undoManager.get());
  }

  activeModification = nullptr;
  activeRegionKey.clear();
  activeRegionSelector.clear();
  canvasShowsActiveAraRegion = false;
}

// The host is destroying the selected region. Its selector would outlive it,
// and the sibling guard in updateActiveAraRegionProperties() would then ignore
// every surviving sibling, leaving the ruler, seek mapping and highlighted span
// on the deleted slice. Nothing is selected afterwards, as when a host deletes
// a selected event; the edits stay with the modification.
void PitchNetAudioProcessor::forgetAraPlaybackRegion(
    juce::ARAPlaybackRegion *region) {
  if (region == nullptr || activeRegionSelector.isEmpty() ||
      pitchnetRegionSelector(*region) != activeRegionSelector)
    return;

  releaseAraModificationCanvas(
      region->getAudioModification<PitchNetAudioModification>());
}

void PitchNetAudioProcessor::forgetAraModification(
    PitchNetAudioModification *modification) {
  if (modification == nullptr)
    return;

  releaseAraModificationCanvas(modification);

  // Invalidate pending analysis BEFORE erasing. analyzeAraRegionForCanvas()
  // captures a raw PitchNetAudioModification* in its completion, so a callback
  // landing after this point would otherwise refile state under a dead key or
  // touch a destroyed object. This is the only destruction path, so bumping the
  // generation here is what makes that captured pointer safe: every completion
  // compares the generation before dereferencing.
  if (pendingRegionCanvasAnalysisKey == pitchnetModificationKey(*modification)) {
    regionCanvasAnalysisGeneration.fetch_add(1);
    if (regionCanvasController)
      regionCanvasController->requestCancelLoading();
    pendingRegionCanvasAnalysisKey.clear();
    regionCanvasAnalysisPending.store(false);
  }

  // Edit state is filed under the modification's live key - one entry, not a
  // prefixed family. This previously matched on a "<id>:" prefix left over from
  // the per-region key scheme, which the modification-owned key never matches,
  // so nothing was ever erased and every destroyed modification leaked its
  // Project and undo history. The object is still alive here, so its live key
  // is safe to read.
  const auto key = pitchnetModificationKey(*modification);
  for (auto& entry : trackUndoManagers) entry.second->removeContext(key);
  const auto it = araRegions.find(key);
  if (it != araRegions.end()) {
    if (it->second.undoManager != nullptr)
      it->second.undoManager->clear();
    araRegions.erase(it);
  }
}

bool PitchNetAudioProcessor::serializeAraRegionProject(
    const juce::String &regionKey, juce::MemoryBlock &out) const {
  out.setSize(0);

  const Project *project = nullptr;
  if (regionKey == activeRegionKey && canvasShowsActiveAraRegion &&
      mainComponent != nullptr)
    project = mainComponent->getProject();
  if (project == nullptr) {
    const auto it = araRegions.find(regionKey);
    if (it != araRegions.end())
      project = it->second.project.get();
  }
  if (project == nullptr)
    return false;

  return ProjectSerializer::toBinaryArchive(
             *project, out,
             ProjectSerializer::BinaryArchiveMode::hostBackedARA) &&
         out.getSize() > 0;
}

void PitchNetAudioProcessor::persistAraRegionProject(
    PitchNetAudioModification &modification) {
  const auto key = pitchnetModificationKey(modification);
  juce::MemoryBlock archive;
  if (serializeAraRegionProject(key, archive))
    araRegions[key].archiveRevision =
        modification.setProjectArchive(archive.getData(), archive.getSize());
}

bool PitchNetAudioProcessor::araProjectIsCurrent(
    const PitchNetAudioModification &modification) const {
  const auto it = araRegions.find(pitchnetModificationKey(modification));
  return it == araRegions.end() || it->second.archiveRevision == 0 ||
         it->second.archiveRevision == modification.getArchiveRevision();
}

void PitchNetAudioProcessor::reloadStaleAraCanvas() {
  if (mainComponent == nullptr || !canvasShowsActiveAraRegion ||
      activeModification == nullptr || regionCanvasAnalysisPending.load() ||
      araProjectIsCurrent(*activeModification))
    return;
  // Wait until the other window has settled; it stores every edit.
  const auto revision = activeModification->getArchiveRevision();
  if (std::exchange(staleCanvasRevision, revision) != revision)
    return;
  if (isPluginRenderBusy() || (regionCanvasController &&
      regionCanvasController->getIncrementalSynth()->isSynthesizing()))
    return;
  for (auto *region : activeModification->getPlaybackRegions<juce::ARAPlaybackRegion>())
    if (region != nullptr && pitchnetRegionSelector(*region) == activeRegionSelector) {
      if (araRegions[activeRegionKey].undoManager)
        araRegions[activeRegionKey].undoManager->clear();
      for (auto &entry : trackUndoManagers)
        entry.second->removeContext(activeRegionKey);
      const auto displaced = mainComponent->exchangeProject(nullptr);
      canvasShowsActiveAraRegion = false;
      setActiveAraRegion(region);
      return;
    }
}

bool PitchNetAudioProcessor::hasAraRegionProject(
    const juce::String &regionKey) const {
  if (regionKey == activeRegionKey && canvasShowsActiveAraRegion &&
      mainComponent != nullptr && mainComponent->getProject() != nullptr)
    return true;
  const auto it = araRegions.find(regionKey);
  return it != araRegions.end() && it->second.project != nullptr;
}

bool PitchNetAudioProcessor::araRegionProjectNeedsSourceHydration(
    const juce::String &regionKey) const {
  const Project *project = nullptr;
  if (regionKey == activeRegionKey && canvasShowsActiveAraRegion &&
      mainComponent != nullptr)
    project = mainComponent->getProject();
  if (project == nullptr) {
    const auto it = araRegions.find(regionKey);
    if (it != araRegions.end())
      project = it->second.project.get();
  }

  if (project == nullptr)
    return false;

  const auto &audioData = project->getAudioData();
  return audioData.waveform.getNumSamples() <= 0 ||
         audioData.originalWaveform.getNumSamples() <= 0 ||
         audioData.melSpectrogram.empty();
}


bool PitchNetAudioProcessor::hydrateAraRegionProject(
    const juce::String &regionKey,
    const juce::AudioBuffer<float> &sourceBuffer,
    double sourceSampleRate, const PitchNetAudioModification *modification) {
  if (regionKey.isEmpty() || sourceBuffer.getNumChannels() <= 0 ||
      sourceBuffer.getNumSamples() <= 0 || sourceSampleRate <= 0.0)
    return false;

  Project *project = nullptr;
  if (regionKey == activeRegionKey && canvasShowsActiveAraRegion &&
      mainComponent != nullptr)
    project = mainComponent->getProject();
  if (project == nullptr) {
    const auto it = araRegions.find(regionKey);
    if (it != araRegions.end())
      project = it->second.project.get();
  }
  if (project == nullptr)
    return false;

  auto &audioData = project->getAudioData();

  // A freshly split clone arrives with everything already populated, so
  // hydration is a no-op for it.
  const bool takesEarlyOut = audioData.waveform.getNumSamples() > 0 &&
                             audioData.originalWaveform.getNumSamples() > 0 &&
                             !audioData.melSpectrogram.empty();
  if (takesEarlyOut)
    return true;

  // Region analysis is stored at PitchNet's working rate, which can differ
  // from the ARA source rate. Recreate the same resampled pristine buffer that
  // EditorController produced during the original analysis.
  const double projectSampleRate =
      audioData.sampleRate > 0 ? static_cast<double>(audioData.sampleRate)
                               : sourceSampleRate;
  juce::AudioBuffer<float> resampledSource;
  const juce::AudioBuffer<float> *hydratedSource = &sourceBuffer;
  if (!juce::approximatelyEqual(projectSampleRate, sourceSampleRate)) {
    resampledSource = AudioResampler::resample(
        sourceBuffer, sourceSampleRate, projectSampleRate);
    if (resampledSource.getNumSamples() <= 0)
      return false;
    hydratedSource = &resampledSource;
  }

  // A timeline-era length check lived here: it compared the end of
  // playbackRegionRanges against the source buffer length, on the assumption
  // that both ran from timeline zero. Ranges are now in modification time and
  // the buffer is always the whole modification, so that comparison only
  // passed when a region happened to end at the end of the take - and sent
  // every other region into a needless full re-analysis, discarding its edits.

  audioData.sampleRate = juce::roundToInt(projectSampleRate);
  if (audioData.originalWaveform.getNumSamples() <= 0)
    audioData.originalWaveform.makeCopyOf(*hydratedSource);

  if (audioData.melSpectrogram.empty()) {
    const auto &sourceWaveform = audioData.originalWaveform;
    MelSpectrogram melComputer(audioData.sampleRate, N_FFT, HOP_SIZE,
                               NUM_MELS, FMIN, FMAX);
    audioData.melSpectrogram = melComputer.compute(
        sourceWaveform.getReadPointer(selectAnalysisChannel(sourceWaveform)),
        sourceWaveform.getNumSamples());
    if (audioData.melSpectrogram.empty()) {
      ARA_DIAG("hydrateFailed key=" + regionKey + " reason=melComputeFailed");
      return false;
    }
  }

  // Prefer the separately persisted render as the authoritative waveform: it
  // already contains every saved edit, including global processing. Start from
  // the pristine source - the whole modification, in modification time, with no
  // timeline padding - and let the processed audio replace it where present.
  if (audioData.waveform.getNumSamples() <= 0) {
    audioData.waveform.makeCopyOf(*hydratedSource);

    if (modification != nullptr) {
      juce::AudioBuffer<float> processedAudio;
      double processedRate = 0.0;
      juce::int64 processedStartInModification = 0;
      const bool hasProcessedAudio = modification->copyProcessedAudio(
          processedAudio, processedRate, processedStartInModification);

      // Processed audio is modification-scoped and stored at offset zero, so
      // it already IS the edited waveform for the whole take. The previous
      // timeline splice rebuilt the buffer starting at the region's offset
      // into the modification, which then got published at offset zero - so
      // every region read its own offset into an already-offset buffer and
      // played the wrong part of the take.
      if (hasProcessedAudio && processedAudio.getNumSamples() > 0) {
        jassert(processedStartInModification == 0);
        if (!juce::approximatelyEqual(processedRate, projectSampleRate)) {
          auto converted = AudioResampler::resample(
              processedAudio, processedRate, projectSampleRate);
          if (converted.getNumSamples() > 0)
            audioData.waveform.makeCopyOf(converted);
        } else {
          audioData.waveform.makeCopyOf(processedAudio);
        }
        // Songs saved by earlier versions hold a mono render of a stereo clip.
        // Give every unedited moment its own right side back; edited moments
        // get theirs when they are rendered again.
        const auto &original = audioData.originalWaveform;
        if (audioData.waveform.getNumChannels() == 1 && original.getNumChannels() > 1) {
          audioData.waveform.setSize(original.getNumChannels(),
                                     audioData.waveform.getNumSamples(), true, true);
          const int shared = std::min(audioData.waveform.getNumSamples(),
                                      original.getNumSamples());
          const auto *left = original.getReadPointer(0);
          const auto *mono = audioData.waveform.getReadPointer(0);
          for (int ch = 1; ch < original.getNumChannels(); ++ch) {
            audioData.waveform.copyFrom(ch, 0, audioData.waveform, 0, 0,
                                        audioData.waveform.getNumSamples());
            auto *out = audioData.waveform.getWritePointer(ch);
            const auto *side = original.getReadPointer(ch);
            for (int i = 0; i < shared; ++i)
              if (std::abs(mono[i] - left[i]) < 1.0e-5f)
                out[i] = side[i];
          }
        }
      }
    }
  }

  // Untouched regions and processed renders that no longer cover a
  // trimmed/extended region remain source-backed. There is intentionally no
  // per-note waveform reconstruction path: the composite render is now the
  // sole persisted edited-audio representation.
  if (pendingRegionCanvasAnalysisKey == regionKey) {
    pendingRegionCanvasAnalysisKey.clear();
    regionCanvasAnalysisPending.store(false);
  }
  return true;
}

bool PitchNetAudioProcessor::araRegionProjectAppearsToCover(
    const juce::String &regionKey, double regionStart, double regionEnd) const {
  const Project *project = nullptr;
  if (regionKey == activeRegionKey && canvasShowsActiveAraRegion &&
      mainComponent != nullptr)
    project = mainComponent->getProject();
  if (project == nullptr) {
    const auto it = araRegions.find(regionKey);
    if (it != araRegions.end())
      project = it->second.project.get();
  }
  return project != nullptr &&
         projectAppearsToCoverRegion(*project, regionStart, regionEnd);
}

bool PitchNetAudioProcessor::restoredAraProjectAppearsToCover(
    double regionStart, double regionEnd) const {
  return araAnalysisProjectSnapshot != nullptr &&
         projectAppearsToCoverRegion(*araAnalysisProjectSnapshot, regionStart,
                                     regionEnd);
}

bool PitchNetAudioProcessor::showAraRegionProjectIfActive(
    const juce::String &regionKey) {
  if (regionKey.isEmpty() || regionKey != activeRegionKey ||
      mainComponent == nullptr)
    return false;

  if (canvasShowsActiveAraRegion && mainComponent->getProject() != nullptr) {
    const auto &audioData = mainComponent->getProject()->getAudioData();
    return audioData.waveform.getNumSamples() > 0 &&
           audioData.originalWaveform.getNumSamples() > 0 &&
           !audioData.melSpectrogram.empty();
  }

  auto it = araRegions.find(regionKey);
  if (it == araRegions.end() || !it->second.project)
    return false;
  if (araRegionProjectNeedsSourceHydration(regionKey))
    return false;

  regionCanvasAnalysisGeneration.fetch_add(1);
  if (regionCanvasController)
    regionCanvasController->requestCancelLoading();
  if (pendingRegionCanvasAnalysisKey == regionKey)
    pendingRegionCanvasAnalysisKey.clear();
  regionCanvasAnalysisPending.store(false);
  auto *regionUndoManager = it->second.ensureUndoManager();
  attachMacroParameters(*it->second.project);
  auto displaced =
      mainComponent->exchangeProject(std::move(it->second.project));
  juce::ignoreUnused(displaced);
  bindAraUndoManager(regionUndoManager);
  mainComponent->updateHostAudioTimelineOffset(0.0);
  pushTimelineDisplayOffset();
  if (auto *shown = mainComponent->getProject())
    stampActiveRegionSpan(*shown);
  mainComponent->bindRealtimeProcessor(realtimeProcessor);
  canvasShowsActiveAraRegion = true;
  mainComponent->hideAnalysisProgress();
  {
    const auto span = activeRegionSpanInModificationTime();
    mainComponent->focusTimelineRange(span.first, span.second);
  }
  return true;
}

void PitchNetAudioProcessor::restoreAraRegionProject(const juce::String &regionKey,
                                                     const void *data,
                                                     size_t sizeInBytes,
                                                     std::uint64_t archiveRevision) {
  ARA_DIAG("restoreProject key=" + regionKey + " bytes=" +
           juce::String((int)sizeInBytes) + " activeKey=" + activeRegionKey);
  if (regionKey.isEmpty() || data == nullptr || sizeInBytes == 0)
    return;

  auto installRestoredProject = [this, &regionKey, archiveRevision](
                                    std::unique_ptr<Project> project) {
    attachMacroParameters(*project);

    // Restored state is filed under the live key by the document controller, so
    // there is no archived-to-live migration left to do. What stood here
    // matched an incoming archived key against the active region's archived key
    // and moved the Project across; both keys are now the same family.
    //
    // The active region may still have started a fresh analysis before its
    // archive arrived, so that analysis is invalidated below to stop its
    // original notes overwriting the restored edits.
    const juce::String liveKey =
        regionKey == activeRegionKey ? activeRegionKey : juce::String();

    auto &archivedState = araRegions[regionKey];
    archivedState.project = std::move(project);
    archivedState.archiveRevision = archiveRevision;
    ++archivedState.revision;
    archivedState.ensureUndoManager()->clear();
    for (auto& entry : trackUndoManagers) entry.second->removeContext(regionKey);

    if (liveKey.isEmpty())
      return;

    regionCanvasAnalysisGeneration.fetch_add(1);
    if (regionCanvasController)
      regionCanvasController->requestCancelLoading();
    if (pendingRegionCanvasAnalysisKey == liveKey)
      pendingRegionCanvasAnalysisKey.clear();
    regionCanvasAnalysisPending.store(false);

    auto &liveState = araRegions[liveKey];
    auto *liveUndoManager = liveState.ensureUndoManager();
    liveUndoManager->clear();

    if (mainComponent == nullptr || liveKey != activeRegionKey)
      return;

    if (liveState.project != nullptr &&
        (liveState.project->getAudioData().waveform.getNumSamples() <= 0 ||
         liveState.project->getAudioData().originalWaveform.getNumSamples() <=
             0 ||
         liveState.project->getAudioData().melSpectrogram.empty())) {
      // Keep the restored analysis shell out of the editor until its immutable
      // source, source-derived mel, and rendered waveform have been rebuilt.
      // Otherwise an edit could synthesize without all required inputs.
      if (mainComponent->getProject() != nullptr) {
        auto displaced = mainComponent->exchangeProject(nullptr);
        juce::ignoreUnused(displaced);
      }
      bindAraUndoManager(liveUndoManager);
      canvasShowsActiveAraRegion = false;
      pendingRegionCanvasAnalysisKey.clear();
      regionCanvasAnalysisPending.store(false);
      mainComponent->setStatusMessage(TR("progress.analyzing"));
      mainComponent->showAnalysisProgress(0.0);

      if (araDocumentController != nullptr && activeModification != nullptr) {
        for (auto *region : activeModification->getPlaybackRegions<
                 juce::ARAPlaybackRegion>()) {
          if (region == nullptr || pitchnetRegionKey(*region) != liveKey)
            continue;
          pendingRegionCanvasAnalysisKey = liveKey;
          regionCanvasAnalysisPending.store(true);
          araDocumentController->setCurrentPlaybackRegion(region);
          araDocumentController->requestRegionCanvasAnalysis(region, this);
          break;
        }
      }
      return;
    }

    auto displaced =
        mainComponent->exchangeProject(std::move(liveState.project));
    juce::ignoreUnused(displaced);
    bindAraUndoManager(liveUndoManager);
    mainComponent->updateHostAudioTimelineOffset(0.0);
    pushTimelineDisplayOffset();
    if (auto *shown = mainComponent->getProject())
      stampActiveRegionSpan(*shown);
    mainComponent->bindRealtimeProcessor(realtimeProcessor);
    canvasShowsActiveAraRegion = true;
    mainComponent->hideAnalysisProgress();
    {
      const auto span = activeRegionSpanInModificationTime();
      mainComponent->focusTimelineRange(span.first, span.second);
    }
  };

  // Decoded with parameters of its own: a clip's archive can be older than the
  // key the session has now, and decoding writes into the project's object.
  auto project = std::make_unique<Project>();
  project->setMacroParameters(std::make_shared<MacroParameters>());
  if (ProjectSerializer::fromBinaryArchive(*project, data, sizeInBytes) &&
      projectHasRestorableAnalysisData(*project)) {
    installRestoredProject(std::move(project));
    return;
  }

  const juce::String json(juce::CharPointer_UTF8(static_cast<const char *>(data)),
                          sizeInBytes);
  const auto parsed = juce::JSON::parse(json);
  if (!parsed.isObject())
    return;

  project = std::make_unique<Project>();
  project->setMacroParameters(std::make_shared<MacroParameters>());
  if (ProjectSerializer::fromJson(*project, parsed) &&
      projectHasRestorableAnalysisData(*project))
    installRestoredProject(std::move(project));
}

void PitchNetAudioProcessor::restoreKeyWithoutProject(const juce::String &json) {
  if (json.isEmpty())
    return;
  // Another track's key, already loaded, is newer than an empty track's.
  int instances = 0;
  InstanceRegistry::get().visitOwners([&](void *) { ++instances; });
  if (macroParameters->projectKeyInitialized && instances > 1)
    return;
  Project keyOnly;
  if (ProjectSerializer::fromJson(keyOnly, juce::JSON::parse(json)) && keyOnly.getMacroParameters())
    *macroParameters = *keyOnly.getMacroParameters();
}

void PitchNetAudioProcessor::attachMacroParameters(Project &project) {
  // The first key of a session comes with its A4, custom scale and changes.
  if (const auto own = project.getMacroParameters();
      own != macroParameters && !macroParameters->projectKeyInitialized && own->projectKeyInitialized)
    *macroParameters = *own;
  project.setMacroParameters(macroParameters);
}

void PitchNetAudioProcessor::adoptMacroParameters(Project &project) {
  if (const auto restored = project.getMacroParameters())
    *macroParameters = *restored;
  project.setMacroParameters(macroParameters);
}

void PitchNetAudioProcessor::setAraDocumentController(
    PitchNetDocumentController *dc) {
  if (araDocumentController != nullptr && araDocumentController != dc)
  {
    araDocumentController->releaseOwningProcessor(this);
    araDocumentController->unbindProcessor(this);
  }

  araDocumentController = dc;
  if (dc) {
    dc->setOwningProcessor(this);
    dc->setRealtimeProcessor(&realtimeProcessor);
    if (araAnalysisProjectSnapshot)
      dc->setDocumentProjectSnapshot(*araAnalysisProjectSnapshot, false);
  }
}

void PitchNetAudioProcessor::publishPersistentProjectSnapshot(
    const Project &project, std::uint64_t stagedRevision) {
  if (araDocumentController) {
    if (&project == araAnalysisProjectSnapshot.get() || !canvasShowsActiveAraRegion)
      publishArchiveSnapshot(araAnalysisProjectSnapshot ? araAnalysisProjectSnapshot
                                                       : std::make_shared<Project>(project));
    else
      publishArchiveSnapshot(std::make_shared<Project>(project));
    araDocumentController->setDocumentProjectSnapshot(project);
  } else {
    publishArchiveSnapshot(araAnalysisProjectSnapshot ? araAnalysisProjectSnapshot
                                                     : std::make_shared<Project>(project));
    InstanceRegistry::get().publish(instanceRegistryId, project, araAnalysisProjectSnapshot, stagedRevision);
  }
}

void PitchNetAudioProcessor::ensureHeadlessAraBinding() {
  // Establish the document-controller binding (not only when the editor opens)
  // so loading a saved project with the UI closed still wires the playback
  // renderer to the realtime processor and can restore project state.
  if (auto *pr = getPlaybackRenderer<PitchNetPlaybackRenderer>()) {
    if (auto *dc = pr->getDocController()) {
      setAraDocumentController(dc);

      // Own the persistence callbacks at the processor (capturing the
      // processor, which outlives the editor) so an ARA archive can be restored
      // headlessly. If restore data arrived earlier, the controller applies it
      // synchronously here.
      dc->setPersistenceCallbacks(
          [this](juce::MemoryBlock &destData) {
            return serializePersistentProjectState(destData, true);
          },
          [this](const void *data, size_t sizeInBytes) {
            return restorePersistentProjectState(data, sizeInBytes);
          });
    }
  }

  // Build the headless playback buffer. Called from prepareToPlay too, so the
  // realtime processor's sample rate is already the host rate and invalidate()
  // resamples the snapshot correctly (otherwise playback walks off a wrong-rate
  // buffer and falls back to the buzzing raw-source path).
  bindRealtimeProcessorHeadless();
}

void PitchNetAudioProcessor::didBindToARA() noexcept {
  juce::AudioProcessorARAExtension::didBindToARA();
  ensureHeadlessAraBinding();
}

PitchNetAudioProcessor::~PitchNetAudioProcessor() {
  stopCaptureDelivery();
  pitchNetEditorsForgetProcessor(this);
  InstanceRegistry::get().remove(instanceRegistryId);
  UnisonCoordinator::release();
  KeyReceiver::release();
  // Cancel every backend before member destruction starts joining workers.
  for (auto& entry : modificationRenders)
    if (entry.second.controller) entry.second.controller->requestShutdown();
  modificationRenders.clear();
  if (araAnalysisController)
    araAnalysisController->requestShutdown();
  if (araIncrementalAnalysisController)
    araIncrementalAnalysisController->requestShutdown();
  if (regionCanvasController)
    regionCanvasController->requestShutdown();

  cancelPendingUpdate();
  // The document controller can outlive this processor while the host releases
  // ARA objects. Drop only the binding that belongs to this processor so later
  // callbacks cannot use stale raw pointers or processor-capturing lambdas.
  if (araDocumentController) {
    araDocumentController->releaseEditorProcessor(this);
    araDocumentController->releaseOwningProcessor(this);
    araDocumentController->unbindProcessor(this);
  }
}
#else
void PitchNetAudioProcessor::publishPersistentProjectSnapshot(
    const Project &project, std::uint64_t stagedRevision) {
  publishArchiveSnapshot(araAnalysisProjectSnapshot ? araAnalysisProjectSnapshot
                                                   : std::make_shared<Project>(project));
  InstanceRegistry::get().publish(instanceRegistryId, project, araAnalysisProjectSnapshot, stagedRevision);
}

PitchNetAudioProcessor::~PitchNetAudioProcessor() {
  stopCaptureDelivery();
  pitchNetEditorsForgetProcessor(this);
  InstanceRegistry::get().remove(instanceRegistryId);
  UnisonCoordinator::release();
  KeyReceiver::release();
  for (auto& entry : modificationRenders)
    if (entry.second.controller) entry.second.controller->requestShutdown();
  modificationRenders.clear();
  if (araAnalysisController)
    araAnalysisController->requestShutdown();
  if (araIncrementalAnalysisController)
    araIncrementalAnalysisController->requestShutdown();
  if (regionCanvasController)
    regionCanvasController->requestShutdown();
  cancelPendingUpdate();
}
#endif
