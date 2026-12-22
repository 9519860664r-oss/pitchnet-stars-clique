#pragma once
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

// A render owns only its planned, half-open sample ranges. Keep its unpublished
// samples private (including pristine inputs for splices and stereo projection).
// Timing gaps may be far apart: never allocate a buffer for the gaps between them.
namespace RenderTransaction {
struct Range { int first, last; };
inline std::vector<Range> merge(std::vector<Range> ranges, int length) {
  std::sort(ranges.begin(), ranges.end(), [](Range a, Range b){return a.first < b.first;});
  std::vector<Range> out;
  for (auto r : ranges) {
    r.first = std::clamp(r.first, 0, length);
    r.last = std::clamp(r.last, 0, length);
    if (r.first >= r.last) continue;
    if (out.empty() || r.first > out.back().last) out.push_back(r);
    else out.back().last = std::max(out.back().last, r.last);
  }
  return out;
}
inline float splice(float dry, float wet, float weight) {
  if (weight <= 0.0f || wet == dry) return dry;
  if (weight >= 1.0f) return wet;
  return dry + weight * (wet - dry);
}
struct InvalidWindow {};
class Stage {
  struct Block { Range samples; std::vector<std::vector<float>> dry, wet; };
  std::vector<Block> blocks;
  std::vector<Range> writes;
  int channels = 0, length = 0;
  bool sealed = false, valid = true;
  const Block* findBlock(int first, int last) const {
    if (first < 0 || last <= first || last > length) return nullptr;
    const auto it = std::lower_bound(blocks.begin(), blocks.end(), first,
      [](const Block& b, int p) { return b.samples.last <= p; });
    return it == blocks.end() || first < it->samples.first || last > it->samples.last
        ? nullptr : &*it;
  }
  const Block& checked(int c, int first, int last) const {
    const auto* b = findBlock(first,last);
    if (!b || c < 0 || c >= channels) throw InvalidWindow{};
    return *b;
  }
public:
  template <class ReadDry>
  Stage(std::vector<Range> windows, int n, int ch, ReadDry read)
      : channels(ch), length(n) {
    for (const auto r : merge(std::move(windows), n)) {
      Block b{r, {}, {}};
      for (int c = 0; c < ch; ++c) {
        b.dry.emplace_back(static_cast<size_t>(r.last - r.first), 0.0f);
        read(c, r.first, r.last, b.dry.back().data());
      }
      b.wet = b.dry;
      blocks.push_back(std::move(b));
    }
  }
  int numChannels() const { return channels; }
  int numSamples() const { return length; }
  const float* dry(int c, int first, int last) const {
    auto& b = checked(c,first,last);
    return b.dry[c].data() + (first - b.samples.first);
  }
  float* wet(int c, int first, int last) {
    const auto& b = checked(c,first,last);
    if (sealed) throw InvalidWindow{};
    const auto index = static_cast<size_t>(&b - blocks.data());
    return blocks[index].wet[c].data() + (first - b.samples.first);
  }
  void mark(int first, int last) {
    if (sealed || (first != last && !findBlock(first,last))) {valid=false;return;}
    if (first<last) writes.push_back({first,last});
  }
  bool seal() {
    if (sealed) return valid;
    writes = merge(std::move(writes),length);
    for (const auto r : writes) if (!findBlock(r.first,r.last)) valid=false;
    sealed=true; return valid;
  }
  template <class Write> bool publish(Write write) const {
    if (!sealed || !valid) return false;
    // seal() checked every span and the windows are immutable: no partial commit
    // can be caused by discovering an invalid later span.
    for (const auto r : writes) {
      const auto& b = *findBlock(r.first,r.last);
      for (int c=0; c<channels; ++c)
        write(c, r.first, r.last, b.wet[c].data() + (r.first - b.samples.first));
    }
    return true;
  }
};
} // namespace RenderTransaction
