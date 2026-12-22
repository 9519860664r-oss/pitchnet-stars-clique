#pragma once

#include "../JuceHeader.h"

struct AnalysisLimits {
  int hostJobs;
  int fcpeWindowSeconds;

  static constexpr AnalysisLimits forHardware(int memoryMiB, int logicalCpus) {
    if (memoryMiB < 12 * 1024 || logicalCpus <= 4)
      return {1, 8};
    if (memoryMiB >= 28 * 1024 && logicalCpus >= 12)
      return {3, 18};
    return {2, 12};
  }

  static const AnalysisLimits &system() {
    static const auto limits =
        forHardware(juce::SystemStats::getMemorySizeInMegabytes(),
                    juce::SystemStats::getNumCpus());
    return limits;
  }
};
