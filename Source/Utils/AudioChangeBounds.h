#pragma once

#include <algorithm>
#include <utility>

namespace AudioResampler::detail {

// Find the same enclosing, block-aligned span as a full forward scan.
// The final comparison block may be short; every other block is aligned
// to sample zero even when searched from the end. Empty = {samples, 0}.
template<int BlockSize, class BlockMatches>
std::pair<int, int> changedSampleBounds(int samples, BlockMatches matches) {
  static_assert(BlockSize > 0);
  for (int first = 0; first < samples;) {
    const int count = std::min(BlockSize, samples - first);
    if (matches(first, count)) {
      first += count;
      continue;
    }
    // A mismatch at first already proves that every interior block can be
    // skipped: only the rightmost differing block can extend the window.
    int last = ((samples - 1) / BlockSize) * BlockSize;
    for (; last > first; last -= BlockSize) {
      const int tailCount = std::min(BlockSize, samples - last);
      if (!matches(last, tailCount))
        return {first, last + tailCount};
    }
    return {first, first + count};
  }
  return {samples, 0};
}

} // namespace AudioResampler::detail
