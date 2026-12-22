#include "../Source/Utils/AudioChangeBounds.h"
#include "TestAssert.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using AudioResampler::detail::changedSampleBounds;

template<int block> void exhaustive(int samples) {
  constexpr int maxBlocks = 10;
  const int blocks = (samples + block - 1) / block;
  CHECK(blocks <= maxBlocks);
  for (unsigned mask = 0; mask < (1u << blocks); ++mask) {
    std::array<int, maxBlocks> visits{};
    int first = samples, end = 0;
    for (int i = 0; i < blocks; ++i)
      if ((mask >> i) & 1u) {
        first = std::min(first, i * block);
        end = std::min(samples, (i + 1) * block);
      }
    const auto found = changedSampleBounds<block>(samples, [&](int start, int len) {
      CHECK(start >= 0 && start < samples && start % block == 0);
      CHECK(len == std::min(block, samples - start));
      CHECK(++visits[start / block] == 1);
      return ((mask >> (start / block)) & 1u) == 0u;
    });
    CHECK(found.first == first && found.second == end);
    if (end > first)
      for (int i = first / block + 1; i < (end - 1) / block; ++i)
        CHECK(visits[i] == 0);
  }
}

int main() {
  for (int n = 0; n <= 10; ++n) exhaustive<1>(n);
  for (int n = 0; n <= 80; ++n) exhaustive<8>(n);
  for (int n : {0,1,4095,4096,4097,8191,8192,8193,40959,40960})
    exhaustive<4096>(n);
  // End indices remain representable even for a last partial block at INT_MAX.
  const auto big = std::numeric_limits<int>::max();
  const auto edges = changedSampleBounds<4096>(big, [](int, int) {return false;});
  CHECK(edges.first == 0 && edges.second == big);

  // The caller compares PCM bytes, not numerical values (signed zero and
  // distinct NaN payloads count). A change in the second channel must count.
  using Channels = std::array<std::vector<uint32_t>, 2>;
  Channels old; for (auto& ch : old) ch.assign(8193,0);
  Channels pcm=old;
  const auto span=[&] {
    return changedSampleBounds<4096>(8193,[&](int offset,int count){
      for(int ch=0; ch<2; ++ch)
        if(std::memcmp(pcm[ch].data()+offset,old[ch].data()+offset,count*sizeof(uint32_t))!=0)
          return false;
      return true;
    });
  };
  CHECK(span() == std::make_pair(8193,0));
  pcm[1][3800] = 0x80000000u; pcm[0][8192] = 0x7FC01000u;
  CHECK(span() == std::make_pair(0,8193));
  pcm[1]=old[1]; CHECK(span() == std::make_pair(8192,8193));
  std::puts("AudioChangeBoundsTests passed");
}
