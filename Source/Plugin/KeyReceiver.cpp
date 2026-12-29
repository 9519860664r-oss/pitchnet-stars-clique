#include "KeyReceiver.h"

#include "../Utils/ScaleNames.h"
#include "InstanceRegistry.h"
#include "PluginProcessor.h"

namespace {
std::unique_ptr<KeyReceiver> &instance() {
  static std::unique_ptr<KeyReceiver> receiver;
  return receiver;
}
int users = 0;
bool sessionEnded = false;
int arrivals = 0;
} // namespace

void KeyReceiver::startFresh() {
  if (users == 0 && std::exchange(sessionEnded, false))
    *sharedMacroParameters() = MacroParameters();
}

void KeyReceiver::retain() {
  startFresh();
  if (users++ == 0)
    instance().reset(new KeyReceiver());
}

void KeyReceiver::release() {
  if (--users <= 0) {
    users = 0;
    instance().reset();
    // The processor is still shutting its workers down, so the key itself is
    // cleared when the next session starts.
    sessionEnded = true;
  }
}

int KeyReceiver::revision() { return arrivals; }

void KeyReceiver::apply(const KeyLink::Message &message, MacroParameters &shared) {
  const auto mode = static_cast<ScaleMode>(message.mode);
  if (mode < ScaleMode::Major || mode > ScaleMode::WholeTone)
    return;
  shared.projectKeyRoot = juce::jlimit(0, 11, message.root);
  shared.projectKeyMode = mode;
  shared.projectKeyInitialized = true;
  // The whole track in this key, or a change at each of the times sent.
  shared.keyMarkers.clear();
  for (const auto &change : message.changes) {
    const auto to = static_cast<ScaleMode>(change.mode);
    if (std::isfinite(change.seconds) && to >= ScaleMode::Major && to <= ScaleMode::WholeTone)
      shared.keyMarkers.push_back({std::max(0.0, change.seconds), juce::jlimit(0, 11, change.root), to});
  }
  std::sort(shared.keyMarkers.begin(), shared.keyMarkers.end(),
            [](const KeyMarker &a, const KeyMarker &b) { return a.seconds < b.seconds; });
  if (message.referenceHz > 0)
    shared.pitchReferenceHz = juce::jlimit(400, 480, message.referenceHz);
  if (message.hasNoteCents && message.notesUsed != 0) {
    // Notes with their own tuning: the same key as a custom scale.
    CustomScale scale;
    scale.name = ScaleNames::keyName(shared.projectKeyRoot, mode) + " +ct";
    for (size_t i = 0; i < 12; ++i) {
      scale.used[i] = (message.notesUsed >> i & 1) != 0;
      scale.cents[i] = juce::jlimit(-50.0f, 50.0f, message.cents[i]);
    }
    shared.customScale = scale;
    shared.projectKeyMode = ScaleMode::Custom;
  }
}

void KeyReceiver::timerCallback() {
  int tracks = 0;
  InstanceRegistry::get().visitOwners([&](void *) { ++tracks; });
  KeyLink::Message message;
  if (!channel.receive(tracks, message))
    return;
  apply(message, *sharedMacroParameters());
  ++arrivals;
  // Saved with the host project even when no window is open.
  InstanceRegistry::get().visitOwners([](void *owner) {
    static_cast<PitchNetAudioProcessor *>(owner)->refreshPersistentMacroMetadata();
  });
  channel.confirm();
}
