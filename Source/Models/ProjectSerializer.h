#pragma once

#include "../JuceHeader.h"
#include "Project.h"

class WaveformBlocks;

/**
 * Handles Project serialization to/from JSON format.
 *
 * Design principles:
 * - Decoupled from Project class (Project doesn't know about serialization details)
 * - Uses JUCE's built-in JSON support (no external dependencies)
 * - Stateless utility class
 */
class ProjectSerializer {
public:
    static constexpr int FORMAT_VERSION = 5;

    enum class BinaryArchiveMode {
        // The v10 layout, including both waveforms. Use for compatibility
        // with older plug-ins, even if the waveforms could be compressed.
        selfContained,

        // Also self-contained. Use v11 only if bit-exact block storage
        // shrinks the pair of waveforms. Otherwise emit ordinary v10.
        compactSelfContained,

        // ARA region state can recover immutable source samples from the host,
        // cheaply rebuild source-derived features, and restore edited audio
        // from the separately persisted processed-region render. Keep edit
        // state, but omit all project-level waveform and mel buffers.
        hostBackedARA
    };

    /**
     * Save project to JSON file.
     */
    static bool saveToFile(const Project& project, const juce::File& file);

    /**
     * Load project from JSON file.
     */
    static bool loadFromFile(Project& project, const juce::File& file);

    /**
     * Convert project to JSON object.
     */
    static juce::var toJson(const Project& project,
                            bool includeAnalysisCache = false,
                            bool includePitchData = true);

    /**
     * Load project from JSON object.
     */
    static bool fromJson(Project& project, const juce::var& json);

    // Legacy host envelopes and project backups. Validate the complete UTF-8
    // object before recursive parsing, and publish a project only on success.
    static juce::var parseLegacyObject(const void* data, size_t sizeInBytes);
    static bool fromLegacyJson(Project& project, const void* data, size_t sizeInBytes);
    static bool fromLegacyJson(Project& project, const juce::String& text);
    static bool fromLegacyJson(Project& project, const juce::var& json);

    /**
     * Serialize project metadata as compact JSON plus heavy analysis/render
     * caches as raw binary buffers. Intended for DAW/plugin state archives.
     */
    static bool toBinaryArchive(const Project& project,
                                juce::MemoryBlock& destData,
                                BinaryArchiveMode mode =
                                    BinaryArchiveMode::selfContained);

    /**
     * Same archive, written straight into a caller-owned stream. Lets the
     * plug-in state path emit the archive once instead of building a whole
     * second copy of it in an intermediate MemoryBlock.
     */
    static bool toBinaryArchive(const Project& project,
                                juce::OutputStream& out,
                                BinaryArchiveMode mode =
                                    BinaryArchiveMode::selfContained);
    static bool toBinaryArchive(const Project& project,
                                juce::OutputStream& out,
                                BinaryArchiveMode mode,
                                const juce::String& metadataJson,
                                const AudioData* waveformSource = nullptr);

    // One per save stream, synchronized by its caller. Retain only block
    // tags and the previous payload size, never the snapshot or its samples.
    class WaveformPlanCache {
    public:
        bool matches(const std::shared_ptr<const Project>& snapshot) const noexcept;

    private:
        friend class ProjectSerializer;
        std::weak_ptr<const Project> source;
        std::shared_ptr<const WaveformBlocks> blocks;
        size_t payloadBytes = 0; // excludes variable-length metadata
    };

    // Only for published, immutable snapshots. Pending edits with a separate
    // waveform source and mutable projects always take the uncached overload.
    static bool toBinaryArchive(const std::shared_ptr<const Project>& snapshot,
                                juce::MemoryOutputStream& out,
                                BinaryArchiveMode mode,
                                const juce::String& metadataJson,
                                WaveformPlanCache& cache);
    static bool toBinaryArchive(const std::shared_ptr<Project>&,
                                juce::MemoryOutputStream&, BinaryArchiveMode,
                                const juce::String&, WaveformPlanCache&) = delete;

    // A closed non-ARA insert plays the saved composite without spectral data.
    // Hydrate only writable copies, never mutate a published playback snapshot.
    enum class MelRestore { immediate, deferred };
    static std::vector<std::vector<float>> computeSourceMel(const AudioData& audio);
    static const std::vector<std::vector<float>>& sourceMel(const AudioData& audio);
    static void restoreMel(AudioData& audio);

    static bool fromBinaryArchive(Project& project, const void* data,
                                  size_t sizeInBytes,
                                  MelRestore mel = MelRestore::immediate);

private:
    static bool applyJson(Project& project, const juce::var& json);

    // Note serialization
    static juce::var noteToJson(const Note& note, bool includeAnalysisCache,
                                bool includePitchData);
    static bool noteFromJson(Note& note, const juce::var& json,
                             bool hadPitchCorrection);

    // Pitch data serialization
    static juce::var pitchDataToJson(const AudioData& audioData);
    static bool pitchDataFromJson(AudioData& audioData, const juce::var& json);
    static juce::var audioBufferToJson(const juce::AudioBuffer<float>& buffer);
    static bool audioBufferFromJson(juce::AudioBuffer<float>& buffer, const juce::var& json);
    static juce::var melSpectrogramToJson(const std::vector<std::vector<float>>& mel);
    static bool melSpectrogramFromJson(std::vector<std::vector<float>>& mel, const juce::var& json);

    // Array helpers (compact string format)
    static juce::String floatArrayToString(const std::vector<float>& arr, int precision = 4);
    static std::vector<float> stringToFloatArray(const juce::String& str);
    static juce::String boolArrayToString(const std::vector<bool>& arr);
    static std::vector<bool> stringToBoolArray(const juce::String& str);

    ProjectSerializer() = delete;
};
