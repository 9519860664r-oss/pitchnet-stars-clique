#pragma once

#include "../JuceHeader.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

// PNAR v11 replaces the two raw v10 buffers with one section:
//   int32 channels, int32 samples, int64 literalBytes, tags[], literals[].
// Each 4096-sample block visits original channels first, then rendered ones.
// Tags: 0 = all bits zero, 1..3 = earlier plane (one-based, same block),
// 4 = literal float bytes. No arithmetic, even for signed zero or NaN.
class WaveformBlocks
{
    using Buffer = juce::AudioBuffer<float>;
    static constexpr int blockSize = 4096;
    static constexpr int maxSamples = 30'000'000; // at most 480 MB expanded
    static constexpr std::uint8_t literal = 4;
    static_assert(sizeof(float) == 4);

public:
    // Keep one byte per block/plane (at most 29,300 bytes). The audio itself
    // goes straight from the frozen source to the caller's stream.
    bool plan(const Buffer& original, const Buffer& rendered)
    {
        channels = original.getNumChannels();
        samples = original.getNumSamples();
        if (!validShape() || channels != rendered.getNumChannels() ||
            samples != rendered.getNumSamples())
            return false;

        static constexpr std::uint8_t silence[blockSize * sizeof(float)]{};
        tags.clear();
        tags.reserve(tagCount());
        literalBytes = 0;
        for (int start = 0; start < samples; start += blockSize) {
            const auto bytes = blockBytes(start);
            const float* planes[4]{};
            for (int p = 0; p < 2 * channels; ++p) {
                const auto& buffer = p < channels ? original : rendered;
                const auto* data = buffer.getReadPointer(p % channels, start);
                planes[p] = data;
                std::uint8_t tag = literal;
                if (std::memcmp(data, silence, bytes) == 0) {
                    tag = 0;
                } else {
                    for (int previous = 0; previous < p; ++previous) {
                        if (std::memcmp(data, planes[previous], bytes) == 0) {
                            tag = static_cast<std::uint8_t>(previous + 1);
                            break;
                        }
                    }
                }
                tags.push_back(tag);
                if (tag == literal)
                    literalBytes += bytes;
            }
        }
        // Both layouts have a 16-byte header.
        return literalBytes + tags.size() < uncompressedBytes();
    }

    bool write(juce::OutputStream& out, const Buffer& original,
               const Buffer& rendered) const
    {
        if (!out.writeInt(channels) || !out.writeInt(samples) ||
            !out.writeInt64(static_cast<juce::int64>(literalBytes)) ||
            !out.write(tags.data(), tags.size()))
            return false;

        size_t index = 0;
        for (int start = 0; start < samples; start += blockSize) {
            for (int p = 0; p < 2 * channels; ++p) {
                if (tags[index++] != literal)
                    continue;
                const auto& buffer = p < channels ? original : rendered;
                if (!out.write(buffer.getReadPointer(p % channels, start),
                               blockBytes(start)))
                    return false;
            }
        }
        return true;
    }

    // Validate every reference and the exact literal count before allocating
    // any audio. The input remains owned by the caller until restore().
    bool readLayout(juce::MemoryInputStream& in)
    {
        if (in.getNumBytesRemaining() < 16)
            return false;
        channels = in.readInt();
        samples = in.readInt();
        const auto length = in.readInt64();
        if (!validShape() || length < 0 ||
            length >= static_cast<juce::int64>(uncompressedBytes() - tagCount()) ||
            length > in.getNumBytesRemaining() - static_cast<juce::int64>(tagCount()))
            return false;

        tags.resize(tagCount());
        const int count = static_cast<int>(tags.size());
        if (in.read(tags.data(), count) != count)
            return false;
        size_t index = 0;
        literalBytes = 0;
        for (int start = 0; start < samples; start += blockSize) {
            for (int p = 0; p < 2 * channels; ++p) {
                const auto tag = tags[index++];
                if (tag == literal)
                    literalBytes += blockBytes(start);
                else if (tag > p)
                    return false; // self, forward, or unknown tag
            }
        }
        if (literalBytes != static_cast<size_t>(length))
            return false;
        literals = static_cast<const std::uint8_t*>(in.getData()) + in.getPosition();
        return in.setPosition(in.getPosition() + length);
    }

    void restore(Buffer& original, Buffer& rendered) const
    {
        original.setSize(channels, samples);
        rendered.setSize(channels, samples);
        const auto* next = literals;
        size_t index = 0;
        for (int start = 0; start < samples; start += blockSize) {
            const auto bytes = blockBytes(start);
            float* planes[4]{};
            for (int p = 0; p < 2 * channels; ++p) {
                auto& buffer = p < channels ? original : rendered;
                auto* data = buffer.getWritePointer(p % channels, start);
                planes[p] = data;
                const auto tag = tags[index++];
                if (tag == literal) {
                    std::memcpy(data, next, bytes);
                    next += bytes;
                } else if (tag == 0) {
                    std::memset(data, 0, bytes);
                } else {
                    std::memcpy(data, planes[tag - 1], bytes);
                }
            }
        }
    }

private:
    bool validShape() const
    {
        return (channels == 1 || channels == 2) &&
               samples > 0 && samples <= maxSamples;
    }

    size_t tagCount() const
    {
        return static_cast<size_t>((samples + blockSize - 1) / blockSize) *
               static_cast<size_t>(2 * channels);
    }

    size_t blockBytes(int start) const
    {
        return static_cast<size_t>(std::min(blockSize, samples - start)) * sizeof(float);
    }

    size_t uncompressedBytes() const
    {
        return static_cast<size_t>(2 * channels * samples) * sizeof(float);
    }

    int channels = 0;
    int samples = 0;
    std::vector<std::uint8_t> tags;
    size_t literalBytes = 0;
    const std::uint8_t* literals = nullptr;
};
