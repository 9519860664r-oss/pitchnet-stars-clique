// Quantize Time, align-to-reference and leveling arithmetic.

#include "../Source/Utils/Loudness.h"
#include "../Source/Utils/NoteMacros.h"
#include "../Source/Utils/DoubleTuning.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>

using namespace NoteMacros;

int main() {
  // Quantize to a 10-frame grid at full strength; connected notes follow.
  {
    std::vector<Span> notes{{12, 30}, {30, 47}, {55, 70}};
    const auto q = quantizeStarts(notes, 10.0, 0.0, 1.0);
    CHECK(q[0].start == 10);
    CHECK(q[1].start == 30);              // already on the grid
    CHECK(q[0].end == 30);                // connected, unchanged start
    CHECK(q[2].start == 60 && q[2].end == 70);
    // Half strength goes half way.
    const auto h = quantizeStarts(notes, 10.0, 0.0, 0.5);
    CHECK(h[0].start == 11);
    CHECK(h[2].start == 58); // 55 + (60 - 55) * 0.5 = 57.5 -> 58
    // A connected previous note's end follows a moved start.
    std::vector<Span> pair{{0, 23}, {23, 40}};
    const auto c = quantizeStarts(pair, 10.0, 0.0, 1.0);
    CHECK(c[1].start == 20 && c[0].end == 20);
    // Only movable notes move; a fixed rest before one stretches to meet it.
    std::vector<Span> mixed{{0, 23}, {23, 40}, {40, 52}};
    const auto m = quantizeStarts(mixed, 10.0, 0.0, 1.0, {}, 0, {false, true, false});
    CHECK(m[0].start == 0 && m[0].end == 20 && m[1].start == 20);
    CHECK(m[2].start == 40);
    // Never past the note's own end.
    // Two notes on one grid line: the second stays behind the first.
    std::vector<Span> close{{8, 14}, {14, 40}};
    const auto k = quantizeStarts(close, 20.0, 0.0, 1.0);
    CHECK(k[0].start < k[1].start && k[1].start < k[1].end && k[0].end <= k[1].start);
    // A note with a sibilant in front: its vowel goes to the line, and the
    // joined note before it still ends where the sibilant begins.
    std::vector<Span> sung{{0, 19}, {23, 40}};
    const auto l = quantizeStarts(sung, 10.0, 0.0, 1.0, {}, 0, {}, {0, 4});
    CHECK(l[1].start == 20 && l[0].end == 16);
    std::vector<Span> tiny{{18, 19}};
    CHECK(quantizeStarts(tiny, 10.0, 0.0, 1.0)[0].start == 18);
  }

  // Quantize to another track's note starts, within reach only.
  {
    std::vector<Span> notes{{12, 30}, {80, 90}};
    const auto q = quantizeStarts(notes, 0.0, 0.0, 1.0, {10, 50}, 8);
    CHECK(q[0].start == 10);
    CHECK(q[1].start == 80); // nearest is 30 frames away: out of reach
  }

  // Align a double to the lead: starts, ends, unison and an interval.
  {
    std::vector<Span> notes{{12, 28}, {33, 52}};
    std::vector<float> midi{60.3f, 62.0f};
    std::vector<RefNote> lead{{10, 30, 60.0f}, {30, 50, 64.0f}};
    AlignOptions o;
    o.pitchMode = 1;
    const auto a = alignToReference(notes, midi, lead, o);
    CHECK(a[0].reference == 0 && a[1].reference == 1);
    CHECK(a[0].span.start == 10 && a[0].span.end == 30);
    CHECK(a[1].span.start == 30 && a[1].span.end == 50);
    CHECK(std::abs(a[0].midi - 60.0f) < 1e-4f && std::abs(a[1].midi - 64.0f) < 1e-4f);

    o.pitchMode = 2;
    o.intervalSemitones = -3.0;
    o.alignEnds = false;
    const auto b = alignToReference(notes, midi, lead, o);
    CHECK(std::abs(b[1].midi - 61.0f) < 1e-4f);
    CHECK(b[0].span.end == 28); // ends left alone

    o.pitchMode = 0;
    o.timingIntensity = 0.5;
    const auto half = alignToReference(notes, midi, lead, o);
    CHECK(half[0].span.start == 11);
    CHECK(std::abs(half[0].midi - 60.3f) < 1e-4f);

    // Far away notes stay unmatched and untouched.
    std::vector<Span> far{{300, 320}};
    const auto f = alignToReference(far, {60.0f}, lead, AlignOptions{});
    CHECK(f[0].reference == -1 && f[0].span.start == 300);
  }

  // Leveling into a range.
  {
    const std::vector<float> levels{-20.0f, -10.0f, -30.0f, -28.0f, -120.0f};
    const std::vector<int> lengths{10, 10, 2, 10, 30};
    const auto range = levelRange(levels, lengths);
    CHECK(range.first == -28.0f && range.second == -10.0f); // without the short and the empty one
    const auto none = rangeGains(levels, lengths, range.first, range.second);
    for (const float g : none) CHECK(g == 0.0f);
    const auto some = rangeGains(levels, lengths, -24.0f, -14.0f);
    CHECK(some[0] == 0.0f && some[1] == -4.0f && some[2] == 0.0f && some[3] == 4.0f && some[4] == 0.0f);
    const auto even = rangeGains(levels, lengths, -18.0f, -18.0f); // the lines meet
    for (size_t i : {0, 1, 3}) CHECK(levels[i] + even[i] == -18.0f);
    CHECK(even[2] == 0.0f && even[4] == 0.0f);
    CHECK(rangeGains({}, {}, 0.0f, 0.0f).empty());
  }

  // LUFS, RMS and peak: BS.1770's own reference tone, and note gains.
  for (const int rate : {44100, 48000})
  {
    std::vector<float> tone(static_cast<size_t>(rate * 10));
    for (size_t i = 0; i < tone.size(); ++i)
      tone[i] = static_cast<float>(std::pow(10.0, -23.0 / 20.0) * std::sin(2.0 * 3.14159265358979 * 997.0 * static_cast<double>(i) / rate));
    const Loudness meter(tone.data(), static_cast<int>(tone.size()), rate, {{0, rate * 5}, {rate * 5, rate * 10}});
    const auto plain = meter.measure({});
    CHECK(std::abs(plain.lufs + 23.0) < 0.05);
    CHECK(std::abs(plain.rms + 26.01) < 0.05 && std::abs(plain.peak + 23.0) < 0.05);
    CHECK(std::abs(meter.measure({6.0f, 6.0f}).lufs + 17.0) < 0.05);
    CHECK(std::abs(meter.measure({-60.0f, 0.0f}).lufs + 23.0) < 0.3); // the silenced half is gated out
    CHECK(std::abs(meter.measure({3.0f, 0.0f}).peak + 20.0) < 0.05);
  }
  CHECK(Loudness().measure({}).lufs == Loudness::kNone);
  {
    // Following an edited recording gives the same as reading it anew.
    std::vector<float> sound(44100 * 12 + 300);
    for (size_t i = 0; i < sound.size(); ++i)
      sound[i] = static_cast<float>(0.3 * std::sin(static_cast<double>(i) * 0.06) * std::sin(static_cast<double>(i) * 0.0002));
    const auto same = [&](const Loudness &followed) {
      const auto a = followed.measure({}), b = Loudness(sound.data(), static_cast<int>(sound.size()), 44100, {}).measure({});
      return std::abs(a.lufs - b.lufs) < 1e-6 && std::abs(a.rms - b.rms) < 1e-6 && a.peak == b.peak;
    };
    Loudness meter;
    const auto update = [&](int budget) { return meter.update(sound.data(), static_cast<int>(sound.size()), 44100, budget); };
    CHECK(update(5) && !same(meter) && update(5) && update(5) && !update(5) && same(meter));
    for (size_t i = 100000; i < 108000; ++i) sound[i] *= 2.5f;
    CHECK(update(5) && same(meter) && !update(5));
    sound.resize(44100 * 7 + 10); // a shorter take
    while (update(5)) {}
    CHECK(same(meter));
    sound.clear();
    CHECK(update(5) && meter.measure({}).lufs == Loudness::kNone && !update(5));
  }

  // Correct Pitch popup value: what the notes keep, or 0.
  {
    CHECK(NoteMacros::rememberedMacroValue({}) == 0.0f);
    CHECK(NoteMacros::rememberedMacroValue({-1.0f, -1.0f}) == 0.0f);     // never corrected
    CHECK(NoteMacros::rememberedMacroValue({70.0f, 70.0f}) == 70.0f);    // applied 70
    CHECK(NoteMacros::rememberedMacroValue({100.0f, 50.0f}) == 0.0f);    // different
    CHECK(NoteMacros::rememberedMacroValue({100.0f, -1.0f}) == 0.0f);    // partly corrected
  }

  // Doubles: matching, unison, detection.
  {
    using namespace DoubleTuning;
    const std::vector<TNote> lead{{0, 100, 60.0f}, {100, 200, 62.0f}, {220, 300, 64.0f},
                                  {400, 500, 67.0f}};
    // The double sings with the lead in places, misses by up to 4 semitones,
    // has an ad-lib of its own (at 600) and one note an octave up.
    const std::vector<TNote> dbl{{5, 95, 60.4f}, {105, 190, 65.5f}, {225, 295, 76.2f},
                                 {600, 700, 70.0f}};
    // Unison: every double note sounding with a lead note takes that note,
    // whatever it sang (no interval, no octave kept); the ad-lib is left.
    const auto m = matchNotes(dbl, lead);
    CHECK(m[0].lead == 0 && m[0].octaveShift == 0.0f);
    CHECK(m[1].lead == 1);
    CHECK(m[2].lead == 2 && m[2].octaveShift == 0.0f);
    CHECK(m[3].lead == -1);
    // Finding doubles still compares pitch: octave double kept as such.
    const auto similar = matchSimilarNotes(dbl, lead);
    CHECK(similar[1].lead == 1);                               // 3.5 semitones off
    CHECK(similar[2].lead == 2 && similar[2].octaveShift == 12.0f);
    // Unison: 0 % stays, 100 % note for note, 70 % most of the way.
    CHECK(std::abs(unisonMidi(60.4f, 60.0f, 0.0f, 0.0f) - 60.4f) < 1e-4f);
    CHECK(std::abs(unisonMidi(60.4f, 60.0f, 0.0f, 1.0f) - 60.0f) < 1e-4f);
    CHECK(std::abs(unisonMidi(65.5f, 62.0f, 0.0f, 0.7f) - 63.05f) < 1e-3f);
    CHECK(std::abs(unisonMidi(76.2f, 64.0f, 12.0f, 1.0f) - 76.0f) < 1e-4f);
    // Contour: 0 % keeps the double's own slide, 100 % copies the lead's
    // vibrato, 50 % halfway; frames the lead has no curve for stay as sung.
    {
      const std::vector<float> own{0.0f, 0.2f, 0.4f, 0.6f};
      const std::vector<float> leadC{0.1f, -0.1f, 0.1f, std::nanf("")};
      const auto none = unisonContour(own, leadC, 0.0f);
      const auto full = unisonContour(own, leadC, 1.0f);
      const auto half = unisonContour(own, leadC, 0.5f);
      CHECK(std::abs(none[1] - 0.2f) < 1e-5f);
      CHECK(std::abs(full[0] - 0.1f) < 1e-5f && std::abs(full[1] + 0.1f) < 1e-5f);
      CHECK(std::abs(half[2] - 0.25f) < 1e-5f);
      CHECK(std::abs(full[3] - 0.6f) < 1e-5f);
    }
    // Unison: a fifth away still goes to the lead's note.
    CHECK(matchNotes({{0, 100, 67.0f}}, {{0, 100, 60.0f}})[0].lead == 0);
    // ...but finding doubles does not count it as a double.
    CHECK(matchSimilarNotes({{0, 100, 67.0f}}, {{0, 100, 60.0f}})[0].lead == -1);
    // Sounding with the lead for under a quarter of its length: left alone.
    CHECK(matchNotes({{90, 190, 60.0f}}, {{0, 100, 60.0f}})[0].lead == -1);
    // A double note that spans two lead notes follows the longer overlap.
    CHECK(matchNotes({{50, 180, 61.0f}}, {{0, 100, 60.0f}, {100, 200, 62.0f}})[0].lead == 1);

    // Detection: lead, a double of it, and an unrelated harmony track.
    const std::vector<TNote> harmony{{0, 100, 67.0f}, {100, 200, 69.0f}, {220, 300, 71.0f}};
    const auto groups = detectGroups({dbl, lead, harmony});
    CHECK(groups.size() == 1);
    CHECK(groups[0].lead == 1);                       // most sung time
    CHECK(groups[0].doubles.size() == 1 && groups[0].doubles[0] == 0);
    CHECK(doubleScore(harmony, lead) < kDetectThreshold);
  }

  std::printf("NoteMacrosTests passed\n");
  return 0;
}
