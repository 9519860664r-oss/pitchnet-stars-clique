#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace localPitchMask {

// The edited f0 cache cannot stand in for the original analysis here. A
// missing or invalid reference must never make a real correction disappear.
inline std::vector<bool> neutralFrames(const std::vector<float> &denseF0,
                                       int startFrame,
                                       const std::vector<float> &target,
                                       const std::vector<float> &formants,
                                       const std::vector<bool> &retimed) {
  if (startFrame < 0 || target.size() != retimed.size() ||
      target.size() != formants.size() ||
      static_cast<size_t>(startFrame) + target.size() > denseF0.size())
    return {};

  std::vector<bool> neutral(target.size(), false);
  for (size_t i = 0; i < target.size(); ++i) {
    const float source = denseF0[static_cast<size_t>(startFrame) + i];
    // Allow only Hz -> MIDI -> Hz roundoff (roughly 0.017 cents).
    neutral[i] = !retimed[i] && std::abs(formants[i]) <= 0.001f &&
                 std::isfinite(source) && source > 0.0f &&
                 std::abs(target[i] - source) <= source * 1.0e-5f;
  }
  return neutral;
}

// Keep a full hop of synthesized context on each side of a change, then
// search the next hop for a short phase-compatible transition. Never open
// a dry island for a passing pitch crossing or raise the sibilant mask.
template <typename FindCenter>
void apply(std::vector<float> &mask, const std::vector<bool> &neutral,
           int hop, FindCenter findCenter) {
  if (hop < 4 || neutral.size() * static_cast<size_t>(hop) != mask.size())
    return;

  const int frames = static_cast<int>(neutral.size());
  const int half = hop / 4;
  auto fade = [&](int nominal, bool toDry) {
    // The search can move by half a fade. If its entire footprint is
    // already dry, no choice of splice can change the result.
    if (std::none_of(mask.begin() + (nominal - 2 * half),
                     mask.begin() + (nominal + 2 * half),
                     [](float value) { return value > 0.0f; }))
      return nominal;
    const int center = findCenter(nominal, half, half);
    for (int s = center - half; s < center + half; ++s) {
      const float t = static_cast<float>(s - center + half) / (2 * half);
      const float smooth = t * t * (3.0f - 2.0f * t);
      mask[static_cast<size_t>(s)] *= toDry ? 1.0f - smooth : smooth;
    }
    return toDry ? center + half : center - half;
  };

  int frame = 0;
  while (frame < frames) {
    if (!neutral[static_cast<size_t>(frame)]) {
      ++frame;
      continue;
    }
    const int first = frame;
    while (frame < frames && neutral[static_cast<size_t>(frame)])
      ++frame;
    const bool left = first > 0, right = frame < frames;
    const int margins = (left ? 2 : 0) + (right ? 2 : 0);
    if (frame - first <= margins + 1 && (left || right))
      continue;
    const int start = left ? fade((first + 1) * hop + hop / 2, true) : 0;
    const int end = right ? fade((frame - 1) * hop - hop / 2, false)
                          : frames * hop;
    std::fill(mask.begin() + start, mask.begin() + end, 0.0f);
  }
}

} // namespace localPitchMask
