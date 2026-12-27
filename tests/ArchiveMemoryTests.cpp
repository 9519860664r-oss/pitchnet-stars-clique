// Bit-level PNAR regressions. Optional arguments are unwrapped v10 PNAR files.
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/Plugin/PendingRenderArchive.h"
#include "TestAssert.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace {
using Mode = ProjectSerializer::BinaryArchiveMode;
using Mel = ProjectSerializer::MelRestore;
using Cache = ProjectSerializer::WaveformPlanCache;
using Snapshot = std::shared_ptr<const Project>;
using Buffer = juce::AudioBuffer<float>;
using Block = juce::MemoryBlock;

Block save(const Project& p, Mode mode = Mode::compactSelfContained)
{
    Block block;
    CHECK(ProjectSerializer::toBinaryArchive(p, block, mode));
    return block;
}

int version(const Block& block)
{
    juce::MemoryInputStream in(block, false);
    CHECK(in.readInt() == 0x504e4152);
    return in.readInt();
}

size_t sectionOffset(const Block& block)
{
    juce::MemoryInputStream in(block, false);
    CHECK(in.setPosition(12));
    const auto bytes = in.readInt64();
    CHECK(bytes > 0 && bytes <= in.getNumBytesRemaining());
    return 20 + static_cast<size_t>(bytes);
}

void equalBuffer(const Buffer& a, const Buffer& b)
{
    CHECK(a.getNumChannels() == b.getNumChannels());
    CHECK(a.getNumSamples() == b.getNumSamples());
    for (int c = 0; c < a.getNumChannels(); ++c)
        if (a.getNumSamples())
            CHECK(std::memcmp(a.getReadPointer(c), b.getReadPointer(c),
                              static_cast<size_t>(a.getNumSamples()) * sizeof(float)) == 0);
}

void equalAudio(const AudioData& a, const AudioData& b)
{
    equalBuffer(a.originalWaveform, b.originalWaveform);
    equalBuffer(a.waveform, b.waveform);
}

Project makeTake(int channels, int samples)
{
    Project p;
    p.setMacroParameters(std::make_shared<MacroParameters>());
    p.setName("take {1} \"test\"");
    auto& a = p.getAudioData();
    a.originalWaveform.setSize(channels, samples);
    a.originalWaveform.clear();
    a.waveform.setSize(channels, samples);
    a.waveform.clear();
    return p;
}

void checkRoundTrip(const Project& source, bool expectCompact)
{
    const auto raw = save(source, Mode::selfContained);
    const auto block = save(source);
    CHECK(version(raw) == 10);
    CHECK(version(block) == (expectCompact ? 11 : 10));
    if (expectCompact)
        CHECK(block.getSize() < raw.getSize());
    else
        CHECK(block == raw);

    Project restored;
    restored.setMacroParameters(std::make_shared<MacroParameters>());
    CHECK(ProjectSerializer::fromBinaryArchive(restored, block.getData(),
                                               block.getSize(), Mel::deferred));
    equalAudio(source.getAudioData(), restored.getAudioData());
    CHECK(restored.getName() == source.getName());
    CHECK(save(restored, Mode::selfContained) == raw);
}

void boundaries()
{
    for (int channels : {1, 2}) {
        for (int samples : {1, 4095, 4096, 4097, 8500}) {
            auto p = makeTake(channels, samples);
            checkRoundTrip(p, true);
            auto& a = p.getAudioData();
            // Distinguish bitwise zero from negative zero and subnormals.
            // Include non-finite bit patterns without doing arithmetic on them.
            const std::uint32_t bits[] = {0x80000000u, 1u, 0x7fc00042u,
                                          0xff800000u, 0x7f800000u};
            for (int c = 0; c < channels; ++c) {
                auto* wet = a.waveform.getWritePointer(c);
                for (int i = 0; i < samples; ++i)
                    std::memcpy(wet + i, &bits[i % 5], sizeof(float));
            }
            checkRoundTrip(p, true);

            // Fully independent channels with no silent or identical blocks.
            for (int c = 0; c < channels; ++c) {
                for (int i = 0; i < samples; ++i) {
                    a.originalWaveform.setSample(c, i, float(c + 1) / (i + 2));
                    a.waveform.setSample(c, i, float(c + 3) / (i + 4));
                }
            }
            checkRoundTrip(p, false);
            a.waveform.makeCopyOf(a.originalWaveform);
            checkRoundTrip(p, true);
        }
    }

    checkRoundTrip(makeTake(0, 0), false);
    checkRoundTrip(makeTake(3, 4096), false);
    auto p = makeTake(2, 4097);
    p.getAudioData().waveform.setSize(1, 4096);
    p.getAudioData().waveform.clear();
    checkRoundTrip(p, false);
}

void mixedBlocksAndPendingEdit()
{
    auto source = makeTake(2, 8193);
    auto& a = source.getAudioData();
    // Duplicate dry, independent wet, then a genuine stereo swap. A final
    // single-sample edit must not be lost to the preceding block's tags.
    for (int i = 0; i < 8192; ++i) {
        a.originalWaveform.setSample(0, i, 0.25f);
        a.originalWaveform.setSample(1, i, i < 4096 ? 0.25f : -0.5f);
        a.waveform.setSample(0, i, i < 4096 ? 0.75f : -0.5f);
        a.waveform.setSample(1, i, i < 4096 ? 0.75f : 0.25f);
    }
    a.waveform.setSample(1, 8192, -0.125f);
    AudioData::SegmentDebugChunk chunk;
    chunk.events.push_back({3, 6, 2, 60.0f, false, 0.035f, 3});
    a.segmentDebugChunks.push_back(chunk);
    checkRoundTrip(source, true);
    const auto block = save(source);
    const std::uint8_t tags[] = {4, 1, 4, 3, 4, 4, 2, 1, 0, 0, 0, 4};
    const auto* section = static_cast<const char*>(block.getData()) + sectionOffset(block);
    CHECK(std::memcmp(section + 16, tags, sizeof(tags)) == 0);
    Project immediate, deferred;
    CHECK(ProjectSerializer::fromBinaryArchive(immediate, block.getData(), block.getSize()));
    CHECK(ProjectSerializer::fromBinaryArchive(deferred, block.getData(), block.getSize(), Mel::deferred));
    auto& deferredAudio = deferred.getAudioData();
    CHECK(deferredAudio.melSpectrogram.empty() && deferredAudio.getNumFrames() == 17);
    ProjectSerializer::restoreMel(deferredAudio);
    CHECK(deferredAudio.getNumFrames() == 17);
    CHECK(deferredAudio.melSpectrogram == immediate.getAudioData().melSpectrogram);

    auto edit = makeTake(0, 0);
    auto& curves = edit.getAudioData();
    curves.f0.assign(17, 220.0f);
    curves.deltaPitch.assign(17, -0.25f);
    Note note(3, 7, 57);
    note.setBakedDeltaPitch({-0.5f, 0.25f, 1.0f, 0.0f});
    note.setPitchOffset(2.0f);
    note.setRenderedFrames(2, 8);
    note.setDirty(true);
    note.setSynthDirty(true);
    edit.addNote(note);
    edit.setF0DirtyRange(2, 8);
    const auto metadata = juce::JSON::toString(ProjectSerializer::toJson(edit, false, false), false);
    juce::MemoryOutputStream out;
    CHECK(out.writeInt(123));
    CHECK(ProjectSerializer::toBinaryArchive(edit, out, Mode::compactSelfContained, metadata, &a));
    const auto end = out.getDataSize();
    CHECK(PendingRenderArchive::write(out, edit));
    auto* bytes = static_cast<const char*>(out.getData());
    Project loaded;
    CHECK(ProjectSerializer::fromBinaryArchive(loaded, bytes + 4, end - 4));
    CHECK(PendingRenderArchive::restore(bytes + end, out.getDataSize() - end, loaded));
    equalAudio(a, loaded.getAudioData());
    CHECK(loaded.getAudioData().segmentDebugChunks.size() == 1);
    CHECK(loaded.getAudioData().segmentDebugChunks.front().events.size() == 1);
    CHECK(loaded.getAudioData().deltaPitch == curves.deltaPitch);
    CHECK(loaded.getF0DirtyRange() == edit.getF0DirtyRange());
    CHECK(loaded.getNotes().size() == 1);
    const auto& restored = loaded.getNotes().front();
    CHECK(restored.getBakedDeltaPitch() == note.getBakedDeltaPitch());
    CHECK(restored.getPitchOffset() == note.getPitchOffset());
    CHECK(restored.isDirty() && restored.isSynthDirty());
    CHECK(restored.getRenderedStartFrame() == 2 && restored.getRenderedEndFrame() == 8);

    const auto ara = save(source, Mode::hostBackedARA);
    CHECK(version(ara) == 10);
    CHECK(ProjectSerializer::fromBinaryArchive(loaded, ara.getData(), ara.getSize()));
    CHECK(loaded.getAudioData().waveform.getNumSamples() == 0);
    CHECK(loaded.getAudioData().originalWaveform.getNumSamples() == 0);
    CHECK(loaded.getAudioData().melSpectrogram.empty());
    CHECK(loaded.getAudioData().getNumFrames() == 0);
}
void exactLegacyDouble()
{
    auto p = makeTake(2, 8192);
    auto& a = p.getAudioData();
    a.f0.assign(17, 220.f);
    a.basePitch.assign(17, 57.f);
    a.deltaPitch.assign(17, 0.f);
    Note note(1, 9, 57.f);
    const std::vector<float> baked(8, 0.1234567f);
    note.setUnisonSourceMidi(56.9f);
    note.setUnisonSourceDelta(std::vector<float>(8, 0.f), false);
    note.setBakedDeltaPitch(baked);
    note.setUnisonTarget(57.f, baked, true);
    p.addNote(note);
    for (auto mode : {Mode::selfContained, Mode::compactSelfContained}) {
        auto original = save(p, mode);
        Project roundTrip;
        CHECK(ProjectSerializer::fromBinaryArchive(roundTrip, original.getData(), original.getSize()));
        const auto& restored = roundTrip.getNotes().front();
        CHECK(restored.hasLegacyUnisonTarget());
        CHECK(restored.getUnisonTargetDelta() == baked);
        CHECK(restored.getBakedDeltaPitch() == baked);
        // A hand edit must not replace the independent automatic baseline.
        const std::vector<float> automatic(8, 0.25f);
        roundTrip.getNotes().front().setUnisonTarget(57.f, automatic, true);
        auto edited = save(roundTrip, mode);
        Project reopened;
        CHECK(ProjectSerializer::fromBinaryArchive(reopened, edited.getData(), edited.getSize()));
        CHECK(reopened.getNotes().front().getUnisonTargetDelta() == automatic);
        CHECK(reopened.getNotes().front().getBakedDeltaPitch() == baked);
    }
}

void legacyVersions()
{
    // Independent fixtures exercise fields dropped in each historical version.
    auto p = makeTake(1, 2);
    p.addNote(Note(0, 1, 60));
    const auto json = juce::JSON::toString(ProjectSerializer::toJson(p, false, false), false);
    for (int v = 1; v <= 10; ++v) {
        juce::MemoryOutputStream out;
        out.writeInt(0x504e4152);
        out.writeInt(v);
        if (v >= 4)
            out.writeInt(v >= 7 ? 5 : 1);
        out.writeInt64(static_cast<juce::int64>(json.getNumBytesAsUTF8()));
        out.write(json.toRawUTF8(), json.getNumBytesAsUTF8());
        for (float sample : {0.25f, 0.5f}) {
            out.writeInt(1);
            out.writeInt(2);
            out.writeFloat(sample);
            out.writeFloat(-sample);
        }
        for (int i = 0; i < (v >= 3 ? 7 : 4); ++i)
            out.writeInt64(0); // global curves
        out.writeInt64(0);
        out.writeInt64(0); // masks
        if (v < 6)
            out.writeInt64(0); // global mel
        out.writeInt64(0); // debug chunks
        out.writeInt64(1); // notes
        for (int i = 0; i < (v >= 9 ? 4 : 3); ++i) {
            out.writeInt64(1);
            out.writeFloat(float(i + 1));
        }
        if (v == 1) {
            out.writeInt64(0);
            out.writeInt64(0); // obsolete note clips
        }
        if (v <= 7) {
            out.writeInt(0);
            out.writeInt64(1);
            out.writeFloat(0.5f); // legacy synthesized audio
        }
        if (v <= 4)
            out.writeInt64(0); // obsolete note mel

        Project restored;
        CHECK(ProjectSerializer::fromBinaryArchive(restored, out.getData(), out.getDataSize()));
        CHECK(restored.getAudioData().waveform.getSample(0, 0) == 0.25f);
        CHECK(restored.getAudioData().originalWaveform.getSample(0, 1) == -0.5f);
        CHECK(restored.getNotes().size() == 1);
        const auto& note = restored.getNotes().front();
        CHECK(note.hasRenderedEdit() == (v <= 7));
        CHECK(note.getF0Values() == std::vector<float>({v >= 9 ? 4.0f : 3.0f}));
        CHECK(!ProjectSerializer::fromBinaryArchive(restored, out.getData(), out.getDataSize() - 1));
    }
}

void malformedArchives()
{
    auto source = makeTake(2, 4097);
    source.setPitchReferenceHz(447);
    source.getAudioData().waveform.setSample(0, 0, 0.5f);
    const auto valid = save(source);
    CHECK(version(valid) == 11);
    const auto section = sectionOffset(valid);
    const auto tags = section + 16;
    const auto curves = tags + 8 + 4096 * sizeof(float);
    CHECK(valid.getSize() == curves + 11 * 8);

    auto target = makeTake(1, 1);
    target.setPitchReferenceHz(432);
    target.setName("survivor");
    target.getAudioData().waveform.setSample(0, 0, -0.25f);
    auto linked = target.getMacroParameters();
    const auto* originalPointer = target.getAudioData().waveform.getReadPointer(0);
    auto reject = [&](const Block& b, size_t size) {
        CHECK(!ProjectSerializer::fromBinaryArchive(target, b.getData(), size));
        CHECK(target.getMacroParameters() == linked && linked->pitchReferenceHz == 432);
        CHECK(target.getName() == "survivor");
        CHECK(target.getAudioData().waveform.getReadPointer(0) == originalPointer);
        CHECK(target.getAudioData().waveform.getSample(0, 0) == -0.25f);
    };
    for (size_t size : {size_t{0}, size_t{7}, size_t{19}, section - 1, section,
                        tags - 1, tags + 7, curves - 1})
        reject(valid, size);
    for (size_t size = curves; size < valid.getSize(); ++size)
        reject(valid, size);
    auto corrupt = [&](size_t offset, std::uint64_t bits, size_t bytes) {
        auto bad = valid;
        CHECK(offset + bytes <= bad.getSize());
        auto* data = static_cast<std::uint8_t*>(bad.getData());
        for (size_t i = 0; i < bytes; ++i)
            data[offset + i] = static_cast<std::uint8_t>(bits >> (i * 8));
        reject(bad, bad.getSize());
    };
    corrupt(4, 12, 4); // unsupported version
    corrupt(8, 0, 4); // missing waveform flags
    corrupt(12, 0x7fffffff, 8); // string beyond input
    corrupt(20, 0xff, 1);
    corrupt(21, 0, 1); // NUL in metadata
    corrupt(section, 3, 4);
    corrupt(section + 4, 0, 4);
    corrupt(section + 4, 30'000'001, 4);
    corrupt(section + 8, 16385, 8); // literal length mismatch
    corrupt(tags, 1, 1); // self
    corrupt(tags + 1, 3, 1); // forward
    corrupt(tags + 2, 0xff, 1);
    corrupt(tags + 4, 1, 1); // no reference to previous block
    for (size_t pos = curves; pos < valid.getSize(); pos += 8)
        corrupt(pos, 0x7fffffff, 8); // vectors, masks, debug and note counts
    auto trailing = valid;
    trailing.append("!", 1);
    reject(trailing, trailing.getSize());

    for (const char* json : {
             R"({})",
             R"({"formatVersion":5,"sampleRate":44100,"notes":[],"waveform":{"channels":2,"samples":2147483647,"data":[]}})",
             R"({"formatVersion":5,"sampleRate":44100,"notes":[{"startFrame":0,"endFrame":2147483647}]})",
             R"({"formatVersion":5,"sampleRate":44100,"notes":[]}!)"}) {
        juce::MemoryOutputStream out;
        CHECK(ProjectSerializer::toBinaryArchive(source, out, Mode::compactSelfContained, json));
        reject(Block(out.getData(), out.getDataSize()), out.getDataSize());
    }
    CHECK(ProjectSerializer::fromBinaryArchive(target, valid.getData(), valid.getSize()));
    CHECK(target.getMacroParameters() == linked && linked->pitchReferenceHz == 447);
    equalAudio(source.getAudioData(), target.getAudioData());
}
void legacyJson()
{
    auto source = makeTake(2, 4);
    source.setPitchReferenceHz(447);
    auto& audio = source.getAudioData();
    audio.waveform.setSample(0, 1, -0.25f);
    audio.waveform.setSample(1, 3, 0.125f);
    audio.originalWaveform.setSample(1, 0, 0.5f);
    audio.melSpectrogram = {{0.0f, -1.5f}, {2.0f, 0.25f}};
    audio.f0 = {220.0f, 221.0f};
    audio.basePitch = {57.0f, 57.0f};
    audio.deltaPitch = {0.0f, 0.125f};
    audio.voicedMask = {true, false};
    const auto backup = ProjectSerializer::toJson(source, true, true);
    const auto text = juce::JSON::toString(backup, false) + " \r\n\t";
    const auto bytes = text.getNumBytesAsUTF8();
    auto target = makeTake(1, 1);
    auto linked = target.getMacroParameters();
    CHECK(ProjectSerializer::fromLegacyJson(target, text.toRawUTF8(), bytes + 1));
    CHECK(target.getMacroParameters() == linked && linked->pitchReferenceHz == 447);
    equalAudio(audio, target.getAudioData());
    CHECK(target.getAudioData().melSpectrogram == audio.melSpectrogram);
    CHECK(target.getAudioData().voicedMask == audio.voicedMask);
    CHECK(ProjectSerializer::fromLegacyJson(target, text));
    CHECK(ProjectSerializer::fromLegacyJson(target, backup));
    equalAudio(audio, target.getAudioData());
    // Legacy projects can omit top-level metadata and infer channel count.
    const char old[] = R"({"notes":[],"waveform":{"samples":3,"data":["0.125  0.25 -5e-1"]}})";
    CHECK(ProjectSerializer::fromLegacyJson(target, old, sizeof(old) - 1));
    CHECK(target.getAudioData().waveform.getNumChannels() == 1);
    CHECK(target.getAudioData().waveform.getSample(0, 2) == -0.5f);
    CHECK(target.getAudioData().originalWaveform.getNumSamples() == 0);
    // The editor's existing metadata-only operation preserves its live PCM.
    target.setName("survivor");
    target.setPitchReferenceHz(432);
    const auto* pointer = target.getAudioData().waveform.getReadPointer(0);
    CHECK(ProjectSerializer::fromJson(target, ProjectSerializer::toJson(target)));
    CHECK(pointer == target.getAudioData().waveform.getReadPointer(0));

    auto unchanged = [&] {
        CHECK(target.getName() == "survivor");
        CHECK(target.getMacroParameters() == linked && linked->pitchReferenceHz == 432);
        CHECK(target.getAudioData().waveform.getReadPointer(0) == pointer);
        CHECK(target.getAudioData().waveform.getSample(0, 2) == -0.5f);
    };
    for (const char* bad : {
             R"({"waveform":{"channels":1,"samples":2147483647,"data":["0"]}})",
             R"({"waveform":{"channels":2,"samples":2,"data":["1 2"]}})",
             R"({"waveform":{"channels":1.5,"samples":2,"data":["1 2"]}})",
             R"({"waveform":{"samples":1,"data":[[1]]}})",
             R"({"waveform":{"samples":2,"data":["1 2 3"]}})",
             R"({"originalWaveform":{"channels":-1,"samples":1,"data":["0"]}})",
             R"({"originalWaveform":{"channels":1,"samples":2,"data":["1 abc"]}})",
             R"({"melSpectrogram":{"frames":1000000,"bins":1000000,"data":"0"}})",
             R"({"melSpectrogram":{"frames":2,"bins":2,"data":"1 2 3"}})",
             R"({"melSpectrogram":{"frames":1,"bins":1,"data":"1e999"}})",
             R"({"melSpectrogram":{"frames":1,"bins":1,"data":[1]}})",
             R"({"notes":[{"startFrame":0,"endFrame":2147483647}]})",
             R"({"notes":[{"srcStartFrame":-2147483648}]})",
             R"({"notes":[{"warpAnchors":[0,1,2]}]})",
             R"({"pitchData":{"voicedMask":"10x"}})",
             R"({"segmentDebugChunks":[{"events":[1]}]})",
             R"({"replaceRanges":[[0]]})"}) {
        auto parsed = ProjectSerializer::parseLegacyObject(bad, std::strlen(bad));
        CHECK(parsed.isObject());
        parsed.getDynamicObject()->setProperty("pitchReferenceHz", 447);
        CHECK(!ProjectSerializer::fromLegacyJson(target, parsed));
        unchanged();
        CHECK(!ProjectSerializer::fromJson(target, parsed));
        unchanged();
    }
    const char invalidUtf8[] = "{\"name\":\"\xff\"}";
    const char embeddedNul[] = "{}\0{}";
    const std::string deep = "{\"nested\":" + std::string(65, '[') + "0" +
                             std::string(65, ']') + "}";
    for (const auto& bad : {std::string("{}!"), std::string("{} {}"), std::string("{"),
                            std::string(invalidUtf8, sizeof(invalidUtf8) - 1),
                            std::string(embeddedNul, sizeof(embeddedNul) - 1), deep}) {
        CHECK(ProjectSerializer::parseLegacyObject(bad.data(), bad.size()).isVoid());
        CHECK(!ProjectSerializer::fromLegacyJson(target, bad.data(), bad.size()));
        unchanged();
    }
}

juce::String metadataFor(const Project& p)
{
    return juce::JSON::toString(ProjectSerializer::toJson(p, false, false), false);
}

void repeatedSaves()
{
    Cache cache;
    std::weak_ptr<const Project> released;
    {
        auto a = makeTake(2, 4096);
        a.getAudioData().waveform.setSample(0, 50, -0.25f);
        auto b = makeTake(2, 4096);
        b.getAudioData().originalWaveform.setSample(1, 42, 0.75f);
        // Two projects can share a control block and dimensions. A plan for
        // one must never suppress the other's different non-silent channel.
        const auto owner = std::make_shared<const std::pair<Project, Project>>(
            std::move(a), std::move(b));
        const Snapshot first(owner, &owner->first);
        const Snapshot second(owner, &owner->second);
        auto checkSave = [&](const Snapshot& snapshot, const juce::String& metadata,
                             Mode mode, bool expectReservation) {
            juce::MemoryOutputStream expected;
            CHECK(ProjectSerializer::toBinaryArchive(*snapshot, expected, mode, metadata));
            Block envelope;
            {
                juce::MemoryOutputStream out(envelope, false);
                CHECK(out.writeInt(1234));
                CHECK(ProjectSerializer::toBinaryArchive(snapshot, out, mode, metadata, cache));
                CHECK(out.getDataSize() == 4 + expected.getDataSize());
                if (expectReservation) {
                    // The JUCE MemoryOutputStream adds one byte for a terminator
                    // and trims the external block to its payload on destruction.
                    CHECK(envelope.getSize() == out.getDataSize() + 1);
                }
            }
            CHECK(envelope.getSize() == 4 + expected.getDataSize());
            CHECK(std::memcmp(static_cast<const char*>(envelope.getData()) + 4,
                              expected.getData(), expected.getDataSize()) == 0);
        };

        const auto metadata = metadataFor(*first);
        CHECK(!cache.matches(first));
        checkSave(first, metadata, Mode::compactSelfContained, false);
        CHECK(cache.matches(first) && !cache.matches(second));
        const Snapshot otherOwner(first.get(), [](const Project*) {});
        CHECK(!cache.matches(otherOwner));
        checkSave(first, metadata, Mode::compactSelfContained, true);
        auto renamed = first->makeLightCopy(false, false);
        renamed->setName("new name " + juce::String::charToString(0x03c0));
        checkSave(first, metadataFor(*renamed), Mode::compactSelfContained, true);
        checkSave(first, metadata, Mode::selfContained, false);
        checkSave(first, metadata, Mode::hostBackedARA, false);

        // Pending saves pair the edit with another buffer and cannot consult
        // or replace the completed snapshot's plan.
        juce::MemoryOutputStream pending;
        CHECK(ProjectSerializer::toBinaryArchive(*first, pending, Mode::compactSelfContained,
                                                  metadata, &second->getAudioData()));
        CHECK(pending.getMemoryBlock() == save(*second));
        CHECK(cache.matches(first) && !cache.matches(second));
        checkSave(second, metadata, Mode::compactSelfContained, false);
        CHECK(cache.matches(second) && !cache.matches(first));
        checkSave(second, metadata, Mode::compactSelfContained, true);
        released = second;
    }
    CHECK(released.expired());
    juce::MemoryOutputStream out;
    CHECK(!ProjectSerializer::toBinaryArchive(Snapshot{}, out, Mode::compactSelfContained,
                                               juce::String(), cache));
    CHECK(out.getDataSize() == 0);

    auto mutableTake = makeTake(1, 4096);
    const auto silent = save(mutableTake);
    mutableTake.getAudioData().originalWaveform.setSample(0, 0, 0.75f);
    mutableTake.getAudioData().waveform.setSample(0, 0, 0.5f);
    const auto raw = save(mutableTake);
    CHECK(version(silent) == 11 && version(raw) == 10);
    const auto frozen = std::make_shared<const Project>(std::move(mutableTake));
    for (int i = 0; i < 2; ++i) {
        juce::MemoryOutputStream output;
        CHECK(ProjectSerializer::toBinaryArchive(frozen, output, Mode::compactSelfContained,
                                                   metadataFor(*frozen), cache));
        CHECK(output.getMemoryBlock() == raw && cache.matches(frozen));
    }
}

// Optional integration check for real host saves. Use the same compact bytes
// for both timed reads and compare their mel with the historical v10 path.
template <typename Fn>
double milliseconds(Fn&& fn)
{
    const auto begin = std::chrono::steady_clock::now();
    fn();
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    return std::chrono::duration<double, std::milli>(elapsed).count();
}

void checkFile(const char* path)
{
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(
        juce::String::fromUTF8(path));
    Block input;
    CHECK(file.loadFileAsData(input));
    CHECK(version(input) == 10);
    const auto inputBytes = input.getSize();
    Project loaded;
    loaded.setMacroParameters(std::make_shared<MacroParameters>());
    const auto rawMs = milliseconds([&] {
        CHECK(ProjectSerializer::fromBinaryArchive(loaded, input.getData(), input.getSize()));
    });
    input.reset();
    const auto frozen = std::make_shared<const Project>(std::move(loaded));
    const auto& source = *frozen;
    Block compact;
    const auto saveMs = milliseconds([&] { compact = save(source); });
    Cache cache;
    const auto metadata = metadataFor(source);
    auto timedSave = [&] {
        Block output;
        const auto elapsed = milliseconds([&] {
            juce::MemoryOutputStream out(output, false);
            CHECK(ProjectSerializer::toBinaryArchive(frozen, out, Mode::compactSelfContained,
                                                       metadata, cache));
        });
        CHECK(output == compact);
        return elapsed;
    };
    const auto firstMs = timedSave();
    const auto repeatMs = timedSave();
    const auto& audio = source.getAudioData();
    CHECK(!audio.melSpectrogram.empty());
    double eagerMs = 0;
    {
        Project immediate;
        immediate.setMacroParameters(std::make_shared<MacroParameters>());
        eagerMs = milliseconds([&] {
            CHECK(ProjectSerializer::fromBinaryArchive(immediate, compact.getData(),
                                                       compact.getSize(), Mel::immediate));
        });
        equalAudio(audio, immediate.getAudioData());
        CHECK(audio.melSpectrogram == immediate.getAudioData().melSpectrogram);
    }
    Project restored;
    restored.setMacroParameters(std::make_shared<MacroParameters>());
    const auto deferredMs = milliseconds([&] {
        CHECK(ProjectSerializer::fromBinaryArchive(restored, compact.getData(),
                                                   compact.getSize(), Mel::deferred));
    });
    auto& after = restored.getAudioData();
    CHECK(after.melSpectrogram.empty());
    CHECK(audio.getNumFrames() == after.getNumFrames());
    equalAudio(audio, after);
    const auto melMs = milliseconds([&] { ProjectSerializer::restoreMel(after); });
    CHECK(audio.melSpectrogram == after.melSpectrogram);
    const auto raw = save(source, Mode::selfContained);
    CHECK(compact.getSize() <= raw.getSize());
    CHECK(save(restored, Mode::selfContained) == raw);
    std::cout << "file=" << file.getFileName().toStdString()
              << " input_bytes=" << inputBytes << " v10_bytes=" << raw.getSize()
              << " saved_bytes=" << compact.getSize() << " version=" << version(compact)
              << " channels=" << audio.waveform.getNumChannels()
              << " samples=" << audio.waveform.getNumSamples()
              << " mel_frames=" << audio.melSpectrogram.size()
              << " notes=" << source.getNotes().size()
              << " v10_immediate_ms=" << rawMs << " compact_save_ms=" << saveMs
              << " compact_immediate_ms=" << eagerMs << " compact_deferred_ms=" << deferredMs
              << " restore_mel_ms=" << melMs
              << " plan_first_ms=" << firstMs << " plan_repeat_ms=" << repeatMs
              << '\n';
}
} // namespace

int main(int argc, char** argv)
{
    boundaries();
    mixedBlocksAndPendingEdit();
    exactLegacyDouble();
    legacyVersions();
    malformedArchives();
    legacyJson();
    repeatedSaves();
    for (int i = 1; i < argc; ++i)
        checkFile(argv[i]);
    std::cout << "ArchiveMemoryTests passed\n";
}
