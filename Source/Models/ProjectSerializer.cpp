#include "../Utils/NoteAmplitude.h"
#include "ProjectSerializer.h"
#include "WaveformBlocks.h"
#include "../Utils/AnalysisChannel.h"
#include "../Utils/Constants.h"
#include "../Utils/MelSpectrogram.h"
#include "../Utils/PitchCurveProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace
{
constexpr std::uint32_t kProjectArchiveMagic = 0x504E4152u; // PNAR
constexpr int kRawArchiveVersion = 10;
constexpr int kBlockArchiveVersion = 11;
constexpr int kProjectArchiveHasOriginalWaveform = 1 << 0;
constexpr int kProjectArchiveHasMelSpectrogram = 1 << 1;
constexpr int kProjectArchiveHasRenderedWaveform = 1 << 2;

bool writeString(juce::OutputStream& out, const juce::String& text)
{
    const auto bytes = text.getNumBytesAsUTF8();
    return out.writeInt64(static_cast<juce::int64>(bytes)) &&
           out.write(text.toRawUTF8(), bytes);
}

// JUCE's scalar reads can return zero on EOF. Check both the prefix and the
// minimum payload before treating a zero count as valid or resizing anything.
bool readCount(juce::InputStream& in, juce::int64& count, int bytesPerItem)
{
    if (in.getNumBytesRemaining() < 8)
        return false;
    count = in.readInt64();
    return count >= 0 && count <= std::numeric_limits<int>::max() &&
           count <= in.getNumBytesRemaining() / bytesPerItem;
}

// JUCE parses recursively and accepts text after the first JSON value. Bound
// nesting before parsing and require a single complete metadata object.
bool hasObjectEnvelope(const char* text, size_t length)
{
    char closing[64]{};
    size_t depth = 0;
    bool quoted = false, started = false;
    for (size_t i = 0; i < length; ++i) {
        const char ch = text[i];
        if (quoted) {
            if (ch == '\\')
                ++i;
            else if (ch == '"')
                quoted = false;
            continue;
        }
        if (depth == 0) {
            if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t')
                continue;
            if (started || ch != '{')
                return false;
            started = true;
        }
        if (ch == '"')
            quoted = true;
        else if (ch == '{' || ch == '[') {
            if (depth == sizeof(closing))
                return false;
            closing[depth++] = ch == '{' ? '}' : ']';
        } else if (ch == '}' || ch == ']') {
            if (depth == 0 || closing[--depth] != ch)
                return false;
        } else if (ch == '\'') {
            // JUCE also accepts single-quoted strings. They could hide nested
            // brackets from the double-quoted JSON scanner above.
            return false;
        }
    }
    return started && !quoted && depth == 0;
}

juce::String readString(juce::MemoryInputStream& in)
{
    juce::int64 bytes;
    if (!readCount(in, bytes, 1) || bytes == 0)
        return {};

    const auto* text = static_cast<const char*>(in.getData()) + in.getPosition();
    if (std::memchr(text, 0, static_cast<size_t>(bytes)) ||
        !hasObjectEnvelope(text, static_cast<size_t>(bytes)) ||
        !juce::CharPointer_UTF8::isValidString(text, static_cast<int>(bytes)) ||
        !in.setPosition(in.getPosition() + bytes))
        return {};
    return juce::String::fromUTF8(text, static_cast<int>(bytes));
}

constexpr int maxTimelineFrames = std::numeric_limits<int>::max() / HOP_SIZE;

bool isNumber(const juce::var& value)
{
    return (value.isInt() || value.isInt64() || value.isDouble()) &&
           std::isfinite(static_cast<double>(value));
}

bool integerWithin(const juce::var& value, int lower, int upper)
{
    if (!isNumber(value))
        return false;
    const auto number = static_cast<double>(value);
    return number >= lower && number <= upper && std::trunc(number) == number;
}

enum class MetadataKind { legacyJson, binary, compactBinary };

bool validNumberArray(const juce::var& array, bool pairs)
{
    const auto* values = array.getArray();
    if (!values || values->size() > 2 * maxTimelineFrames ||
        (pairs && (values->size() % 2) != 0))
        return false;
    return std::all_of(values->begin(), values->end(), isNumber);
}

bool validLegacyArrays(const juce::var& json)
{
    for (const auto* key : {"playbackRegionRanges", "replaceRanges", "segmentChunkRanges"}) {
        if (!json.hasProperty(key))
            continue;
        const auto ranges = json.getProperty(key, {});
        if (!ranges.isArray() || ranges.size() > maxTimelineFrames)
            return false;
        for (const auto& pair : *ranges.getArray())
            if (pair.size() != 2 || !validNumberArray(pair, true))
                return false;
    }
    if (json.hasProperty("pitchData")) {
        const auto pitch = json.getProperty("pitchData", {});
        if (!pitch.isObject())
            return false;
        for (const auto* key : {"f0", "rawF0", "cleanedF0", "denseF0", "baseF0", "basePitch",
                                "deltaPitch", "voicedMask", "vadMask"})
            if (pitch.hasProperty(key) && !pitch.getProperty(key, {}).isString())
                return false;
        for (const auto* key : {"voicedMask", "vadMask"}) {
            const auto mask = pitch.getProperty(key, "").toString();
            if (mask.length() > maxTimelineFrames + 1 || !mask.containsOnly("01"))
                return false;
        }
    }
    if (json.hasProperty("segmentDebugChunks")) {
        const auto chunks = json.getProperty("segmentDebugChunks", {});
        if (!chunks.isArray() || chunks.size() > maxTimelineFrames)
            return false;
        juce::int64 total = 0;
        for (const auto& chunk : *chunks.getArray()) {
            if (!chunk.isObject())
                return false;
            if (!chunk.hasProperty("events"))
                continue;
            const auto events = chunk.getProperty("events", {});
            total += events.size();
            if (!events.isArray() || total > maxTimelineFrames)
                return false;
            for (const auto& event : *events.getArray())
                if (!event.isObject())
                    return false;
        }
    }
    return true;
}

bool validArchiveMetadata(const juce::var& metadata, MetadataKind kind)
{
    // Binary audio and mel have their own validated sections. Never let
    // untrusted dimensions in JSON allocate the standalone cache buffers.
    if (!metadata.isObject() ||
        (kind != MetadataKind::legacyJson && (metadata.hasProperty("waveform") ||
         metadata.hasProperty("originalWaveform") || metadata.hasProperty("melSpectrogram"))))
        return false;
    const auto notes = metadata.getProperty("notes", juce::var());
    if ((metadata.hasProperty("notes") && !notes.isArray()) ||
        !integerWithin(metadata.getProperty("formatVersion", 1), 1, ProjectSerializer::FORMAT_VERSION) ||
        !integerWithin(metadata.getProperty("sampleRate", 44100), 0, 768000) ||
        !isNumber(metadata.getProperty("timelineOffsetSeconds", 0.0)))
        return false;
    const double rate = metadata.getProperty("sampleRate", 44100);
    const double offset = metadata.getProperty("timelineOffsetSeconds", 0.0);
    if (kind == MetadataKind::compactBinary && (!metadata.hasProperty("formatVersion") ||
        !notes.isArray() || !metadata.hasProperty("sampleRate") || rate <= 0))
        return false;
    if (std::abs(offset) * (rate > 0 ? rate : 44100) / HOP_SIZE >
            std::numeric_limits<int>::max())
        return false;
    if (kind == MetadataKind::legacyJson && !validLegacyArrays(metadata))
        return false;

    // fromJson can reconstruct missing per-note contours. Bound both a
    // single note and the total, even for malicious overlapping spans.
    juce::int64 totalFrames = 0;
    if (const auto* list = notes.getArray()) {
        if (list->size() > 262144)
            return false;
        for (const auto& note : *list) {
            if (!note.isObject())
                return false;
            if (kind == MetadataKind::legacyJson) {
                for (const auto* key : {"warpAnchors", "alignSourceAnchors", "alignTargetAnchors"})
                    if (note.hasProperty(key) && !validNumberArray(note.getProperty(key, {}), true))
                        return false;
                if (note.hasProperty("unisonSourceDelta") &&
                    !validNumberArray(note.getProperty("unisonSourceDelta", {}), false))
                    return false;
            }
            for (const auto* key : {"startFrame", "endFrame", "srcStartFrame", "srcEndFrame",
                                    "alignSourceStart", "alignSourceEnd", "alignTargetStart", "alignTargetEnd"})
                if (!integerWithin(note.getProperty(key, 0), -maxTimelineFrames, maxTimelineFrames))
                    return false;
            const int start = note.getProperty("startFrame", 0);
            const int end = note.getProperty("endFrame", 0);
            totalFrames += std::max(0, end - start);
            if (totalFrames > 8 * maxTimelineFrames)
                return false;
        }
    }
    return true;
}

void publishProject(Project& destination, Project&& decoded)
{
    const auto shared = destination.getMacroParameters();
    *shared = std::move(*decoded.getMacroParameters());
    decoded.setMacroParameters(shared);
    destination = std::move(decoded);
}

bool writeFloatVector(juce::OutputStream& out, const std::vector<float>& values)
{
    if (!out.writeInt64(static_cast<juce::int64>(values.size())))
        return false;
    if (values.empty())
        return true;
    return out.write(values.data(), values.size() * sizeof(float));
}

bool readFloatVector(juce::InputStream& in, std::vector<float>& values)
{
    juce::int64 count;
    if (!readCount(in, count, sizeof(float)) ||
        count > std::numeric_limits<int>::max() / 4)
        return false;

    values.resize(static_cast<size_t>(count));
    if (values.empty())
        return true;

    const auto bytes = static_cast<int>(values.size() * sizeof(float));
    return in.read(values.data(), bytes) == bytes;
}

bool writeBoolVector(juce::OutputStream& out, const std::vector<bool>& values)
{
    if (!out.writeInt64(static_cast<juce::int64>(values.size())))
        return false;

    for (bool value : values)
        if (!out.writeByte(value ? 1 : 0))
            return false;
    return true;
}

bool readBoolVector(juce::InputStream& in, std::vector<bool>& values)
{
    juce::int64 count;
    if (!readCount(in, count, 1))
        return false;

    values.assign(static_cast<size_t>(count), false);
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = in.readByte() != 0;
    return true;
}

bool writeAudioBuffer(juce::OutputStream& out,
                      const juce::AudioBuffer<float>& buffer)
{
    if (!out.writeInt(buffer.getNumChannels()) ||
        !out.writeInt(buffer.getNumSamples()))
        return false;

    const auto bytes = static_cast<size_t>(buffer.getNumSamples()) *
                       sizeof(float);
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        if (bytes > 0 && !out.write(buffer.getReadPointer(ch), bytes))
            return false;
    return true;
}

bool readAudioBuffer(juce::InputStream& in, juce::AudioBuffer<float>& buffer)
{
    if (in.getNumBytesRemaining() < 8)
        return false;
    const int channels = in.readInt();
    const int samples = in.readInt();
    if (channels < 0 || channels > 256 || samples < 0 ||
        (channels == 0 && samples != 0))
        return false;

    const auto bytes = static_cast<juce::int64>(samples) *
                       static_cast<juce::int64>(sizeof(float));
    const auto remaining = in.getTotalLength() - in.getPosition();
    if (bytes > std::numeric_limits<int>::max() ||
        (bytes > 0 && remaining >= 0 && channels > remaining / bytes))
        return false;

    buffer.setSize(channels, samples, false, false, true);
    for (int ch = 0; ch < channels; ++ch)
        if (bytes > 0 &&
            in.read(buffer.getWritePointer(ch), static_cast<int>(bytes)) !=
                static_cast<int>(bytes))
            return false;
    return true;
}

bool readMel(juce::InputStream& in, std::vector<std::vector<float>>& mel)
{
    juce::int64 frames;
    if (!readCount(in, frames, 8))
        return false;

    mel.resize(static_cast<size_t>(frames));
    for (auto& frame : mel)
        if (!readFloatVector(in, frame))
            return false;
    return true;
}
} // namespace

bool ProjectSerializer::saveToFile(const Project& project, const juce::File& file) {
    // A .pitchnet document is self-contained: retain its rendered waveform and
    // analysis caches so it can reopen without the original source audio.
    auto json = toJson(project, true, true);
    auto jsonString = juce::JSON::toString(json, true); // Pretty print

    return file.replaceWithText(jsonString);
}

bool ProjectSerializer::loadFromFile(Project& project, const juce::File& file) {
    return fromLegacyJson(project, file.loadFileAsString());
}

juce::var ProjectSerializer::parseLegacyObject(const void* data, size_t sizeInBytes)
{
    if (!data || sizeInBytes == 0 ||
        sizeInBytes > static_cast<size_t>(std::numeric_limits<int>::max()))
        return {};
    const auto* text = static_cast<const char*>(data);
    if (text[sizeInBytes - 1] == 0)
        --sizeInBytes; // Some host versions included the string terminator.
    if (sizeInBytes >= 3 && std::memcmp(text, "\xef\xbb\xbf", 3) == 0) {
        text += 3;
        sizeInBytes -= 3;
    }
    if (sizeInBytes == 0 || std::memchr(text, 0, sizeInBytes) ||
        !hasObjectEnvelope(text, sizeInBytes) ||
        !juce::CharPointer_UTF8::isValidString(text, static_cast<int>(sizeInBytes)))
        return {};
    return juce::JSON::parse(juce::String::fromUTF8(text, static_cast<int>(sizeInBytes)));
}

bool ProjectSerializer::fromLegacyJson(Project& destination, const void* data, size_t sizeInBytes)
{
    return fromLegacyJson(destination, parseLegacyObject(data, sizeInBytes));
}

bool ProjectSerializer::fromLegacyJson(Project& destination, const juce::String& text)
{
    // Already decoded by JUCE. Avoid another copy of a potentially large backup.
    if (!hasObjectEnvelope(text.toRawUTF8(), text.getNumBytesAsUTF8()))
        return false;
    return fromLegacyJson(destination, juce::JSON::parse(text));
}

bool ProjectSerializer::fromLegacyJson(Project& destination, const juce::var& json)
{
    const auto shared = destination.getMacroParameters();
    if (!shared || !json.isObject())
        return false;
    Project decoded;
    decoded.setMacroParameters(std::make_shared<MacroParameters>(*shared));
    if (!fromJson(decoded, json))
        return false;
    publishProject(destination, std::move(decoded));
    return true;
}

juce::var ProjectSerializer::toJson(const Project& project,
                                    bool includeAnalysisCache,
                                    bool includePitchData) {
    auto* obj = new juce::DynamicObject();

    // Metadata
    obj->setProperty("formatVersion", FORMAT_VERSION);
    obj->setProperty("name", project.getName());
    obj->setProperty("audioPath", project.getFilePath().getFullPathName());
    obj->setProperty("audioSha256", project.getAudioSha256());

    obj->setProperty("uiWidth", project.uiWidth);
    obj->setProperty("uiHeight", project.uiHeight);
    obj->setProperty("thumbnailVisible", project.thumbnailVisible);

    // Audio settings
    obj->setProperty("sampleRate", project.getAudioData().sampleRate);
    obj->setProperty("timelineOffsetSeconds",
                     project.getAudioData().timelineOffsetSeconds);
    juce::Array<juce::var> regionRanges;
    for (const auto &[start, end] :
         project.getAudioData().playbackRegionRanges) {
        juce::Array<juce::var> range;
        range.add(start);
        range.add(end);
        regionRanges.add(range);
    }
    obj->setProperty("playbackRegionRanges", regionRanges);

    // Global parameters
    obj->setProperty("globalPitchOffset", project.getGlobalPitchOffset());
    obj->setProperty("formantShift", project.getFormantShift());
    obj->setProperty("volume", project.getVolume());
    obj->setProperty("pitchCenter", project.getPitchCenter());
    obj->setProperty("scaleMode", static_cast<int>(project.getScaleMode()));
    obj->setProperty("preferredScaleMode",
                     static_cast<int>(project.getRegionKeyMode()));
    obj->setProperty("scaleRootNote", project.getRegionKeyRoot());
    obj->setProperty("detectedKeyRoot", project.getDetectedScaleRootNote());
    obj->setProperty("detectedKeyMode", static_cast<int>(project.getDetectedScaleMode()));
    obj->setProperty("useProjectKey", project.getUseProjectKey());
    obj->setProperty("projectKeyRoot", project.getProjectKeyRoot());
    obj->setProperty("projectKeyMode", static_cast<int>(project.getProjectKeyMode()));
    obj->setProperty("projectKeyInitialized", project.getMacroParameters()->projectKeyInitialized);
    obj->setProperty("pitchReferenceHz", project.getPitchReferenceHz());
    {
        // Shared by every track: the custom scale and the key changes.
        const auto& shared = *project.getMacroParameters();
        auto* custom = new juce::DynamicObject();
        custom->setProperty("name", shared.customScale.name);
        juce::Array<juce::var> used, cents;
        for (int i = 0; i < 12; ++i) {
            used.add(shared.customScale.used[static_cast<size_t>(i)]);
            cents.add(shared.customScale.cents[static_cast<size_t>(i)]);
        }
        custom->setProperty("used", used);
        custom->setProperty("cents", cents);
        obj->setProperty("customScale", juce::var(custom));
        juce::Array<juce::var> markers;
        for (const auto& marker : shared.keyMarkers) {
            auto* m = new juce::DynamicObject();
            m->setProperty("seconds", marker.seconds);
            m->setProperty("root", marker.root);
            m->setProperty("mode", static_cast<int>(marker.mode));
            markers.add(juce::var(m));
        }
        obj->setProperty("keyMarkers", markers);
    }
    obj->setProperty("snapToSemitones", project.getSnapToSemitones());
    obj->setProperty("dragSnapMode",
                     static_cast<int>(project.getDragSnapMode()));
    obj->setProperty("timelineDisplayMode",
                     static_cast<int>(project.getTimelineDisplayMode()));
    obj->setProperty("timelineBeatNumerator", project.getTimelineBeatNumerator());
    obj->setProperty("timelineBeatDenominator", project.getTimelineBeatDenominator());
    obj->setProperty("timelineTempoBpm", project.getTimelineTempoBpm());
    obj->setProperty("timelineGridDivision",
                     static_cast<int>(project.getTimelineGridDivision()));
    obj->setProperty("timelineSnapCycle", project.getTimelineSnapCycle());

    // Loop range
    const auto& loopRange = project.getLoopRange();
    auto* loopObj = new juce::DynamicObject();
    loopObj->setProperty("enabled", loopRange.enabled);
    loopObj->setProperty("start", loopRange.startSeconds);
    loopObj->setProperty("end", loopRange.endSeconds);
    obj->setProperty("loop", juce::var(loopObj));

    juce::Array<juce::var> replaceArray;
    for (const auto& range : project.getReplaceRanges()) {
        juce::Array<juce::var> pair;
        pair.add(range.first);
        pair.add(range.second);
        replaceArray.add(juce::var(pair));
    }
    obj->setProperty("replaceRanges", replaceArray);
    if (project.hasSingleCapture())
        obj->setProperty("singleCapture", true);

    if (const auto& group = project.getDoubleGroup(); group.id.isNotEmpty()) {
        auto* g = new juce::DynamicObject();
        g->setProperty("id", group.id);
        g->setProperty("role", group.role);
        g->setProperty("unisonOn", group.unisonOn);
        g->setProperty("unisonStrength", group.unisonStrength);
        g->setProperty("timingOn", group.timingOn);
        g->setProperty("timingStrength", group.timingStrength);
        obj->setProperty("doubleGroup", juce::var(g));
    }

    // Notes array
    juce::Array<juce::var> notesArray;
    for (const auto& note : project.getNotes()) {
        notesArray.add(noteToJson(note, includeAnalysisCache,
                                  includePitchData));
    }
    obj->setProperty("notes", notesArray);

    if (includePitchData)
        obj->setProperty("pitchData", pitchDataToJson(project.getAudioData()));
    if (includeAnalysisCache) {
        obj->setProperty("waveform", audioBufferToJson(project.getAudioData().waveform));
        obj->setProperty("originalWaveform",
                         audioBufferToJson(project.getAudioData().originalWaveform));
        obj->setProperty("melSpectrogram",
                         melSpectrogramToJson(project.getAudioData().melSpectrogram));
    }

    juce::Array<juce::var> segmentRanges;
    for (const auto& range : project.getAudioData().segmentChunkRanges) {
        juce::Array<juce::var> rangeArray;
        rangeArray.add(range.first);
        rangeArray.add(range.second);
        segmentRanges.add(rangeArray);
    }
    obj->setProperty("segmentChunkRanges", segmentRanges);

    if (includeAnalysisCache) {
        juce::Array<juce::var> debugChunks;
        for (const auto& chunk : project.getAudioData().segmentDebugChunks) {
            auto* chunkObj = new juce::DynamicObject();
            chunkObj->setProperty("chunkIndex", chunk.chunkIndex);
            chunkObj->setProperty("startFrame", chunk.startFrame);
            chunkObj->setProperty("endFrame", chunk.endFrame);
            chunkObj->setProperty("shortRestThreshold", chunk.shortRestThreshold);
            juce::Array<juce::var> events;
            for (const auto& event : chunk.events) {
                auto* eventObj = new juce::DynamicObject();
                eventObj->setProperty("startFrame", event.startFrame);
                eventObj->setProperty("endFrame", event.endFrame);
                eventObj->setProperty("attachedStartFrame", event.attachedStartFrame);
                eventObj->setProperty("midiNote", event.midiNote);
                eventObj->setProperty("isRest", event.isRest);
                eventObj->setProperty("durationSeconds", event.durationSeconds);
                eventObj->setProperty("durationFrames", event.durationFrames);
                events.add(juce::var(eventObj));
            }
            chunkObj->setProperty("events", events);
            debugChunks.add(juce::var(chunkObj));
        }
        obj->setProperty("segmentDebugChunks", debugChunks);
    }

    return juce::var(obj);
}

bool ProjectSerializer::fromJson(Project& project, const juce::var& json) {
    return validArchiveMetadata(json, MetadataKind::legacyJson) && applyJson(project, json);
}

bool ProjectSerializer::applyJson(Project& project, const juce::var& json) {
    // Public fromJson also updates live editor metadata. Decode optional
    // payloads first and preserve existing audio when those keys are absent.
    juce::AudioBuffer<float> waveform, original;
    std::vector<std::vector<float>> mel;
    if ((json.hasProperty("waveform") &&
         !audioBufferFromJson(waveform, json.getProperty("waveform", {}))) ||
        (json.hasProperty("originalWaveform") &&
         !audioBufferFromJson(original, json.getProperty("originalWaveform", {}))) ||
        (json.hasProperty("melSpectrogram") &&
         !melSpectrogramFromJson(mel, json.getProperty("melSpectrogram", {}))))
        return false;

    // Metadata
    project.setName(json.getProperty("name", "Untitled").toString());
    project.setFilePath(juce::File(json.getProperty("audioPath", "").toString()));
    project.setAudioSha256(json.getProperty("audioSha256", "").toString());

    project.uiWidth = juce::jlimit(0, 16384, static_cast<int>(json.getProperty("uiWidth", 0)));
    project.uiHeight = juce::jlimit(0, 16384, static_cast<int>(json.getProperty("uiHeight", 0)));
    project.thumbnailVisible = static_cast<bool>(json.getProperty("thumbnailVisible", false));

    // Audio settings
    auto& audioData = project.getAudioData();
    audioData.sampleRate = json.getProperty("sampleRate", 44100);
    audioData.timelineOffsetSeconds =
        static_cast<double>(json.getProperty("timelineOffsetSeconds", 0.0));
    audioData.playbackRegionRanges.clear();
    if (auto *ranges = json.getProperty("playbackRegionRanges", juce::var())
                           .getArray()) {
        for (const auto &rangeVar : *ranges) {
            if (auto *range = rangeVar.getArray(); range && range->size() >= 2)
                audioData.playbackRegionRanges.emplace_back(
                    static_cast<double>((*range)[0]),
                    static_cast<double>((*range)[1]));
        }
    }

    // Load the stored region key before resolving inheritance.
    project.setUseProjectKey(false);
    // Global parameters
    project.setGlobalPitchOffset(static_cast<float>(json.getProperty("globalPitchOffset", 0.0)));
    project.setFormantShift(static_cast<float>(json.getProperty("formantShift", 0.0)));
    project.setVolume(static_cast<float>(json.getProperty("volume", 0.0)));
    project.setPitchCenter(static_cast<float>(json.getProperty("pitchCenter", 0.0)));
    {
        const int scaleModeValue = static_cast<int>(json.getProperty(
            "scaleMode", static_cast<int>(ScaleMode::Chromatic)));
        if ((scaleModeValue >= static_cast<int>(ScaleMode::Chromatic) &&
             scaleModeValue <= static_cast<int>(ScaleMode::WholeTone)) ||
            scaleModeValue == static_cast<int>(ScaleMode::Custom))
            project.setScaleMode(static_cast<ScaleMode>(scaleModeValue));
        else
            project.setScaleMode(ScaleMode::Chromatic);
    }
    {
        const ScaleMode activeMode = project.getScaleMode();
        const ScaleMode preferredDefault =
            activeMode != ScaleMode::Chromatic ? activeMode : ScaleMode::Major;
        const int preferredModeValue = static_cast<int>(json.getProperty(
            "preferredScaleMode", static_cast<int>(preferredDefault)));
        if ((preferredModeValue >= static_cast<int>(ScaleMode::Major) &&
             preferredModeValue <= static_cast<int>(ScaleMode::WholeTone)) ||
            preferredModeValue == static_cast<int>(ScaleMode::Custom))
            project.setPreferredScaleMode(
                static_cast<ScaleMode>(preferredModeValue));
    }
    project.setScaleRootNote(static_cast<int>(json.getProperty("scaleRootNote", 0)));
    project.setProjectKey(static_cast<int>(json.getProperty("projectKeyRoot", project.getRegionKeyRoot())),
        static_cast<ScaleMode>(static_cast<int>(json.getProperty("projectKeyMode", static_cast<int>(project.getRegionKeyMode())))));
    project.getMacroParameters()->projectKeyInitialized = static_cast<bool>(json.getProperty("projectKeyInitialized", true));
    const int detectedMode = static_cast<int>(json.getProperty("detectedKeyMode", static_cast<int>(project.getRegionKeyMode())));
    project.setDetectedKey(static_cast<int>(json.getProperty("detectedKeyRoot", project.getRegionKeyRoot())),
        detectedMode >= static_cast<int>(ScaleMode::Major) && detectedMode <= static_cast<int>(ScaleMode::WholeTone)
            ? static_cast<ScaleMode>(detectedMode) : ScaleMode::Major);
    project.setUseProjectKey(static_cast<bool>(json.getProperty("useProjectKey", true)));
    project.setPitchReferenceHz(static_cast<int>(json.getProperty("pitchReferenceHz", 440)));
    {
        auto& shared = *project.getMacroParameters();
        const auto custom = json.getProperty("customScale", juce::var());
        if (custom.isObject()) {
            shared.customScale.name = custom.getProperty("name", "").toString();
            const auto* used = custom.getProperty("used", juce::var()).getArray();
            const auto* cents = custom.getProperty("cents", juce::var()).getArray();
            for (int i = 0; i < 12; ++i) {
                if (used != nullptr && i < used->size())
                    shared.customScale.used[static_cast<size_t>(i)] = static_cast<bool>((*used)[i]);
                if (cents != nullptr && i < cents->size())
                    shared.customScale.cents[static_cast<size_t>(i)] =
                        juce::jlimit(-50.0f, 50.0f, static_cast<float>(static_cast<double>((*cents)[i])));
            }
        }
        if (const auto* markers = json.getProperty("keyMarkers", juce::var()).getArray()) {
            shared.keyMarkers.clear();
            for (const auto& item : *markers) {
                KeyMarker marker;
                marker.seconds = static_cast<double>(item.getProperty("seconds", 0.0));
                marker.root = juce::jlimit(0, 11, static_cast<int>(item.getProperty("root", 0)));
                const int mode = static_cast<int>(item.getProperty("mode", 1));
                marker.mode = (mode >= static_cast<int>(ScaleMode::Major) &&
                               mode <= static_cast<int>(ScaleMode::WholeTone)) ||
                                      mode == static_cast<int>(ScaleMode::Custom)
                                  ? static_cast<ScaleMode>(mode) : ScaleMode::Major;
                shared.keyMarkers.push_back(marker);
            }
            std::sort(shared.keyMarkers.begin(), shared.keyMarkers.end(),
                      [](const KeyMarker& a, const KeyMarker& b) { return a.seconds < b.seconds; });
        }
    }
    project.setSnapToSemitones(static_cast<bool>(
        json.getProperty("snapToSemitones", false)));
    {
        const int dragSnapModeValue = static_cast<int>(json.getProperty(
            "dragSnapMode", static_cast<int>(DragSnapMode::Chromatic)));
        if (dragSnapModeValue >= static_cast<int>(DragSnapMode::Chromatic) &&
            dragSnapModeValue <= static_cast<int>(DragSnapMode::Scale))
            project.setDragSnapMode(
                static_cast<DragSnapMode>(dragSnapModeValue));
        else
            project.setDragSnapMode(DragSnapMode::Chromatic);
    }
    {
        const int modeValue = static_cast<int>(json.getProperty(
            "timelineDisplayMode", static_cast<int>(TimelineDisplayMode::Beats)));
        if (modeValue >= static_cast<int>(TimelineDisplayMode::Beats) &&
            modeValue <= static_cast<int>(TimelineDisplayMode::Time))
            project.setTimelineDisplayMode(static_cast<TimelineDisplayMode>(modeValue));
        else
            project.setTimelineDisplayMode(TimelineDisplayMode::Beats);
    }
    project.setTimelineBeatSignature(
        static_cast<int>(json.getProperty("timelineBeatNumerator", 4)),
        static_cast<int>(json.getProperty("timelineBeatDenominator", 4)));
    project.setTimelineTempoBpm(
        static_cast<double>(json.getProperty("timelineTempoBpm", 120.0)));
    {
        const int gridValue = static_cast<int>(json.getProperty(
            "timelineGridDivision", static_cast<int>(TimelineGridDivision::Quarter)));
        switch (gridValue)
        {
            case static_cast<int>(TimelineGridDivision::Whole):
            case static_cast<int>(TimelineGridDivision::Half):
            case static_cast<int>(TimelineGridDivision::Quarter):
            case static_cast<int>(TimelineGridDivision::Eighth):
            case static_cast<int>(TimelineGridDivision::Sixteenth):
            case static_cast<int>(TimelineGridDivision::ThirtySecond):
                project.setTimelineGridDivision(static_cast<TimelineGridDivision>(gridValue));
                break;
            default:
                project.setTimelineGridDivision(TimelineGridDivision::Quarter);
                break;
        }
    }
    project.setTimelineSnapCycle(static_cast<bool>(
        json.getProperty("timelineSnapCycle", false)));

    // Loop range
    auto loopVar = json.getProperty("loop", juce::var());
    if (loopVar.isObject()) {
        const double loopStart = loopVar.getProperty("start", 0.0);
        const double loopEnd = loopVar.getProperty("end", 0.0);
        project.setLoopRange(loopStart, loopEnd);
        project.setLoopEnabled(loopVar.getProperty("enabled", false));
    }

    // Legacy replacement ranges may combine several captures into one range.
    project.setSingleCapture(static_cast<bool>(json.getProperty("singleCapture", false)));
    {
        std::vector<std::pair<double, double>> ranges;
        if (const auto* list = json.getProperty("replaceRanges", juce::var()).getArray())
            for (const auto& item : *list)
                if (const auto* pair = item.getArray(); pair != nullptr && pair->size() == 2)
                    ranges.emplace_back(static_cast<double>((*pair)[0]),
                                        static_cast<double>((*pair)[1]));
        project.setReplaceRanges(std::move(ranges));
    }

    if (const auto groupVar = json.getProperty("doubleGroup", juce::var()); groupVar.isObject()) {
        Project::DoubleGroup group;
        group.id = groupVar.getProperty("id", "").toString();
        group.role = groupVar.getProperty("role", 0);
        group.unisonOn = groupVar.getProperty("unisonOn", false);
        group.unisonStrength = static_cast<float>(groupVar.getProperty("unisonStrength", 1.0));
        group.timingOn = groupVar.getProperty("timingOn", false);
        group.timingStrength = static_cast<float>(groupVar.getProperty("timingStrength", 1.0));
        project.setDoubleGroup(group);
    }

    // Notes
    project.clearNotes();
    auto notesVar = json.getProperty("notes", juce::var());
    if (notesVar.isArray()) {
        for (int i = 0; i < notesVar.size(); ++i) {
            Note note;
            if (noteFromJson(note, notesVar[i],
                             project.getPitchCenter() > 0.0001f)) {
                project.addNote(std::move(note));
            }
        }
    }

    // Pitch data
    auto pitchDataVar = json.getProperty("pitchData", juce::var());
    if (pitchDataVar.isObject()) {
        pitchDataFromJson(audioData, pitchDataVar);
    }
    if (json.hasProperty("waveform"))
        audioData.waveform = std::move(waveform);
    if (json.hasProperty("originalWaveform")) {
        audioData.originalWaveform = std::move(original);
        audioData.deferredMel.reset();
    }
    if (json.hasProperty("melSpectrogram")) {
        audioData.melSpectrogram = std::move(mel);
        audioData.deferredMel.reset();
    }
    audioData.segmentChunkRanges.clear();
    if (auto *ranges = json.getProperty("segmentChunkRanges", juce::var())
                           .getArray()) {
        for (const auto& rangeVar : *ranges) {
            if (auto *range = rangeVar.getArray(); range && range->size() >= 2)
                audioData.segmentChunkRanges.emplace_back(
                    static_cast<int>((*range)[0]),
                    static_cast<int>((*range)[1]));
        }
    }
    audioData.segmentDebugChunks.clear();
    if (auto *chunks = json.getProperty("segmentDebugChunks", juce::var())
                           .getArray()) {
        for (const auto& chunkVar : *chunks) {
            if (!chunkVar.isObject())
                continue;
            AudioData::SegmentDebugChunk chunk;
            chunk.chunkIndex = static_cast<int>(chunkVar.getProperty("chunkIndex", 0));
            chunk.startFrame = static_cast<int>(chunkVar.getProperty("startFrame", 0));
            chunk.endFrame = static_cast<int>(chunkVar.getProperty("endFrame", 0));
            chunk.shortRestThreshold =
                static_cast<int>(chunkVar.getProperty("shortRestThreshold", 0));
            if (auto *events = chunkVar.getProperty("events", juce::var())
                                   .getArray()) {
                for (const auto& eventVar : *events) {
                    if (!eventVar.isObject())
                        continue;
                    AudioData::SegmentDebugEvent event;
                    event.startFrame = static_cast<int>(eventVar.getProperty("startFrame", 0));
                    event.endFrame = static_cast<int>(eventVar.getProperty("endFrame", 0));
                    event.attachedStartFrame =
                        static_cast<int>(eventVar.getProperty("attachedStartFrame", 0));
                    event.midiNote =
                        static_cast<float>(eventVar.getProperty("midiNote", 0.0));
                    event.isRest =
                        static_cast<bool>(eventVar.getProperty("isRest", false));
                    event.durationSeconds =
                        static_cast<float>(eventVar.getProperty("durationSeconds", 0.0));
                    event.durationFrames =
                        static_cast<int>(eventVar.getProperty("durationFrames", 0));
                    chunk.events.push_back(event);
                }
            }
            audioData.segmentDebugChunks.push_back(std::move(chunk));
        }
    }

    if (audioData.originalWaveform.getNumSamples() > 0)
        for (auto& note : project.getNotes())
            NoteAmplitude::update(note, audioData);

    // Rebuild curves if needed
    if (!audioData.f0.empty() && (audioData.basePitch.empty() || audioData.deltaPitch.empty())) {
        PitchCurveProcessor::rebuildCurvesFromSource(project, audioData.f0);
    }

    // Ensure every note has originalDeltaPitch populated.
    // The serializer may not have persisted it (older format), or
    // rebuildCurvesFromSource was skipped because basePitch/deltaPitch
    // were already loaded from the file.  Extract from global deltaPitch
    // so that rebuildBaseFromNotes() can resample correctly instead of
    // producing zero delta.
    {
        const int totalFrames = static_cast<int>(audioData.deltaPitch.size());
        for (auto& note : project.getNotes())
        {
            if (note.isRest() || note.hasOriginalDeltaPitch())
                continue;

            const int startFrame = note.getStartFrame();
            const int endFrame = note.getEndFrame();
            const int numFrames = endFrame - startFrame;
            if (numFrames <= 0)
                continue;

            std::vector<float> origDelta(static_cast<size_t>(numFrames));
            for (int i = 0; i < numFrames; ++i)
            {
                const int globalIdx = startFrame + i;
                if (globalIdx >= 0 && globalIdx < totalFrames)
                    origDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(globalIdx)];
            }
            note.setOriginalDeltaPitch(std::move(origDelta));
        }
    }

    project.setModified(false);
    return true;
}

bool ProjectSerializer::toBinaryArchive(const Project& project,
                                        juce::MemoryBlock& destData,
                                        BinaryArchiveMode mode)
{
    destData.setSize(0);
    juce::MemoryOutputStream out(destData, false);
    return toBinaryArchive(project, out, mode);
}

bool ProjectSerializer::toBinaryArchive(const Project& project,
                                        juce::OutputStream& out,
                                        BinaryArchiveMode mode)
{
    return toBinaryArchive(project, out, mode,
                          juce::JSON::toString(toJson(project, false, false), false));
}

namespace
{
bool writeArchive(const Project& project, juce::OutputStream& out,
                  ProjectSerializer::BinaryArchiveMode mode,
                  const juce::String& metadataJson, const AudioData& source,
                  const WaveformBlocks* blocks)
{
    const auto& audioData = project.getAudioData();
    const bool includeSourceDerivedData =
        mode != ProjectSerializer::BinaryArchiveMode::hostBackedARA;
    // The mel spectrogram is a pure function of originalWaveform, so v10+
    // archives omit it (~8MB for a 3 minute take) and rebuild it on load.
    const int archiveFlags =
        includeSourceDerivedData
            ? kProjectArchiveHasOriginalWaveform |
                  kProjectArchiveHasRenderedWaveform
            : 0;

    if (!out.writeInt(static_cast<int>(kProjectArchiveMagic)) ||
        !out.writeInt(blocks ? kBlockArchiveVersion : kRawArchiveVersion) ||
        !out.writeInt(archiveFlags) ||
        !writeString(out, metadataJson))
        return false;

    if (blocks) {
        if (!blocks->write(out, source.originalWaveform, source.waveform))
            return false;
    } else if (includeSourceDerivedData &&
               (!writeAudioBuffer(out, source.waveform) ||
                !writeAudioBuffer(out, source.originalWaveform))) {
        return false;
    }

    if (!writeFloatVector(out, audioData.f0) ||
        !writeFloatVector(out, audioData.rawF0) ||
        !writeFloatVector(out, audioData.cleanedF0) ||
        !writeFloatVector(out, audioData.denseF0) ||
        !writeFloatVector(out, audioData.baseF0) ||
        !writeFloatVector(out, audioData.basePitch) ||
        !writeFloatVector(out, audioData.deltaPitch) ||
        !writeBoolVector(out, audioData.voicedMask) ||
        !writeBoolVector(out, audioData.vadMask))
        return false;

    if (!out.writeInt64(
            static_cast<juce::int64>(source.segmentDebugChunks.size())))
        return false;
    for (const auto& chunk : source.segmentDebugChunks) {
        if (!out.writeInt(chunk.chunkIndex) ||
            !out.writeInt(chunk.startFrame) ||
            !out.writeInt(chunk.endFrame) ||
            !out.writeInt(chunk.shortRestThreshold) ||
            !out.writeInt64(static_cast<juce::int64>(chunk.events.size())))
            return false;

        for (const auto& event : chunk.events) {
            if (!out.writeInt(event.startFrame) ||
                !out.writeInt(event.endFrame) ||
                !out.writeInt(event.attachedStartFrame) ||
                !out.writeFloat(event.midiNote) ||
                !out.writeBool(event.isRest) ||
                !out.writeFloat(event.durationSeconds) ||
                !out.writeInt(event.durationFrames))
                return false;
        }
    }

    const auto& notes = project.getNotes();
    if (!out.writeInt64(static_cast<juce::int64>(notes.size())))
        return false;
    for (const auto& note : notes) {
        if (!writeFloatVector(out, note.getOriginalDeltaPitch()) ||
            !writeFloatVector(out, note.getDeltaPitch()) ||
            !writeFloatVector(out, note.getBakedDeltaPitch()) ||
            !writeFloatVector(out, note.getF0Values()))
            return false;
    }

    return true;
}
} // namespace

bool ProjectSerializer::toBinaryArchive(const Project& project,
                                        juce::OutputStream& out,
                                        BinaryArchiveMode mode,
                                        const juce::String& metadataJson,
                                        const AudioData* waveformSource)
{
    // A plug-in save during synthesis supplies frozen edit curves plus the
    // last complete waveform for this same take. Never read the worker's audio.
    const auto& source = waveformSource ? *waveformSource : project.getAudioData();
    WaveformBlocks blocks;
    const bool compact = mode == BinaryArchiveMode::compactSelfContained &&
                         blocks.plan(source.originalWaveform, source.waveform);
    return writeArchive(project, out, mode, metadataJson, source, compact ? &blocks : nullptr);
}

bool ProjectSerializer::WaveformPlanCache::matches(
    const std::shared_ptr<const Project>& snapshot) const noexcept
{
    // Compare both the shared owner and the pointee. Aliasing shared_ptrs may
    // refer to different projects, and an allocator can reuse a dead address.
    return snapshot && !source.owner_before(snapshot) && !snapshot.owner_before(source) &&
           source.lock() == snapshot;
}

bool ProjectSerializer::toBinaryArchive(const std::shared_ptr<const Project>& snapshot,
                                        juce::MemoryOutputStream& out,
                                        BinaryArchiveMode mode,
                                        const juce::String& metadataJson,
                                        WaveformPlanCache& cache)
{
    if (!snapshot)
        return false;
    if (mode != BinaryArchiveMode::compactSelfContained)
        return toBinaryArchive(*snapshot, out, mode, metadataJson);

    const auto& source = snapshot->getAudioData();
    const auto start = static_cast<size_t>(out.getPosition());
    const auto metadataBytes = metadataJson.getNumBytesAsUTF8();
    if (!cache.matches(snapshot)) {
        auto blocks = std::make_shared<WaveformBlocks>();
        if (!blocks->plan(source.originalWaveform, source.waveform))
            blocks.reset(); // Cache the v10 fallback decision as well.
        cache.source = snapshot;
        cache.blocks = std::move(blocks);
        cache.payloadBytes = 0;
    } else if (cache.blocks && cache.payloadBytes > 0) {
        // Only the metadata can change for this exact snapshot. Use the
        // previous successful write as the size oracle, including a host
        // prefix if present. JUCE reserves one extra byte for a terminator.
        const auto available = std::numeric_limits<size_t>::max() - start;
        if (metadataBytes < available && cache.payloadBytes < available - metadataBytes)
            out.preallocate(start + metadataBytes + cache.payloadBytes);
    }

    if (!writeArchive(*snapshot, out, mode, metadataJson, source, cache.blocks.get()))
        return false;
    cache.payloadBytes = static_cast<size_t>(out.getPosition()) - start - metadataBytes;
    return true;
}

bool ProjectSerializer::fromBinaryArchive(Project& destination, const void* data,
                                          size_t sizeInBytes, MelRestore mel)
{
    if (!data || sizeInBytes < 8 ||
        sizeInBytes > static_cast<size_t>(std::numeric_limits<juce::int64>::max()))
        return false;

    juce::MemoryInputStream in(data, sizeInBytes, false);
    if (static_cast<std::uint32_t>(in.readInt()) != kProjectArchiveMagic)
        return false;
    const int archiveVersion = in.readInt();
    if (archiveVersion < 1 || archiveVersion > kBlockArchiveVersion)
        return false;

    const int archiveFlags =
        archiveVersion >= 4 ? in.readInt() : kProjectArchiveHasOriginalWaveform;
    const bool compact = archiveVersion == kBlockArchiveVersion;
    if (compact && archiveFlags != (kProjectArchiveHasOriginalWaveform |
                                    kProjectArchiveHasRenderedWaveform))
        return false;
    const bool hasOriginalWaveform =
        (archiveFlags & kProjectArchiveHasOriginalWaveform) != 0;
    // Versions before 7 always stored the rendered project waveform.
    const bool hasRenderedWaveform =
        archiveVersion < 7 ||
        (archiveFlags & kProjectArchiveHasRenderedWaveform) != 0;
    // Versions before 6 always stored the global mel spectrogram, including
    // host-backed archives that omitted only originalWaveform.
    const bool hasMelSpectrogram =
        archiveVersion < 6 ||
        (archiveFlags & kProjectArchiveHasMelSpectrogram) != 0;

    // A truncated archive must leave the caller's project and any linked
    // tracks untouched. Stage even the shared macro settings until success.
    const auto shared = destination.getMacroParameters();
    if (!shared)
        return false;
    Project project;
    project.setMacroParameters(std::make_shared<MacroParameters>(*shared));
    {
        const auto metadata = juce::JSON::parse(readString(in));
        const auto kind = compact ? MetadataKind::compactBinary : MetadataKind::binary;
        if (!validArchiveMetadata(metadata, kind) || !applyJson(project, metadata))
            return false;
    }

    auto& audioData = project.getAudioData();
    WaveformBlocks blocks;
    if (compact) {
        if (!blocks.readLayout(in))
            return false;
    } else if ((hasRenderedWaveform && !readAudioBuffer(in, audioData.waveform)) ||
               (hasOriginalWaveform && !readAudioBuffer(in, audioData.originalWaveform))) {
        return false;
    }
    if (!readFloatVector(in, audioData.f0))
        return false;

    if (archiveVersion >= 3) {
        if (!readFloatVector(in, audioData.rawF0) ||
            !readFloatVector(in, audioData.cleanedF0) ||
            !readFloatVector(in, audioData.denseF0))
            return false;
    } else {
        // A reused project must not inherit another recording's analysis.
        audioData.rawF0.clear();
        audioData.cleanedF0.clear();
        audioData.denseF0.clear();
    }

    if (!readFloatVector(in, audioData.baseF0) ||
        !readFloatVector(in, audioData.basePitch) ||
        !readFloatVector(in, audioData.deltaPitch) ||
        !readBoolVector(in, audioData.voicedMask) ||
        !readBoolVector(in, audioData.vadMask))
        return false;
    if (hasMelSpectrogram) {
        if (!readMel(in, audioData.melSpectrogram))
            return false;
        // Archives before v10 stored mel framed half a hop early (see
        // MelSpectrogram::compute). Drop it when the source is here, so the
        // rebuild below reframes it instead of keeping the late attacks.
        if (archiveVersion < 10 && hasOriginalWaveform)
            audioData.melSpectrogram.clear();
    } else {
        audioData.melSpectrogram.clear();
    }

    juce::int64 debugChunkCount;
    if (!readCount(in, debugChunkCount, 24)) // four ints and the event count
        return false;
    audioData.segmentDebugChunks.clear();
    audioData.segmentDebugChunks.reserve(static_cast<size_t>(debugChunkCount));
    for (juce::int64 i = 0; i < debugChunkCount; ++i) {
        if (in.getNumBytesRemaining() < 24)
            return false;
        AudioData::SegmentDebugChunk chunk;
        chunk.chunkIndex = in.readInt();
        chunk.startFrame = in.readInt();
        chunk.endFrame = in.readInt();
        chunk.shortRestThreshold = in.readInt();

        juce::int64 eventCount;
        if (!readCount(in, eventCount, 25)) // four ints, two floats and a bool
            return false;
        chunk.events.reserve(static_cast<size_t>(eventCount));
        for (juce::int64 eventIndex = 0; eventIndex < eventCount;
             ++eventIndex) {
            AudioData::SegmentDebugEvent event;
            event.startFrame = in.readInt();
            event.endFrame = in.readInt();
            event.attachedStartFrame = in.readInt();
            event.midiNote = in.readFloat();
            event.isRest = in.readBool();
            event.durationSeconds = in.readFloat();
            event.durationFrames = in.readInt();
            chunk.events.push_back(event);
        }
        audioData.segmentDebugChunks.push_back(std::move(chunk));
    }

    juce::int64 noteCount;
    if (!readCount(in, noteCount, archiveVersion >= 9 ? 32 : 24) ||
        static_cast<size_t>(noteCount) != project.getNotes().size())
        return false;

    for (auto& note : project.getNotes()) {
        std::vector<float> originalDelta;
        std::vector<float> delta;
        std::vector<float> bakedDelta;
        std::vector<float> f0Values;

        if (!readFloatVector(in, originalDelta) ||
            !readFloatVector(in, delta))
            return false;
        if (archiveVersion >= 9 && !readFloatVector(in, bakedDelta))
            return false;
        if (!readFloatVector(in, f0Values))
            return false;

        // Version 1 stored two redundant per-note waveform caches. Consume
        // them for backward compatibility; version 2 derives both views from
        // the project-level waveform buffers.
        if (archiveVersion == 1) {
            std::vector<float> obsoleteClipWaveform;
            std::vector<float> obsoleteSrcClipWaveform;
            if (!readFloatVector(in, obsoleteClipWaveform) ||
                !readFloatVector(in, obsoleteSrcClipWaveform))
                return false;
        }

        // Versions through 7 stored a full per-note synthesized waveform.
        // Consume it for compatibility, retain only the semantic fact that
        // the note contributed rendered audio, and let the project-level or
        // processed-region composite remain authoritative.
        bool hadLegacySynthWaveform = false;
        if (archiveVersion <= 7) {
            if (in.getNumBytesRemaining() < 4)
                return false;
            in.readInt(); // obsolete synth preroll
            std::vector<float> obsoleteSynthWaveform;
            if (!readFloatVector(in, obsoleteSynthWaveform))
                return false;
            hadLegacySynthWaveform = !obsoleteSynthWaveform.empty();
        }

        // Versions 1-4 stored a redundant per-note copy of mel frames.
        // Source frame ranges identify the same data in the project-level mel
        // spectrogram, so consume the legacy field without retaining it.
        if (archiveVersion <= 4) {
            std::vector<std::vector<float>> obsoleteClipMel;
            if (!readMel(in, obsoleteClipMel))
                return false;
        }

        if (!originalDelta.empty())
            note.setOriginalDeltaPitch(std::move(originalDelta));
        if (!delta.empty())
            note.setDeltaPitch(std::move(delta));
        if (!bakedDelta.empty())
            note.setBakedDeltaPitch(std::move(bakedDelta));
        // Older binary projects carried the unison result only as the
        // full-precision baked contour, read after the JSON metadata.
        if (note.hasLegacyUnisonTarget() && note.getUnisonTargetDelta().empty())
            note.setUnisonTarget(note.getUnisonTargetMidi(), note.getBakedDeltaPitch(), true);
        // Archive metadata loads before its full-precision contour vectors.
        if (const auto layer = note.getPitchCenterLayer())
            note.rememberPitchCenterSource(layer->sourceBaked, layer->linked, layer->sourceMidi);
        if (!f0Values.empty())
            note.setF0Values(std::move(f0Values));
        if (hadLegacySynthWaveform) {
            note.setRenderedEdit(true);
            note.setSynthDirty(false);
        }
    }

    // Only expand compact data after validating the entire archive, including
    // edit vectors and the last note. Truncation must not allocate a long take.
    if (in.getNumBytesRemaining() != 0)
        return false;
    if (compact)
        blocks.restore(audioData.originalWaveform, audioData.waveform);

    if (audioData.baseF0.empty())
        audioData.baseF0 = audioData.f0;
    if (audioData.rawF0.empty()) {
        audioData.rawF0 = audioData.f0;
        if (audioData.voicedMask.size() == audioData.rawF0.size()) {
            for (size_t i = 0; i < audioData.rawF0.size(); ++i)
                if (!audioData.voicedMask[i])
                    audioData.rawF0[i] = 0.0f;
        }
    }
    if (audioData.cleanedF0.empty())
        audioData.cleanedF0 = audioData.rawF0;
    // Keep missing denseF0 absent. Saved f0 may already include pitch edits.

    if (mel == MelRestore::immediate)
        restoreMel(audioData);
    else if (audioData.melSpectrogram.empty() && audioData.originalWaveform.getNumChannels() > 0 &&
             audioData.originalWaveform.getNumSamples() > 0)
        audioData.deferredMel = std::make_shared<AudioData::DeferredMel>(
            audioData.originalWaveform.getNumSamples() / HOP_SIZE + 1);

    project.setModified(false);
    publishProject(destination, std::move(project));
    return true;
}

std::vector<std::vector<float>> ProjectSerializer::computeSourceMel(const AudioData& audio)
{
    const auto& source = audio.originalWaveform;
    if (source.getNumChannels() == 0 || source.getNumSamples() == 0)
        return {};
    const int rate = audio.sampleRate > 0 ? audio.sampleRate : 44100;
    // Preserve the archive convention of true zero frames for timeline padding.
    const int offsetFrames = static_cast<int>(std::llround(
        audio.timelineOffsetSeconds * rate / HOP_SIZE));
    MelSpectrogram computer(rate, N_FFT, HOP_SIZE, NUM_MELS, FMIN, FMAX);
    return computer.compute(source.getReadPointer(selectAnalysisChannel(source)),
                            source.getNumSamples(), offsetFrames);
}

const std::vector<std::vector<float>>& ProjectSerializer::sourceMel(const AudioData& audio)
{
    if (!audio.deferredMel)
        return audio.melSpectrogram;
    auto& cache = *audio.deferredMel;
    std::call_once(cache.ready, [&] { cache.source = computeSourceMel(audio); });
    return cache.source;
}

void ProjectSerializer::restoreMel(AudioData& audio)
{
    if (audio.deferredMel && audio.melSpectrogram.empty())
        audio.melSpectrogram = sourceMel(audio);
    else if (audio.melSpectrogram.empty())
        audio.melSpectrogram = computeSourceMel(audio);
    audio.deferredMel.reset();
}

juce::var ProjectSerializer::noteToJson(const Note& note,
                                        bool includeAnalysisCache,
                                        bool includePitchData) {
    auto* obj = new juce::DynamicObject();

    obj->setProperty("startFrame", note.getStartFrame());
    obj->setProperty("endFrame", note.getEndFrame());
    obj->setProperty("srcStartFrame", note.getSrcStartFrame());
    obj->setProperty("srcEndFrame", note.getSrcEndFrame());
    obj->setProperty("midiNote", note.getMidiNote());
    obj->setProperty("lastNonMacroMidiNote", note.getLastNonMacroMidiNote());
    if (note.isDoubleLocked())
        obj->setProperty("doubleLocked", true);
    if (note.hasUnisonSource())
    {
        obj->setProperty("unisonSourceMidi", note.getUnisonSourceMidi());
        if (note.hasUnisonTarget())
        {
            obj->setProperty("unisonTargetMidi", note.getUnisonTargetMidi());
            if (!note.hasLegacyUnisonTarget())
                obj->setProperty("naturalUnison", true);
            // Old binary tracks with no separate automatic target recover it
            // from the exact baked vector below the JSON. Writing a rounded
            // duplicate here can trigger a new double render after reload.
            // Keep a distinct target when the user has drawn over it.
            const bool useBakedTarget = !includePitchData && note.hasLegacyUnisonTarget() &&
                                        note.getUnisonTargetDelta() == note.getBakedDeltaPitch();
            obj->setProperty("unisonTargetDelta", useBakedTarget ? juce::String{} :
                             floatArrayToString(note.getUnisonTargetDelta(), 4));
        }
        juce::Array<juce::var> delta;
        for (float v : note.getUnisonSourceDelta())
            delta.add(v);
        obj->setProperty("unisonSourceDelta", delta);
        obj->setProperty("unisonSourceWasBaked", note.getUnisonSourceWasBaked());
    }
    if (note.hasSibilantInfo())
    {
        obj->setProperty("sibilantHead", note.getSibilantHead());
        obj->setProperty("sibilantTail", note.getSibilantTail());
        if (note.getSibilantsSetByHand())
            obj->setProperty("sibilantsByHand", true);
    }
    if (std::abs(note.getSibilantBalance()) > 0.0001f)
        obj->setProperty("sibilantBalance", note.getSibilantBalance());
    auto anchorsToVar = [](const std::vector<Note::WarpAnchor>& anchors) {
        juce::Array<juce::var> list;
        for (const auto& a : anchors)
        {
            list.add(a.src);
            list.add(a.dst);
        }
        return juce::var(list);
    };
    if (!note.getWarpAnchors().empty())
        obj->setProperty("warpAnchors", anchorsToVar(note.getWarpAnchors()));
    if (note.hasAlignSource())
    {
        obj->setProperty("alignSourceStart", note.getAlignSourceStart());
        obj->setProperty("alignSourceEnd", note.getAlignSourceEnd());
        obj->setProperty("alignSourceAnchors", anchorsToVar(note.getAlignSourceAnchors()));
        if (note.hasAlignTarget())
        {
            obj->setProperty("alignTargetStart", note.getAlignTargetStart());
            obj->setProperty("alignTargetEnd", note.getAlignTargetEnd());
            obj->setProperty("alignTargetAnchors", anchorsToVar(note.getAlignTargetAnchors()));
        }
    }
    obj->setProperty("originalMidiNote", note.getOriginalMidiNote());
    obj->setProperty("pitchOffset", note.getPitchOffset());
    obj->setProperty("volumeDb", note.getVolumeDb());
    if (note.getUnmutedVolumeDb() != 0.0f)
        obj->setProperty("unmutedVolumeDb", note.getUnmutedVolumeDb());
    if (note.getMacroStartFrame() >= 0)
        obj->setProperty("macroStartFrame", note.getMacroStartFrame());
    obj->setProperty("sourceAmplitude", note.getSourceAmplitude());
    obj->setProperty("formantShift", note.getFormantShift());
    obj->setProperty("rest", note.isRest());

    // Lyric/Phoneme
    if (note.hasLyric())
        obj->setProperty("lyric", note.getLyric());
    if (note.hasPhoneme())
        obj->setProperty("phoneme", note.getPhoneme());
    if (note.hasRenderedEdit())
        obj->setProperty("renderedEdit", true);

    // Pitch tool transformation parameters (non-destructive)
    obj->setProperty("tiltLeft", note.getTiltLeft());
    obj->setProperty("tiltRight", note.getTiltRight());
    obj->setProperty("vibrato", note.getVibrato());
    obj->setProperty("pitchDrift", note.getPitchDrift());
    const auto& edge = note.getEdgePitch();
    if (edge != EdgePitch{})
    {
        obj->setProperty("edgeLeftScale", edge.leftScale);
        obj->setProperty("edgeRightScale", edge.rightScale);
        obj->setProperty("edgeLeftBoundary", edge.leftBoundary);
        obj->setProperty("edgeRightBoundary", edge.rightBoundary);
        obj->setProperty("edgeLeftFade", edge.leftFade);
        obj->setProperty("edgeRightFade", edge.rightFade);
    }
    if (note.getPitchCenterMacro() >= 0.0f)
        obj->setProperty("pitchCenterMacro", note.getPitchCenterMacro());
    if (note.getPitchNaturalness() != Note::defaultPitchNaturalness)
        obj->setProperty("pitchNaturalness", note.getPitchNaturalness());
    // The active curve is already saved in bakedDeltaPitch (or the unison
    // source). An empty source string means the unedited analysis contour.
    if (note.hasActivePitchCenterLayer())
    {
        obj->setProperty("pitchCenterSourceBaked",
                         floatArrayToString(note.getPitchCenterLayer()->sourceBaked, 7));
        if (note.getPitchCenterLayer()->linked)
            obj->setProperty("pitchCenterLocalMidi", note.getPitchCenterLayer()->sourceMidi);
    }
    obj->setProperty("smoothLeftFrames", note.getSmoothLeftFrames());
    obj->setProperty("smoothRightFrames", note.getSmoothRightFrames());

    // Per-note original delta pitch (pristine curve from analysis)
    if (includePitchData && note.hasOriginalDeltaPitch())
        obj->setProperty("originalDeltaPitch", floatArrayToString(note.getOriginalDeltaPitch(), 4));
    if (includePitchData && note.hasBakedDeltaPitch())
        obj->setProperty("bakedDeltaPitch", floatArrayToString(note.getBakedDeltaPitch(), 4));

    if (includeAnalysisCache) {
        if (note.hasDeltaPitch())
            obj->setProperty("deltaPitch", floatArrayToString(note.getDeltaPitch(), 4));
        if (!note.getF0Values().empty())
            obj->setProperty("f0Values", floatArrayToString(note.getF0Values(), 2));
    }

    // Per-note delta scale/offset
    if (std::abs(note.getDeltaScale() - 1.0f) > 0.0001f)
        obj->setProperty("deltaScale", note.getDeltaScale());
    if (std::abs(note.getDeltaOffset()) > 0.0001f)
        obj->setProperty("deltaOffset", note.getDeltaOffset());

    return juce::var(obj);
}

bool ProjectSerializer::noteFromJson(Note& note, const juce::var& json,
                                     bool hadPitchCorrection) {
    if (!json.isObject())
        return false;

    const int startFrame = json.getProperty("startFrame", 0);
    const int endFrame = json.getProperty("endFrame", 0);
    note.setStartFrame(startFrame);
    note.setEndFrame(endFrame);
    // Backward compat: if srcStartFrame/srcEndFrame not in file, default to startFrame/endFrame
    note.setSrcStartFrame(static_cast<int>(json.getProperty("srcStartFrame", startFrame)));
    note.setSrcEndFrame(static_cast<int>(json.getProperty("srcEndFrame", endFrame)));
    const float midiNote =
        static_cast<float>(json.getProperty("midiNote", 60.0));
    note.setMidiNote(midiNote);
    const float originalMidiNote = static_cast<float>(
        json.getProperty("originalMidiNote", midiNote));
    note.setOriginalMidiNote(originalMidiNote);
    // Projects written before lastNonMacroMidiNote existed used the analyzed
    // pitch as the macro source after any correction had been applied.
    const float legacySourceMidi = hadPitchCorrection ? originalMidiNote : midiNote;
    note.setLastNonMacroMidiNote(static_cast<float>(
        json.getProperty("lastNonMacroMidiNote", legacySourceMidi)));
    note.setDoubleLocked(static_cast<bool>(json.getProperty("doubleLocked", false)));
    note.setPitchOffset(static_cast<float>(json.getProperty("pitchOffset", 0.0)));
    note.setVolumeDb(static_cast<float>(json.getProperty("volumeDb", 0.0)));
    note.setUnmutedVolumeDb(static_cast<float>(json.getProperty("unmutedVolumeDb", 0.0)));
    note.setMacroStartFrame(static_cast<int>(json.getProperty("macroStartFrame", -1)));
    note.setSourceAmplitude(static_cast<float>(json.getProperty("sourceAmplitude", 0.0)));
    note.setFormantShift(static_cast<float>(json.getProperty("formantShift", 0.0)));
    note.setRest(json.getProperty("rest", false));

    // Lyric/Phoneme
    auto lyric = json.getProperty("lyric", juce::var());
    if (!lyric.isVoid())
        note.setLyric(lyric.toString());

    auto phoneme = json.getProperty("phoneme", juce::var());
    if (!phoneme.isVoid())
        note.setPhoneme(phoneme.toString());

    // Pitch tool transformation parameters (with defaults for backwards compatibility)
    note.setTiltLeft(static_cast<float>(json.getProperty("tiltLeft", 0.0)));
    note.setTiltRight(static_cast<float>(json.getProperty("tiltRight", 0.0)));
    note.setVibrato(static_cast<float>(json.getProperty("vibrato", 1.0)));
    note.setPitchDrift(static_cast<float>(json.getProperty("pitchDrift", 1.0)));
    EdgePitch edge;
    edge.leftScale = static_cast<float>(json.getProperty("edgeLeftScale", edge.leftScale));
    edge.rightScale = static_cast<float>(json.getProperty("edgeRightScale", edge.rightScale));
    edge.leftBoundary = static_cast<float>(json.getProperty("edgeLeftBoundary", edge.leftBoundary));
    edge.rightBoundary = static_cast<float>(json.getProperty("edgeRightBoundary", edge.rightBoundary));
    edge.leftFade = static_cast<float>(json.getProperty("edgeLeftFade", edge.leftFade));
    edge.rightFade = static_cast<float>(json.getProperty("edgeRightFade", edge.rightFade));
    note.setEdgePitch(edge);
    note.setPitchCenterMacro(static_cast<float>(json.getProperty("pitchCenterMacro", -1.0)));
    note.setPitchNaturalness(static_cast<float>(
        json.getProperty("pitchNaturalness", Note::defaultPitchNaturalness)));
    if (json.hasProperty("unisonSourceMidi"))
    {
        note.setUnisonSourceMidi(static_cast<float>(json.getProperty("unisonSourceMidi", 0.0)));
        std::vector<float> delta;
        if (const auto* arr = json.getProperty("unisonSourceDelta", juce::var()).getArray())
            for (const auto& v : *arr)
                delta.push_back(static_cast<float>(v));
        note.setUnisonSourceDelta(std::move(delta),
                                  static_cast<bool>(json.getProperty("unisonSourceWasBaked", false)));
    }
    note.setSmoothLeftFrames(json.getProperty("smoothLeftFrames", 0));
    note.setSmoothRightFrames(json.getProperty("smoothRightFrames", 0));

    // Sibilants and timing alignment (after the source frames are set).
    if (json.hasProperty("sibilantHead"))
        note.setSibilants(json.getProperty("sibilantHead", 0), json.getProperty("sibilantTail", 0),
                          static_cast<bool>(json.getProperty("sibilantsByHand", false)));
    note.setSibilantBalance(static_cast<float>(json.getProperty("sibilantBalance", 0.0)));
    auto varToAnchors = [](const juce::var& v) {
        std::vector<Note::WarpAnchor> anchors;
        if (const auto* arr = v.getArray())
            for (int i = 0; i + 1 < arr->size(); i += 2)
                anchors.push_back({static_cast<float>((*arr)[i]), static_cast<float>((*arr)[i + 1])});
        return anchors;
    };
    note.setWarpAnchors(varToAnchors(json.getProperty("warpAnchors", juce::var())));
    if (json.hasProperty("alignSourceStart"))
    {
        note.setAlignSource(json.getProperty("alignSourceStart", -1), json.getProperty("alignSourceEnd", -1),
                            varToAnchors(json.getProperty("alignSourceAnchors", juce::var())));
        // Old sessions have no separate automatic timing. Their saved
        // position is the baseline for subsequent manual edits.
        note.setAlignTarget(json.getProperty("alignTargetStart", startFrame),
                            json.getProperty("alignTargetEnd", endFrame),
                            json.hasProperty("alignTargetAnchors")
                                ? varToAnchors(json.getProperty("alignTargetAnchors", juce::var()))
                                : note.getWarpAnchors());
    }

    // Per-note original delta pitch (pristine curve from analysis)
    auto origDeltaStr = json.getProperty("originalDeltaPitch", juce::var());
    if (!origDeltaStr.isVoid() && origDeltaStr.toString().isNotEmpty())
        note.setOriginalDeltaPitch(stringToFloatArray(origDeltaStr.toString()));

    auto bakedDeltaStr = json.getProperty("bakedDeltaPitch", juce::var());
    if (!bakedDeltaStr.isVoid() && bakedDeltaStr.toString().isNotEmpty())
        note.setBakedDeltaPitch(stringToFloatArray(bakedDeltaStr.toString()));

    if (note.hasUnisonSource())
    {
        // Legacy sessions have no automatic baseline. Start tracking edits from
        // the saved result, without treating its existing correction as manual.
        const auto target = json.getProperty("unisonTargetDelta", juce::var());
        note.setUnisonTarget(static_cast<float>(json.getProperty("unisonTargetMidi", midiNote)),
                             target.isVoid() ? note.getBakedDeltaPitch() : stringToFloatArray(target.toString()),
                             !static_cast<bool>(json.getProperty("naturalUnison", false)));
    }

    if (json.hasProperty("pitchCenterSourceBaked"))
        note.rememberPitchCenterSource(stringToFloatArray(
            json.getProperty("pitchCenterSourceBaked", juce::String()).toString()),
            json.hasProperty("pitchCenterLocalMidi") && note.hasUnisonTarget(),
            static_cast<float>(json.getProperty("pitchCenterLocalMidi", 0.0)));

    auto deltaStr = json.getProperty("deltaPitch", juce::var());
    if (!deltaStr.isVoid() && deltaStr.toString().isNotEmpty())
        note.setDeltaPitch(stringToFloatArray(deltaStr.toString()));
    auto f0ValuesStr = json.getProperty("f0Values", juce::var());
    if (!f0ValuesStr.isVoid() && f0ValuesStr.toString().isNotEmpty())
        note.setF0Values(stringToFloatArray(f0ValuesStr.toString()));
    const auto legacySynthWaveform =
        json.getProperty("synthWaveform", juce::var());
    const bool hasRenderedEdit =
        static_cast<bool>(json.getProperty("renderedEdit", false)) ||
        (!legacySynthWaveform.isVoid() &&
         legacySynthWaveform.toString().isNotEmpty());
    note.setRenderedEdit(hasRenderedEdit);
    if (hasRenderedEdit)
        note.setSynthDirty(false);
    // Per-note delta scale/offset
    note.setDeltaScale(static_cast<float>(json.getProperty("deltaScale", 1.0)));
    note.setDeltaOffset(static_cast<float>(json.getProperty("deltaOffset", 0.0)));

    return true;
}

juce::var ProjectSerializer::pitchDataToJson(const AudioData& audioData) {
    auto* obj = new juce::DynamicObject();

    // Store as compact strings for efficiency
    obj->setProperty("f0", floatArrayToString(audioData.f0, 2));
    obj->setProperty("rawF0", floatArrayToString(audioData.rawF0, 2));
    obj->setProperty("cleanedF0", floatArrayToString(audioData.cleanedF0, 2));
    // The source pitch is also the neutral-render reference. Rounding to
    // hundredths of a Hz spuriously flags low notes as edited on reload.
    obj->setProperty("denseF0", floatArrayToString(audioData.denseF0, 6));
    obj->setProperty("baseF0", floatArrayToString(audioData.baseF0, 2));
    obj->setProperty("basePitch", floatArrayToString(audioData.basePitch, 4));
    obj->setProperty("deltaPitch", floatArrayToString(audioData.deltaPitch, 4));
    obj->setProperty("voicedMask", boolArrayToString(audioData.voicedMask));
    obj->setProperty("vadMask", boolArrayToString(audioData.vadMask));

    return juce::var(obj);
}

bool ProjectSerializer::pitchDataFromJson(AudioData& audioData, const juce::var& json) {
    if (!json.isObject())
        return false;

    audioData.f0 = stringToFloatArray(json.getProperty("f0", "").toString());
    audioData.rawF0 =
        stringToFloatArray(json.getProperty("rawF0", "").toString());
    audioData.cleanedF0 =
        stringToFloatArray(json.getProperty("cleanedF0", "").toString());
    audioData.denseF0 =
        stringToFloatArray(json.getProperty("denseF0", "").toString());
    audioData.baseF0 = stringToFloatArray(json.getProperty("baseF0", "").toString());
    if (audioData.baseF0.empty())
        audioData.baseF0 = audioData.f0; // Backward compatibility
    audioData.basePitch = stringToFloatArray(json.getProperty("basePitch", "").toString());
    audioData.deltaPitch = stringToFloatArray(json.getProperty("deltaPitch", "").toString());
    audioData.voicedMask = stringToBoolArray(json.getProperty("voicedMask", "").toString());
    audioData.vadMask = stringToBoolArray(json.getProperty("vadMask", "").toString());

    if (audioData.rawF0.empty()) {
        audioData.rawF0 = audioData.f0;
        if (audioData.voicedMask.size() == audioData.rawF0.size()) {
            for (size_t i = 0; i < audioData.rawF0.size(); ++i)
                if (!audioData.voicedMask[i])
                    audioData.rawF0[i] = 0.0f;
        }
    }
    if (audioData.cleanedF0.empty())
        audioData.cleanedF0 = audioData.rawF0;
    // As in binary archives, edited f0 cannot prove the original pitch.

    return true;
}

juce::var ProjectSerializer::audioBufferToJson(const juce::AudioBuffer<float>& buffer) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("channels", buffer.getNumChannels());
    obj->setProperty("samples", buffer.getNumSamples());

    juce::Array<juce::var> channelData;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
        std::vector<float> samples(static_cast<size_t>(buffer.getNumSamples()));
        if (!samples.empty())
            std::copy(buffer.getReadPointer(ch),
                      buffer.getReadPointer(ch) + buffer.getNumSamples(),
                      samples.begin());
        channelData.add(floatArrayToString(samples, 6));
    }
    obj->setProperty("data", channelData);
    return juce::var(obj);
}

namespace
{
constexpr int maxJsonFloats = std::numeric_limits<int>::max() / static_cast<int>(sizeof(float));

// Count values before allocating a buffer. A short or sparse string cannot
// justify large dimensions, even if the product fits a machine integer.
bool hasFloatCount(const juce::var& data, size_t expected)
{
    if (!data.isString())
        return false;
    const auto text = data.toString();
    if (expected > (text.getNumBytesAsUTF8() + 1) / 2)
        return false;
    auto cursor = text.getCharPointer().findEndOfWhitespace();
    while (!cursor.isEmpty()) {
        if (expected == 0)
            return false;
        --expected;
        int length = 0, exponent = 0;
        while (!cursor.isEmpty() && !cursor.isWhitespace()) {
            if (++length > 64 || (exponent != 0 && ++exponent > 6))
                return false;
            if (*cursor == 'E' || *cursor == 'e')
                exponent = 1;
            ++cursor;
        }
        cursor = cursor.findEndOfWhitespace();
    }
    return expected == 0;
}

// Use JUCE's getFloatValue conversion without allocating a String per sample.
template <typename Store>
bool readFloatText(const juce::String& text, size_t count, Store store)
{
    auto cursor = text.getCharPointer();
    for (size_t i = 0; i < count; ++i) {
        cursor = cursor.findEndOfWhitespace();
        const auto start = cursor;
        const double value = juce::CharacterFunctions::readDoubleValue(cursor);
        if (cursor == start || (!cursor.isEmpty() && !cursor.isWhitespace()) ||
            !std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
            return false;
        store(i, static_cast<float>(value));
    }
    return cursor.findEndOfWhitespace().isEmpty();
}
} // namespace

bool ProjectSerializer::audioBufferFromJson(juce::AudioBuffer<float>& buffer, const juce::var& json) {
    if (!json.isObject())
        return false;

    const auto payload = json.getProperty("data", {});
    const auto* data = payload.getArray();
    if (!data || !integerWithin(json.getProperty("channels", data->size()), 0, 256) ||
        static_cast<int>(json.getProperty("channels", data->size())) != data->size() ||
        !integerWithin(json.getProperty("samples", 0), 0, maxJsonFloats))
        return false;

    const int channels = data->size();
    const int samples = json.getProperty("samples", 0);
    if (samples > 0 && (channels == 0 || channels > maxJsonFloats / samples))
        return false;
    for (const auto& channel : *data)
        if (!hasFloatCount(channel, static_cast<size_t>(samples)))
            return false;

    buffer.setSize(channels, samples, false, false, true);
    for (int ch = 0; ch < channels && samples > 0; ++ch) {
        auto* output = buffer.getWritePointer(ch);
        if (!readFloatText((*data)[ch].toString(), static_cast<size_t>(samples),
                           [output](size_t i, float value) { output[i] = value; }))
            return false;
    }
    return true;
}

juce::var ProjectSerializer::melSpectrogramToJson(const std::vector<std::vector<float>>& mel) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("frames", static_cast<int>(mel.size()));
    const auto first = std::find_if(mel.begin(), mel.end(), [](const auto& row) { return !row.empty(); });
    const auto bins = first == mel.end() ? size_t{0} : first->size();
    obj->setProperty("bins", static_cast<int>(bins));

    std::vector<float> flat;
    flat.reserve(mel.size() * bins);
    for (const auto& frame : mel) {
        if (frame.empty())
            flat.insert(flat.end(), bins, 0.0f);
        else
            flat.insert(flat.end(), frame.begin(), frame.end());
    }
    obj->setProperty("data", floatArrayToString(flat, 6));
    return juce::var(obj);
}

bool ProjectSerializer::melSpectrogramFromJson(std::vector<std::vector<float>>& mel, const juce::var& json) {
    if (!json.isObject() ||
        !integerWithin(json.getProperty("frames", 0), 0, maxTimelineFrames + 1) ||
        !integerWithin(json.getProperty("bins", 0), 0, maxJsonFloats))
        return false;

    const int frames = json.getProperty("frames", 0);
    const int bins = json.getProperty("bins", 0);
    if (frames > 0 && bins > maxJsonFloats / frames)
        return false;
    const auto count = static_cast<size_t>(frames) * static_cast<size_t>(bins);
    const auto payload = json.getProperty("data", "");
    if (!hasFloatCount(payload, count))
        return false;
    if (count == 0) {
        mel.clear();
        return true;
    }

    mel.assign(static_cast<size_t>(frames), std::vector<float>(static_cast<size_t>(bins), 0.0f));
    return readFloatText(payload.toString(), count, [&](size_t i, float value) {
        mel[i / static_cast<size_t>(bins)][i % static_cast<size_t>(bins)] = value;
    });
}

juce::String ProjectSerializer::floatArrayToString(const std::vector<float>& arr, int precision) {
    if (arr.empty())
        return {};

    juce::StringArray parts;
    parts.ensureStorageAllocated(static_cast<int>(arr.size()));

    for (float v : arr) {
        parts.add(juce::String(v, precision));
    }

    return parts.joinIntoString(" ");
}

std::vector<float> ProjectSerializer::stringToFloatArray(const juce::String& str) {
    if (str.isEmpty())
        return {};

    juce::StringArray parts;
    parts.addTokens(str, " ", "");

    std::vector<float> result;
    result.reserve(static_cast<size_t>(parts.size()));

    for (const auto& p : parts) {
        if (p.isNotEmpty())
            result.push_back(p.getFloatValue());
    }

    return result;
}

juce::String ProjectSerializer::boolArrayToString(const std::vector<bool>& arr) {
    if (arr.empty())
        return {};

    juce::String result;
    result.preallocateBytes(arr.size());

    for (bool b : arr) {
        result << (b ? '1' : '0');
    }

    return result;
}

std::vector<bool> ProjectSerializer::stringToBoolArray(const juce::String& str) {
    if (str.isEmpty())
        return {};

    std::vector<bool> result;
    result.reserve(static_cast<size_t>(str.length()));

    for (auto cursor = str.getCharPointer(); !cursor.isEmpty(); ++cursor)
        result.push_back(*cursor == '1');

    return result;
}
