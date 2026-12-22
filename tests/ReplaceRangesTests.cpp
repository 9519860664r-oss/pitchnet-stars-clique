// Replace Ranges arithmetic (plug-in Transfer).

#include "../Source/Utils/ReplaceRanges.h"
#include "TestAssert.h"

#include <cstdio>

using namespace ReplaceRanges;

int main() {
  // Sorted, joined, tiny pieces dropped, reversed edges fixed.
  {
    const auto n = normalize({{5.0, 6.0}, {1.0, 2.0}, {1.5, 3.0}, {8.0, 8.001}, {10.0, 9.0}});
    CHECK(n.size() == 3);
    CHECK(n[0].first == 1.0 && n[0].second == 3.0);
    CHECK(n[1].first == 5.0 && n[2].first == 9.0 && n[2].second == 10.0);
  }

  // A new transfer joins the ranges it touches.
  {
    auto r = add({{0.0, 2.0}, {4.0, 6.0}}, 1.5, 4.5);
    CHECK(r.size() == 1 && r[0].first == 0.0 && r[0].second == 6.0);
    CHECK(contains(r, 3.0) && !contains(r, 6.0));
  }

  // The nearest edge wins.
  {
    bool isStart = false;
    const List r{{1.0, 2.0}, {2.05, 3.0}};
    CHECK(edgeAt(r, 2.04, 0.1, isStart) == 1 && isStart);
    CHECK(edgeAt(r, 1.99, 0.1, isStart) == 0 && !isStart);
    CHECK(edgeAt(r, 5.0, 0.1, isStart) == -1);
  }

  // Set Replace Ranges to Notes: holes where notes are missing; short gaps
  // between notes stay replaced; nothing outside the transferred ranges.
  {
    const List ranges{{0.0, 10.0}};
    const List notes{{1.0, 2.0}, {2.05, 3.0}, {5.0, 6.0}, {9.5, 12.0}};
    const auto c = clipToNotes(ranges, notes, 0.1);
    CHECK(c.size() == 3);
    CHECK(c[0].first == 1.0 && c[0].second == 3.0);
    CHECK(c[1].first == 5.0 && c[1].second == 6.0);
    CHECK(c[2].first == 9.5 && c[2].second == 10.0);
    // No ranges yet ("everything"): the notes are the ranges.
    CHECK(clipToNotes({}, {{1.0, 2.0}}).size() == 1);
  }


  // The cursor is block-local (hosts can seek between blocks). It must give
  // exactly the old coefficient for every sample, including overlapping fades.
  {
    constexpr double fade = 0.005;
    const auto reference = [fade](const List& ranges, double t) {
      double wet = 0.0;
      for (const auto& r : ranges) {
        if (t < r.first - fade || t >= r.second + fade)
          continue;
        const double in = std::clamp((t - (r.first - fade)) / fade, 0.0, 1.0);
        const double out = std::clamp(((r.second + fade) - t) / fade, 0.0, 1.0);
        wet = std::max(wet, std::min(in, out));
      }
      return wet;
    };
    List ranges;
    for (int i = 0; i < 128; ++i) {
      const double start = 10.0 + i * 0.020;
      ranges.emplace_back(start, start + (i % 2 == 0 ? 0.017 : 0.012));
    }
    for (const int sr : {44100, 48000, 96000}) {
      for (const int block : {1, 64, 512, 4096}) {
        for (const double start : {12.47, 9.98, 10.007, 13.0}) {
          auto first = std::lower_bound(ranges.begin(), ranges.end(), start,
              [fade](const auto& r, double t) { return r.second + fade <= t; });
          FadeCursor cur(first, ranges.end(), fade);
          for (int i = 0; i < block; ++i) {
            const double t = start + static_cast<double>(i) / sr;
            CHECK(cur.wetAt(t) == reference(ranges, t));
          }
        }
      }
    }
    for (const auto& r : ranges) {
      for (const double edge : {r.first - fade, r.first, r.second, r.second + fade}) {
        const double lo = std::nextafter(edge, 0.0);
        const double hi = std::nextafter(edge, edge + 1.0);
        FadeCursor cur(ranges.begin(), ranges.end(), fade);
        for (const double t : {lo, edge, hi})
          CHECK(cur.wetAt(t) == reference(ranges, t));
      }
    }
    const List empty;
    FadeCursor cur(empty.begin(), empty.end(), fade);
    CHECK(cur.wetAt(1.0) == 0.0);
  }

  std::printf("ReplaceRangesTests passed\n");
  return 0;
}
