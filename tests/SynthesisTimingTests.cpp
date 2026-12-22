// Timing of the analysis frame grid against the waveform.
//
// Resynthesised audio played ~11 ms late in FL Studio: ~5 ms from the mel
// framing (frame i described audio at i * HOP_SIZE, while the vocoder writes
// frame i at i * HOP_SIZE + HOP_SIZE / 2) and up to ~5.8 ms from placing a
// capture's waveform by samples but its frames by rounded frames. These tests
// pin both down.

#include "../Source/Utils/Constants.h"
#include "../Source/Audio/Synthesis/LocalPitchMask.h"
#include "../Source/Utils/MelSpectrogram.h"
#include "../Source/Utils/TimelineFrameSnap.h"
#include "TestAssert.h"
#include "../Source/Utils/StereoRender.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

// Index of the mel frame holding the most energy for a single click.
int loudestFrameForClick(int clickSample) {
  const int numSamples = HOP_SIZE * 40;
  std::vector<float> audio(static_cast<size_t>(numSamples), 0.0f);
  audio[static_cast<size_t>(clickSample)] = 1.0f;

  MelSpectrogram mel(SAMPLE_RATE, N_FFT, HOP_SIZE, NUM_MELS, FMIN, FMAX);
  const auto frames = mel.compute(audio.data(), numSamples);
  int best = -1;
  double bestEnergy = -1e30;
  for (size_t i = 0; i < frames.size(); ++i) {
    double energy = 0.0;
    for (float v : frames[i])
      energy += std::exp(static_cast<double>(v));
    if (energy > bestEnergy) {
      bestEnergy = energy;
      best = static_cast<int>(i);
    }
  }
  return best;
}

void melFrameIsCentredOnItsVocoderOutput() {
  // Frame i must describe the audio the vocoder writes for it,
  // [i * HOP, (i + 1) * HOP), centred at i * HOP + HOP / 2. A click 400
  // samples into frame 20's span belongs to frame 20; the old centred
  // framing (frame i centred at i * HOP) gave it to frame 21.
  const int frame = 20;
  CHECK(loudestFrameForClick(frame * HOP_SIZE + 400) == frame);
  CHECK(loudestFrameForClick(frame * HOP_SIZE + HOP_SIZE / 2) == frame);
  CHECK(loudestFrameForClick(frame * HOP_SIZE + 100) == frame);
}

void melFrameCountIsUnchanged() {
  // Every per-frame array is sized from the mel; the framing fix must not
  // change how many frames there are.
  MelSpectrogram mel(SAMPLE_RATE, N_FFT, HOP_SIZE, NUM_MELS, FMIN, FMAX);
  for (int n : {1, 511, 512, 513, 44100, 100000}) {
    std::vector<float> audio(static_cast<size_t>(n), 0.0f);
    const int expected = n / HOP_SIZE + 1;
    CHECK(static_cast<int>(mel.compute(audio.data(), n).size()) == expected);
  }
}

void silentMelKeepsTheLogFloorAndQuietSignal() {
  MelSpectrogram mel(SAMPLE_RATE, N_FFT, HOP_SIZE, NUM_MELS, FMIN, FMAX);
  std::vector<float> audio(12 * HOP_SIZE, 0.0f);
  const auto silence = mel.compute(audio.data(), static_cast<int>(audio.size()));
  CHECK(silence[0][0] < 0.0f);
  for (const auto &frame : silence)
    CHECK(frame == silence.front());

  audio[6 * HOP_SIZE + HOP_SIZE / 2] = 0.0001f;
  const auto signal = mel.compute(audio.data(), static_cast<int>(audio.size()), 1);
  CHECK(signal[0] == std::vector<float>(NUM_MELS, 0.0f));
  CHECK(signal[1] == silence[1]);
  CHECK(signal[6] != silence[6]);
  CHECK(signal.back() == silence.back());
}

void captureOffsetSnapsToFrameGrid() {
  const double hopSeconds =
      static_cast<double>(HOP_SIZE) / static_cast<double>(SAMPLE_RATE);
  const double captureRate = 48000.0;
  for (double offset : {0.0, 0.001, 1.0, 2.123456, 17.5, 63.9999}) {
    const auto snap = TimelineFrameSnap::snapToFrameGrid(offset, captureRate);
    // On the grid...
    const double frames = snap.offsetSeconds / hopSeconds;
    CHECK(std::abs(frames - std::round(frames)) < 1e-6);
    // ...never later than asked, and less than one hop earlier...
    CHECK(snap.offsetSeconds <= offset + 1e-9);
    CHECK(offset - snap.offsetSeconds < hopSeconds + 1e-9);
    // ...with the lead silence putting the audio back where it was, to
    // within one capture sample.
    const double audioStart =
        snap.offsetSeconds + snap.leadSamples / captureRate;
    CHECK(std::abs(audioStart - offset) <= 0.5 / captureRate + 1e-9);
  }
  // Offsets already on the grid need no silence.
  const auto onGrid = TimelineFrameSnap::snapToFrameGrid(hopSeconds * 37, 48000.0);
  CHECK(onGrid.leadSamples == 0);
  CHECK(TimelineFrameSnap::snapToFrameGrid(-1.0, 48000.0).offsetSeconds == 0.0);
}

void neutralPitchRequiresReliableOriginalAnalysis() {
  const std::vector<float> source{100, 200, 200, 200, 200, 0, 200};
  const std::vector<float> target{200.001f, 200.01f, 200, 200, 0,
                                  std::numeric_limits<float>::quiet_NaN()};
  const std::vector<float> formants{0, 0, 0, -1, 0, 0};
  const std::vector<bool> moved{false, false, true, false, false, false};
  const auto neutral =
      localPitchMask::neutralFrames(source, 1, target, formants, moved);
  CHECK(neutral.size() == target.size());
  CHECK(neutral[0]); // Allow pitch conversion roundoff.
  for (size_t i = 1; i < neutral.size(); ++i)
    CHECK(!neutral[i]); // Fine edit, retiming, formant, invalid source/target.
  CHECK(localPitchMask::neutralFrames({}, 0, target, formants, moved).empty());
  CHECK(localPitchMask::neutralFrames(source, 2, target, formants, moved).empty());
  CHECK(localPitchMask::neutralFrames(source, 1, target, {}, moved).empty());
}

void localPitchMaskPreservesFlatSectionsAndProtectsEdits() {
  constexpr int frames = 36, hop = 64;
  std::vector<bool> neutral(frames, true);
  neutral[8] = neutral[10] = neutral[25] = false;
  std::vector<float> mask(frames * hop, 1.0f);
  mask[8 * hop] = 0.0f; // Existing sibilant preservation wins.
  mask[25 * hop] = 0.3f;
  int searches = 0;
  auto center = [&](int nominal, int radius, int) {
    ++searches;
    return nominal + (searches % 2 == 0 ? -radius : radius);
  };
  localPitchMask::apply(mask, neutral, hop, center);
  CHECK(searches == 4); // The single-frame pitch crossing stays wet.
  CHECK(mask[8 * hop] == 0.0f && mask[25 * hop] == 0.3f);
  for (int s = 0; s < frames * hop; ++s) {
    CHECK(mask[s] >= 0.0f && mask[s] <= 1.0f);
    const int f = s / hop;
    if (f < 6 || (f >= 13 && f < 23) || f >= 28)
      CHECK(mask[s] == 0.0f);
    if (((f >= 7 && f < 12) || (f >= 24 && f < 27)) &&
        s != 8 * hop && s != 25 * hop)
      CHECK(mask[s] == 1.0f);
  }
  for (int s = 6 * hop; s < 7 * hop; ++s)
    CHECK(mask[s] >= mask[s - 1] && mask[s] - mask[s - 1] < 0.05f);

  mask.assign(frames * hop, 1.0f);
  localPitchMask::apply(mask, {}, hop, center);
  CHECK(mask == std::vector<float>(frames * hop, 1.0f));
  localPitchMask::apply(mask, std::vector<bool>(frames, true), hop, center);
  CHECK(mask == std::vector<float>(frames * hop, 0.0f));
  // Existing dry sibilant windows need no waveform splice search.
  localPitchMask::apply(mask, neutral, hop, center);
  CHECK(mask == std::vector<float>(frames * hop, 0.0f));
  CHECK(searches == 4);
}

void stereoRenderKeepsChannelBalanceAndPolarity()
{
  const float reference[] = {0.5f, -0.5f, 0.5f, -0.5f};
  const float quieter[] = {0.25f, -0.25f, 0.25f, -0.25f};
  const float silent[] = {0.0f, 0.0f, 0.0f, 0.0f};
  const float side[] = {0.125f, 0.125f, -0.125f, -0.125f};
  const float inverted[] = {-0.5f, 0.5f, -0.5f, 0.5f};
  CHECK(StereoRender::projection(reference, quieter, 4) == 0.5f);
  CHECK(StereoRender::projection(reference, silent, 4) == 0.0f);
  CHECK(StereoRender::projection(reference, side, 4) == 0.0f);
  CHECK(StereoRender::projection(reference, inverted, 4) == -1.0f);
  CHECK(StereoRender::replaceSharedSignal(quieter[0], reference[0], 0.25f, 0.5f) == 0.125f);
  CHECK(StereoRender::replaceSharedSignal(silent[0], reference[0], 0.25f, 0.0f) == 0.0f);
  CHECK(StereoRender::replaceSharedSignal(inverted[0], reference[0], 0.25f, -1.0f) == -0.25f);
}

} // namespace

int main() {
  melFrameIsCentredOnItsVocoderOutput();
  melFrameCountIsUnchanged();
  silentMelKeepsTheLogFloorAndQuietSignal();
  captureOffsetSnapsToFrameGrid();
  neutralPitchRequiresReliableOriginalAnalysis();
  localPitchMaskPreservesFlatSectionsAndProtectsEdits();
  stereoRenderKeepsChannelBalanceAndPolarity();
  std::printf("SynthesisTimingTests passed\n");
  return 0;
}
