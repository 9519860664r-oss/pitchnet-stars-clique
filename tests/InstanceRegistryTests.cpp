// InstanceRegistry: the in-process list of PitchNet instances that the track
// list shows in hosts without ARA.

#include "../Source/Plugin/InstanceRegistry.h"
#include "../Source/Plugin/UnisonCoordinator.h"
#include "../Source/Utils/Constants.h"
#include "TestAssert.h"

#include <cstdio>

static void checkAlignmentReuse() {
  // The same syllable arrives six frames later on the double.
  const auto features = [](int delay) {
    TimingAligner::Features result{100, std::vector<float>(100 * TimingAligner::kDims)};
    for (int i = 0; i < result.frames; ++i)
      result.data[size_t(i) * TimingAligner::kDims] = float(i - delay);
    return result;
  };
  UnisonDetail::Alignment alignment;
  auto dub = features(6);
  auto guide = features(0);
  TimingAligner::Options options;
  options.toleranceFrames = 0;
  std::vector<std::pair<int, int>> phrases{{20, 80}};
  const auto compare = [&] {
    const auto &shift = alignment.offsets(dub, guide, phrases, options);
    CHECK(shift == TimingAligner::offsets(dub, guide, phrases, options));
    return shift[50];
  };
  CHECK(compare() < -5.0);
  const auto *before = alignment.offsets(dub, guide, phrases, options).data();
  CHECK(alignment.offsets(dub, guide, phrases, options).data() == before);

  // Each change independently invalidates the old timing path, even when
  // frame counts and instance ids are unchanged.
  dub = features(3);
  CHECK(compare() < -2.0);
  guide = features(6);
  CHECK(compare() > 2.0);
  options.strength = 0.5;
  CHECK(compare() < 2.0);
  options.toleranceFrames = 4;
  CHECK(compare() == 0.0);
  options.toleranceFrames = 0;
  CHECK(compare() > 1.0);
  phrases = {{60, 80}};
  CHECK(compare() == 0.0);
  CHECK(alignment.offsets(dub, {}, phrases, options).empty());
  CHECK(alignment.offsets({}, guide, phrases, options).empty());
}

int main() {
  juce::ScopedJuceInitialiser_GUI juceInit;
  checkAlignmentReuse();
  auto &registry = InstanceRegistry::get();
  int ownerA = 0, ownerB = 0;

  const auto a = registry.add(&ownerA);
  const auto b = registry.add(&ownerB);
  CHECK(a != b);
  auto list = registry.list();
  CHECK(list.size() == 2 && list[0].id == a && list[1].id == b);
  CHECK(registry.ownerOf(b) == &ownerB);

  // Names: the host's, else "PitchNet <n>" by load order.
  CHECK(InstanceRegistry::displayName(list[1], 1) == "PitchNet 2");
  registry.setTrackInfo(b, "  Backs L  ", juce::Colours::red, true);
  list = registry.list();
  CHECK(InstanceRegistry::displayName(list[1], 1) == "Backs L");
  CHECK(list[1].hasColour && list[1].colour == juce::Colours::red);

  // Keys round-trip; foreign keys (ARA track keys) map to no instance.
  CHECK(InstanceRegistry::idFromKey(InstanceRegistry::keyFor(b)) == b);
  CHECK(InstanceRegistry::idFromKey("seq:123") == 0);

  // A published snapshot is light: notes and curves, no mel or original.
  Project project;
  project.addNote(Note(0, 10, 60.0f));
  auto &audio = project.getAudioData();
  audio.sampleRate = SAMPLE_RATE;
  audio.waveform.setSize(1, 100);
  audio.originalWaveform.setSize(1, 100);
  audio.melSpectrogram.assign(5, std::vector<float>(NUM_MELS, 0.0f));
  audio.f0.assign(5, 100.0f);
  registry.publish(a, project);
  list = registry.list();
  CHECK(list[0].snapshot != nullptr && list[0].revision == 1);
  CHECK(list[0].snapshot->getNotes().size() == 1);
  CHECK(list[0].snapshot->getAudioData().f0.size() == 5);
  CHECK(list[0].snapshot->getAudioData().waveform.getNumSamples() == 100);
  CHECK(list[0].snapshot->getAudioData().originalWaveform.getNumSamples() == 0);
  CHECK(list[0].snapshot->getAudioData().melSpectrogram.empty());
  registry.publish(a, project);
  CHECK(registry.list()[0].revision == 2);

  auto playback = std::make_shared<Project>(project);
  registry.publish(a, *playback, playback);
  list = registry.list();
  CHECK(list[0].snapshot == playback);
  CHECK(list[0].notes->getAudioData().waveform.getNumSamples() == 0);
  CHECK(!list[0].notes->getAudioData().alignFeatures.empty());
  playback.reset();
  CHECK(list[0].snapshot->getAudioData().waveform.getNumSamples() == 100);

  const auto staged = registry.publishNotes(a, project);
  auto guide = registry.list()[0].notes;
  const auto audioRevision = registry.list()[0].revision;
  auto rendered = std::make_shared<Project>(project);
  registry.publish(a, *rendered, rendered, staged);
  list = registry.list();
  CHECK(list[0].notes == guide && list[0].notesRevision == staged);
  CHECK(list[0].snapshot == rendered && list[0].revision == audioRevision + 1);
  // A delayed completion from the first Draw must not roll back the second,
  // while it is still pending or after its own audio has been published.
  project.getNotes()[0].setMidiNoteFromPitchCorrection(62.0f);
  const auto latest = registry.publishNotes(a, project);
  CHECK(latest == staged + 1);
  const auto latestGuide = registry.list()[0].notes;
  CHECK(latestGuide->getNotes()[0].getMidiNote() == 62.0f);
  auto late = std::make_shared<Project>(*rendered);
  registry.publish(a, *late, late, staged);
  list = registry.list();
  CHECK(list[0].notes == latestGuide && list[0].notesRevision == latest);
  CHECK(list[0].snapshot == rendered && list[0].revision == audioRevision + 1);
  auto current = std::make_shared<Project>(project);
  registry.publish(a, *current, current, latest);
  registry.publish(a, *late, late, staged);
  registry.publish(a, *late, {}, staged);
  list = registry.list();
  CHECK(list[0].notes == latestGuide && list[0].notesRevision == latest);
  CHECK(list[0].snapshot == current && list[0].revision == audioRevision + 2);

  // Loading a fresh project has no staged revision and replaces both.
  registry.publish(a, *rendered, rendered);
  list = registry.list();
  CHECK(list[0].notes != latestGuide && list[0].notesRevision == latest + 1);
  CHECK(list[0].snapshot == rendered && list[0].revision == audioRevision + 3);
  CHECK(list[0].notes->getNotes()[0].getMidiNote() == 60.0f);

  // Alignment may finish after a take or just its staged notes changed.
  // Preparing a guide never advances the revision that authorizes a render.
  auto cold = std::make_shared<Project>(project);
  cold->getAudioData().melSpectrogram.clear();
  registry.publish(a, *cold, cold);
  const auto coldGuide = registry.list()[0].notes;
  CHECK(!registry.publishAlignment(a, rendered, coldGuide, {1.0f}));
  CHECK(!registry.publishAlignment(a, cold, latestGuide, {1.0f}));
  const auto ticket = registry.publishNotes(a, *cold);
  CHECK(!registry.publishAlignment(a, cold, coldGuide, {1.0f}));
  auto stagedGuide = registry.list()[0].notes;
  CHECK(registry.publishAlignment(a, cold, stagedGuide, {1.0f}));
  CHECK(!registry.publishAlignment(a, cold, stagedGuide, {2.0f}));
  CHECK(registry.list()[0].notesRevision == ticket);
  CHECK(registry.list()[0].notes->getAudioData().alignFeatures == std::vector<float>{1.0f});
  registry.publish(a, *rendered, rendered, ticket);
  list = registry.list();
  CHECK(list[0].snapshot == rendered && list[0].notesRevision == ticket);
  CHECK(list[0].notes->getAudioData().alignFeatures == std::vector<float>{1.0f});
  CHECK(!registry.publishAlignment(a, cold, list[0].notes, {2.0f}));

  // Removal; operations on a removed id are harmless.
  registry.remove(a);
  CHECK(!registry.publishAlignment(a, rendered, list[0].notes, {2.0f}));
  CHECK(registry.list().size() == 1 && registry.ownerOf(a) == nullptr);
  registry.publish(a, project);
  registry.setTrackInfo(a, "gone", {}, false);
  CHECK(registry.list().size() == 1);
  registry.remove(b);
  CHECK(registry.list().empty());

  std::printf("InstanceRegistryTests passed\n");
  return 0;
}
