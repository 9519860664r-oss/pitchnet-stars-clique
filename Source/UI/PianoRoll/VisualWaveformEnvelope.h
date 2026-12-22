#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace VisualWaveformEnvelope
{
struct GainRegion
{
  int startSample;
  int endSample;
  float gain;
};

inline float calculateRms(const std::vector<double> &sumSquares,
                          int prefixStartSample, int startSample,
                          int endSample)
{
  const int localStart = startSample - prefixStartSample;
  const int localEnd = endSample - prefixStartSample;
  const double totalSquares =
      sumSquares[static_cast<size_t>(localEnd)] -
      sumSquares[static_cast<size_t>(localStart)];
  const int sampleCount = std::max(1, endSample - startSample);

  return static_cast<float>(std::sqrt(totalSquares / sampleCount));
}

inline void rejectSinglePointSpikes(std::vector<float> &values)
{
  if (values.size() < 5)
    return;

  std::vector<float> filtered(values);
  for (size_t i = 2; i + 2 < values.size(); ++i)
  {
    float window[5] = {values[i - 2], values[i - 1], values[i],
                       values[i + 1], values[i + 2]};
    std::sort(std::begin(window), std::end(window));
    filtered[i] = window[2];
  }

  values.swap(filtered);
}

inline void smoothAttackRelease(std::vector<float> &values)
{
  if (values.size() < 2)
    return;

  constexpr float attack = 0.7f;
  constexpr float release = 0.32f;

  float envelope = values.front();
  for (auto &value : values)
  {
    const float coefficient = value > envelope ? attack : release;
    envelope += (value - envelope) * coefficient;
    value = envelope;
  }

  envelope = values.back();
  for (auto it = values.rbegin(); it != values.rend(); ++it)
  {
    const float coefficient = *it > envelope ? attack : release;
    envelope += (*it - envelope) * coefficient;
    *it = (*it + envelope) * 0.5f;
  }
}

/** Running sums of squares per block of samples, built once per waveform:
    any window's energy is then the blocks inside it plus the few samples at
    its edges, so an envelope costs the same at any zoom. Kept per thread. */
class BlockEnergy
{
public:
  static constexpr int kBlock = 64;

  static const BlockEnergy &forWaveform(const float *samples, int totalSamples)
  {
    auto &cache = entries();
    const auto check = checksum(samples, totalSamples);
    for (auto &entry : cache)
      if (entry->samples == samples && entry->totalSamples == totalSamples &&
          entry->sum == check)
        return *entry;
    auto entry = std::make_unique<BlockEnergy>();
    entry->samples = samples;
    entry->totalSamples = totalSamples;
    entry->sum = check;
    const int blocks = totalSamples / kBlock;
    entry->prefix.assign(static_cast<size_t>(blocks) + 1, 0.0);
    for (int b = 0; b < blocks; ++b)
    {
      double acc = 0.0;
      const float *p = samples + static_cast<size_t>(b) * kBlock;
      for (int i = 0; i < kBlock; ++i)
        acc += static_cast<double>(p[i]) * p[i];
      entry->prefix[static_cast<size_t>(b) + 1] = entry->prefix[static_cast<size_t>(b)] + acc;
    }
    if (cache.size() >= 48)
      cache.erase(cache.begin());
    cache.push_back(std::move(entry));
    return *cache.back();
  }

  /** Sum of squares of samples [start, end). */
  double sumSquares(int start, int end) const
  {
    if (end <= start)
      return 0.0;
    const int firstBlock = (start + kBlock - 1) / kBlock;
    const int lastBlock = end / kBlock;
    const int blocks = static_cast<int>(prefix.size()) - 1;
    if (lastBlock <= firstBlock || lastBlock > blocks)
      return direct(start, end);
    return direct(start, firstBlock * kBlock) +
           prefix[static_cast<size_t>(lastBlock)] - prefix[static_cast<size_t>(firstBlock)] +
           direct(lastBlock * kBlock, end);
  }

private:
  double direct(int start, int end) const
  {
    double acc = 0.0;
    for (int i = start; i < end; ++i)
      acc += static_cast<double>(samples[i]) * samples[i];
    return acc;
  }

  // A sparse look at the audio, so a buffer rewritten in place is noticed.
  static double checksum(const float *samples, int totalSamples)
  {
    double acc = 0.0;
    const int step = std::max(1, totalSamples / 1024);
    for (int i = 0; i < totalSamples; i += step)
      acc += samples[i] * static_cast<double>((i / step) % 7 + 1);
    return acc + samples[totalSamples - 1];
  }

  static std::vector<std::unique_ptr<BlockEnergy>> &entries()
  {
    thread_local std::vector<std::unique_ptr<BlockEnergy>> cache;
    return cache;
  }

  const float *samples = nullptr;
  int totalSamples = 0;
  double sum = 0.0;
  std::vector<double> prefix;
};

inline std::vector<float> build(const float *samples, int totalSamples,
                                int startSample, int endSample, int pointCount,
                                float displayWidthPixels, double sampleRate,
                                float pixelsPerSecond,
                                bool adaptWindowToPixels = true,
                                float gain = 1.0f,
                                const std::vector<GainRegion>& gainRegions = {})
{
  std::vector<float> values(static_cast<size_t>(std::max(0, pointCount)), 0.0f);
  if (!samples || totalSamples <= 0 || pointCount <= 0 || endSample <= startSample ||
      displayWidthPixels <= 0.0f || sampleRate <= 0.0 || pixelsPerSecond <= 0.0f)
    return values;

  startSample = std::max(0, std::min(startSample, totalSamples - 1));
  endSample = std::max(startSample + 1, std::min(endSample, totalSamples));

  const double samplesPerPixel =
      static_cast<double>(endSample - startSample) / displayWidthPixels;
  const int windowSamples = std::max(
      1, static_cast<int>(std::round(
             adaptWindowToPixels
                 ? std::max(sampleRate * 0.012, samplesPerPixel * 10.0)
                 : sampleRate * 0.012)));
  const int halfWindowSamples = windowSamples / 2;
  const float denominator = static_cast<float>(std::max(1, pointCount - 1));

  // Long spans with no per-note gain: read the cached block energies
  // instead of squaring every sample again (same windows, same values).
  if (gainRegions.empty() && endSample - startSample >= 4096)
  {
    const auto &energy = BlockEnergy::forWaveform(samples, totalSamples);
    const int lowest = std::max(0, startSample - halfWindowSamples - 1);
    const int highest = std::min(totalSamples, endSample + halfWindowSamples + 1);
    for (int point = 0; point < pointCount; ++point)
    {
      const double samplePosition =
          startSample + (static_cast<double>(point) / denominator) * (endSample - startSample);
      const int centerSample = static_cast<int>(std::round(samplePosition));
      const int windowStart = std::max(lowest, centerSample - halfWindowSamples);
      const int windowEnd = std::min(highest, centerSample + halfWindowSamples + 1);
      const double squares = energy.sumSquares(windowStart, windowEnd) *
                             static_cast<double>(gain) * gain;
      values[static_cast<size_t>(point)] = std::min(
          1.0f, static_cast<float>(std::sqrt(squares / std::max(1, windowEnd - windowStart))) * 1.75f);
    }
    rejectSinglePointSpikes(values);
    smoothAttackRelease(values);
    return values;
  }

  const int prefixStartSample = std::max(0, startSample - halfWindowSamples - 1);
  const int prefixEndSample = std::min(totalSamples, endSample + halfWindowSamples + 1);

  std::vector<double> sumSquares(
      static_cast<size_t>(prefixEndSample - prefixStartSample + 1), 0.0);
  for (int sample = prefixStartSample; sample < prefixEndSample; ++sample)
  {
    double value = static_cast<double>(samples[sample]) * gain;
    for (const auto& region : gainRegions)
      if (sample >= region.startSample && sample < region.endSample)
        value *= region.gain;
    const auto localIndex = static_cast<size_t>(sample - prefixStartSample + 1);
    sumSquares[localIndex] = sumSquares[localIndex - 1] + value * value;
  }

  for (int point = 0; point < pointCount; ++point)
  {
    const double samplePosition =
        startSample +
        (static_cast<double>(point) / denominator) * (endSample - startSample);
    const int centerSample = static_cast<int>(std::round(samplePosition));
    const int windowStart =
        std::max(prefixStartSample, centerSample - halfWindowSamples);
    const int windowEnd =
        std::min(prefixEndSample, centerSample + halfWindowSamples + 1);

    values[static_cast<size_t>(point)] =
        std::min(1.0f, calculateRms(sumSquares, prefixStartSample, windowStart,
                                    windowEnd) *
                           1.75f);
  }

  rejectSinglePointSpikes(values);
  smoothAttackRelease(values);

  return values;
}
} // namespace VisualWaveformEnvelope
