// Windows plug-in lifecycle tests. No editor, host audio device or user
// project is needed. Optionally pass a lead PNAR and a double PNAR to
// exercise a complete cold restore and linked preparation on a real take.
#include "../Source/Plugin/PluginProcessor.h"
#include "../Source/Plugin/InstanceRegistry.h"
#include "../Source/Plugin/UnisonCoordinator.h"
#include "../Source/Plugin/KeyReceiver.h"
#include "../Source/Utils/ScaleUtils.h"
#include "TestAssert.h"
#include <chrono>
#include <cstring>
#include <thread>
#if JUCE_WINDOWS
 #include <windows.h>
 #include <psapi.h>
#endif

namespace {
using Clock = std::chrono::steady_clock;
using Block = juce::MemoryBlock;
using Mode = ProjectSerializer::BinaryArchiveMode;

double elapsed(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

Project take() {
  Project p;
  p.setMacroParameters(std::make_shared<MacroParameters>());
  auto &a = p.getAudioData();
  a.waveform.setSize(2, 16384);
  a.waveform.clear();
  a.originalWaveform.makeCopyOf(a.waveform);
  a.waveform.setSample(1, 4096, 0.375f);
  a.f0.assign(33, 220.0f);
  a.basePitch.assign(33, 57.0f);
  a.deltaPitch.assign(33, 0.0f);
  a.voicedMask.assign(33, true);
  p.addNote(Note(1, 28, 57));
  p.clearAllDirty();
  return p;
}

Block state(const Block &payload, const juce::String &parameters = "<PitchNetParameters/>",
            const Project *pending = nullptr) {
  juce::MemoryOutputStream out;
  out.writeInt(0x504e5053);
  out.writeInt(1);
  out.writeInt64(static_cast<juce::int64>(parameters.getNumBytesAsUTF8()));
  out.write(parameters.toRawUTF8(), parameters.getNumBytesAsUTF8());
  out.writeInt64(static_cast<juce::int64>(payload.getSize()));
  out.write(payload.getData(), payload.getSize());
  if (pending)
    CHECK(PendingRenderArchive::write(out, *pending));
  return out.getMemoryBlock();
}

Block bytes(const juce::String &s) {
  return {s.toRawUTF8(), s.getNumBytesAsUTF8()};
}

void load(PitchNetAudioProcessor &p, const Block &blob) {
  p.setStateInformation(blob.getData(), static_cast<int>(blob.getSize()));
}

void verifyEnvelope() {
  PitchNetAudioProcessor p;
  p.prepareToPlay(48000, 512);
  auto original = take();
  Block raw;
  CHECK(ProjectSerializer::toBinaryArchive(original, raw, Mode::selfContained));
  load(p, state(raw));
  auto active = p.getHeadlessProjectSnapshot();
  CHECK(active && active->getAudioData().deferredMel);
  CHECK(active->getAudioData().waveform.getSample(1, 4096) == 0.375f);
  Block saved, repeated;
  p.getStateInformation(saved);
  p.getStateInformation(repeated);
  CHECK(saved == repeated && saved.getSize() < raw.getSize());
  const auto badXml = state(raw, "<unrelated/>");
  auto truncated = saved;
  truncated.setSize(truncated.getSize() - 1);
  for (const auto &bad : {badXml, truncated, state(bytes("{")),
                          bytes(R"({"pluginStateVersion":1,"projectState":3})"),
                          bytes(R"({"pluginStateVersion":1,"parametersXml":"<NotPitchNet/>"})")}) {
    load(p, bad);
    CHECK(active == p.getHeadlessProjectSnapshot());
    p.getStateInformation(repeated);
    CHECK(saved == repeated);
  }
  auto json = juce::JSON::toString(ProjectSerializer::toJson(original), false);
  load(p, bytes(json));
  CHECK(p.getHeadlessProjectSnapshot() && p.getHeadlessProjectSnapshot() != active);
  load(p, saved);
  CHECK(p.getHeadlessProjectSnapshot()->getAudioData().waveform.getSample(1, 4096) == 0.375f);

  // A host can save again immediately, before the asynchronous render starts.
  original.setF0DirtyRange(3, 14);
  original.getNotes().front().markDirty();
  load(p, state(raw, "<PitchNetParameters/>", &original));
  p.getStateInformation(saved);
  juce::MemoryInputStream in(saved, false);
  CHECK(in.readInt() == 0x504e5053 && in.readInt() == 1);
  const auto xmlSize = in.readInt64();
  CHECK(in.setPosition(in.getPosition() + xmlSize));
  const auto length = in.readInt64();
  CHECK(in.setPosition(in.getPosition() + length));
  CHECK(PendingRenderArchive::restore(static_cast<const char *>(saved.getData()) + in.getPosition(),
                                      static_cast<size_t>(in.getNumBytesRemaining()), original));
  CHECK(original.getF0DirtyRange() == std::make_pair(3, 14));
  CHECK(original.getNotes().front().isDirty());
  load(p, state(raw)); // supersede the queued render before dispatch
  p.releaseResources();
}

double privateMiB() {
#if JUCE_WINDOWS
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  CHECK(GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters)));
  return static_cast<double>(counters.PrivateUsage) / 1048576.0;
#else
  return 0.0;
#endif
}

// A controlled single-block change isolates history cost from inference.
// The frozen take stays unchanged. Seven recent renders and the original
// are cached. Older edits must miss rather than returning a different edit.
void checkUndo(const std::shared_ptr<const Project> &source) {
  const auto &a = source->getAudioData();
  CHECK(!a.deltaPitch.empty() && a.deltaPitch.size() == a.basePitch.size());
  const auto index = a.deltaPitch.size() / 2;
  const int pos = a.waveform.getNumSamples() / 2;
  const float pitch = a.deltaPitch[index];
  const float sample = a.waveform.getSample(0, pos);
  constexpr auto engine = SynthesisEngineType::Vocoder;
  RenderedPitchHistory history;
  const auto initial = privateMiB();
  history.remember(source, engine);
  auto peak = privateMiB();
  const auto start = Clock::now();
  for (int i = 1; i <= 16; ++i) {
    auto changed = std::make_shared<Project>(*source);
    auto &x = changed->getAudioData();
    ProjectSerializer::restoreMel(x);
    x.deltaPitch[index] = pitch + float(i) / 64.f;
    x.waveform.setSample(0, pos, float(i) / 32.f);
    history.remember(changed, engine);
    peak = std::max(peak, privateMiB());
  }
  const auto retained = privateMiB();
  auto current = *source;
  auto &x = current.getAudioData();
  ProjectSerializer::restoreMel(x);
  const auto undoStart = Clock::now();
  for (int i = 16; i >= 0; --i) {
    x.deltaPitch[index] = pitch + float(i) / 64.f;
    x.waveform.clear();
    if (i > 0 && i < 10) {
      CHECK(!history.restore(current, engine));
      continue;
    }
    CHECK(history.restore(current, engine));
    CHECK(x.waveform.getSample(0, pos) == (i ? float(i) / 32.f : sample));
  }
  for (int c = 0; c < x.waveform.getNumChannels(); ++c)
    CHECK(std::memcmp(x.waveform.getReadPointer(c), a.waveform.getReadPointer(c),
                      size_t(x.waveform.getNumSamples()) * sizeof(float)) == 0);
  std::printf("Undo 16 blocks + source: private MiB before %.2f max observed %.2f "
              "after edits %.2f, restore %.2f ms total %.2f ms\n",
              initial, peak, retained, elapsed(undoStart), elapsed(start));
}

void checkLinked(const Block &a, const Block &b) {
  PitchNetAudioProcessor lead, dub;
  lead.prepareToPlay(48000, 512);
  dub.prepareToPlay(48000, 512);
  const auto start = Clock::now();
  load(lead, state(a));
  load(dub, state(b));
  const auto coldMs = elapsed(start);
  const auto before = dub.getHeadlessProjectSnapshot();
  CHECK(lead.needsHeadlessBackend() && dub.needsHeadlessBackend());
  CHECK(before && before->getAudioData().deferredMel);
  CHECK(lead.getHeadlessProjectSnapshot()->getAudioData().deferredMel);
  lead.setDoubleGroup("qa", InstanceRegistry::Lead);
  dub.setDoubleGroup("qa", InstanceRegistry::Double);
  lead.setUnison(true, 1.f);
  UnisonCoordinator::poke();
  // Restart a restore while a feature job is queued. A stale job must
  // never write into the current take or hold up its replacement.
  load(dub, state(b, R"(<PitchNetParameters doubleGroup="qa" doubleRole="2"/>)"));
  dub.setDoubleGroup("qa", InstanceRegistry::Double);
  CHECK(before != dub.getHeadlessProjectSnapshot());
  const auto deadline = Clock::now() + std::chrono::seconds(30);
  for (;;) {
    auto entries = InstanceRegistry::get().list();
    CHECK(entries.size() == 2);
    if (entries[0].notes && entries[1].notes &&
        !entries[0].notes->getAudioData().alignFeatures.empty() &&
        !entries[1].notes->getAudioData().alignFeatures.empty())
      break;
    CHECK(Clock::now() < deadline);
    UnisonCoordinator::poke();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(dub.getHeadlessProject() && !dub.getMainComponent());
  auto source = dub.getHeadlessProjectSnapshot();
  const auto warmed = Clock::now();
  dub.prepareEditorAnalysis();
  const auto &mel = ProjectSerializer::sourceMel(source->getAudioData());
  const auto warmMs = elapsed(warmed);
  CHECK(!mel.empty() && source->getAudioData().melSpectrogram.empty());
  double first = 0.0;
  for (int pass = 0; pass < 2; ++pass) {
    bool called = false;
    const auto begin = Clock::now();
    dub.editAndRenderHeadless([&](Project &project) {
      called = true;
      const auto &data = project.getAudioData();
      CHECK(!data.deferredMel && data.melSpectrogram == mel);
      return false; // no DSP or model changes for an unchanged take
    });
    CHECK(called);
    if (pass == 0)
      first = elapsed(begin);
    else
      std::printf("two-track restore %.2f ms, source preparation %.2f ms, "
                  "first writable visit %.2f ms, repeat %.2f ms\n", coldMs, warmMs, first, elapsed(begin));
  }
  CHECK(source == dub.getHeadlessProjectSnapshot());
  CHECK(!dub.needsHeadlessBackend());
  checkUndo(source);
  dub.releaseResources();
  lead.releaseResources();
}
} // namespace

// PitchNet Key's message reaches every PitchNet of this process.
void checkKeyLink() {
  const auto waitFor = [](auto &&done) {
    for (int i = 0; i < 60 && !done(); ++i)
      juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    return done();
  };
  KeyLink::Channel key;
  KeyLink::Message m;
  const auto shared = sharedMacroParameters();
  {
    PitchNetAudioProcessor one, two;
    CHECK(waitFor([&] { return key.status().tracks == 2; }));
    shared->pitchReferenceHz = 442;
    m.root = 8, m.mode = static_cast<int>(ScaleMode::Minor);
    CHECK(key.send(m));
    CHECK(waitFor([&] { return key.status().applied; }));
    CHECK(shared->projectKeyRoot == 8 && shared->projectKeyMode == ScaleMode::Minor);
    CHECK(shared->projectKeyInitialized);
    CHECK(shared->pitchReferenceHz == 442); // sent without the tuning
    m.referenceHz = 450, m.hasNoteCents = true, m.notesUsed = 0b110101011010, m.cents[4] = -12.0f;
    CHECK(key.send(m));
    CHECK(waitFor([&] { return key.status().applied; }));
    CHECK(shared->pitchReferenceHz == 450);
    CHECK(shared->projectKeyRoot == 8 && shared->projectKeyMode == ScaleMode::Custom);
    for (size_t n = 0; n < 12; ++n) {
      CHECK(shared->customScale.used[n] == ((m.notesUsed >> n & 1) != 0));
      CHECK(shared->customScale.cents[n] == m.cents[n]);
    }
    // The DAW project keeps it even though no window was ever open.
    Block saved;
    one.getStateInformation(saved);
    shared->pitchReferenceHz = 440, shared->projectKeyMode = ScaleMode::Major;
    shared->projectKeyRoot = 0, shared->customScale = {};
    PitchNetAudioProcessor restored;
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    CHECK(shared->projectKeyMode == ScaleMode::Major); // another track is loaded: its key stays
    shared->projectKeyInitialized = false;
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    CHECK(shared->projectKeyRoot == 8 && shared->projectKeyMode == ScaleMode::Custom);
    CHECK(shared->pitchReferenceHz == 450 && shared->customScale.cents[4] == -12.0f);
    CHECK(shared->customScale.used[1] && !shared->customScale.used[0]);
    // Several keys: a change at each time, in order, saved with the DAW project.
    KeyLink::Message song;
    song.root = 2, song.mode = 2;
    song.changes = {{72.0, 3, 2}, {32.0, 5, 1}, {90.0, 1, 77}};
    KeyReceiver::apply(song, *shared);
    CHECK(shared->projectKeyRoot == 2 && shared->keyMarkers.size() == 2);
    CHECK(shared->keyMarkers[0].seconds == 32.0 && shared->keyMarkers[0].root == 5 && shared->keyMarkers[0].mode == ScaleMode::Major);
    CHECK(shared->keyMarkers[1].seconds == 72.0 && shared->keyMarkers[1].root == 3);
    one.refreshPersistentMacroMetadata();
    one.getStateInformation(saved);
    *shared = MacroParameters();
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    CHECK(shared->keyMarkers.size() == 2 && shared->keyMarkers[1].root == 3 && shared->projectKeyRoot == 2);
    song.changes.clear(); // one key: the old changes go
    KeyReceiver::apply(song, *shared);
    CHECK(shared->keyMarkers.empty());
    KeyReceiver::apply(m, *shared);
    m.mode = 77; // nonsense changes nothing
    KeyReceiver::apply(m, *shared);
    std::printf("key after reload: root %d mode %d A4 %d, E %.1f ct\n", shared->projectKeyRoot,
                static_cast<int>(shared->projectKeyMode), static_cast<int>(shared->pitchReferenceHz),
                static_cast<double>(shared->customScale.cents[4]));
    CHECK(shared->projectKeyMode != static_cast<ScaleMode>(77));
  }
  CHECK(key.status().tracks == 0);
  *shared = MacroParameters();
}

int main(int argc, char **argv) {
  juce::ScopedJuceInitialiser_GUI juce;
  verifyEnvelope();
  checkKeyLink();
  Block a, b;
  if (argc == 3) {
    CHECK(juce::File(argv[1]).loadFileAsData(a));
    CHECK(juce::File(argv[2]).loadFileAsData(b));
  } else {
    CHECK(argc == 1);
    CHECK(ProjectSerializer::toBinaryArchive(take(), a, Mode::selfContained));
    CHECK(ProjectSerializer::toBinaryArchive(take(), b, Mode::compactSelfContained));
  }
  checkLinked(a, b);
  CHECK(InstanceRegistry::get().list().empty());
  std::printf("ProcessorMemoryTests passed\n");
  return 0;
}
