#pragma once

#include "../JuceHeader.h"
#include "../KeyLink/KeyLink.h"
#include "../Models/Project.h"

/**
 * Takes the key that PitchNet Key sends and makes it the key of every
 * PitchNet in this process, whether or not a window is open. One for the
 * whole plug-in, alive while at least one instance is.
 */
class KeyReceiver final : private juce::Timer
{
public:
  /** Called by each processor when it is created / destroyed. */
  static void retain();
  /** Drops the key of a session that has ended. The plug-in DLL usually stays
      loaded, and the next song must not start with the last one's key. */
  static void startFresh();
  static void release();

  /** Bumps each time a key arrives, so open windows can follow it. */
  static int revision();

  /** Writes `message` into the shared key, A4 and custom scale. */
  static void apply(const KeyLink::Message &message, MacroParameters &shared);

private:
  KeyReceiver() { startTimer(200); }
  void timerCallback() override;

  KeyLink::Channel channel;
};
