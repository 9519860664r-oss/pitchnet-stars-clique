#pragma once

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Utils/TimingAligner.h"

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace UnisonDetail
{
// Drawing pitch changes neither track's acoustic fingerprints. Keep just the
// last alignment, comparing the actual inputs so retiming, new recordings
// and changes to the controls always take effect. Pitch itself is never cached.
class Alignment
{
public:
  const std::vector<double> &offsets(TimingAligner::Features dub, TimingAligner::Features guide,
                                     std::vector<std::pair<int, int>> phrases,
                                     const TimingAligner::Options &options)
  {
    if (dub.empty() || guide.empty())
    {
      *this = {};
      return shifts;
    }
    if (dub.frames == lastDub.frames && guide.frames == lastGuide.frames &&
        options.strength == lastOptions.strength &&
        options.toleranceFrames == lastOptions.toleranceFrames &&
        options.maxShiftFrames == lastOptions.maxShiftFrames &&
        options.flexibility == lastOptions.flexibility &&
        phrases == lastPhrases && dub.data == lastDub.data && guide.data == lastGuide.data)
      return shifts;

    shifts = TimingAligner::offsets(dub, guide, phrases, options);
    lastDub = std::move(dub);
    lastGuide = std::move(guide);
    lastPhrases = std::move(phrases);
    lastOptions = options;
    return shifts;
  }

private:
  TimingAligner::Features lastDub, lastGuide;
  std::vector<std::pair<int, int>> lastPhrases;
  TimingAligner::Options lastOptions;
  std::vector<double> shifts;
};

struct FollowState
{
  juce::String signature;
  Alignment timing, pitch;
};
} // namespace UnisonDetail

/**
 * Doubles in unison: while a group's Unison switch is on, every double's
 * notes that double a lead note follow it (by the group's strength); notes
 * of its own (ad-libs, harmonies) are left alone. Switching it off, or taking
 * a track out of the group, puts every note back on its own pitch.
 *
 * One coordinator per process, alive while any PitchNet instance is. It
 * watches the instance registry on the message thread, so doubles follow the
 * lead even when their windows are closed.
 */
class UnisonCoordinator final : private juce::Timer, private juce::ChangeListener
{
public:
  /** Called by each processor when it is created / destroyed. */
  static void retain();
  static void release();

  /** Look again now (after a switch, strength or group change). */
  static void poke();

  /** Holds a double's staged edit until it has followed the latest lead. */
  static bool deferRenderForDouble(std::uint64_t trackId);

  /** Timing, then Unison, on one double against its lead (laid out in the
      double's frames). True when a note moved. ARA hosts call this for each
      clip of a double, since their clips are not separate instances. */
  static bool applyToDouble(Project &project, const Project *lead, bool unisonOn,
                            float unisonStrength, bool timingOn, float timingStrength);

private:
  UnisonCoordinator();
  ~UnisonCoordinator() override;
  void timerCallback() override;
  void changeListenerCallback(juce::ChangeBroadcaster *) override;
  void update();

  // One low-rate maintenance timer for the entire plug-in. Keep this
  // independent of the lead-follow debounce and its short processing ticks.
  struct CacheCleanup final : juce::Timer
  {
    void timerCallback() override;
  } cleanup;

  struct AlignmentJob {
    std::weak_ptr<const Project> playback, guide;
  };
  bool prepareAlignment(std::uint64_t id, const std::shared_ptr<const Project> &playback,
                        const std::shared_ptr<const Project> &guide);
  std::map<std::uint64_t, std::weak_ptr<AlignmentJob>> preparingAlignment;
  std::shared_ptr<juce::ThreadPool> alignmentWorkers;

  std::map<std::uint64_t, UnisonDetail::FollowState> applied;
  std::set<std::uint64_t> pendingRenders;
  bool passRunning = false; // doubles still being brought up to date, one per tick
};
