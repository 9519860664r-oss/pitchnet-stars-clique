// Runs PitchNet Key's detector over files, without a host.
//
//   KeyProbe <list.txt>            one result line per file
//   KeyProbe <list.txt> parts      the keys through time, and all 24 probabilities
//
// The list is UTF-8, one path a line. ".s16" files are raw 16-bit mono at
// 11025 Hz (a decoded cache); anything else is read as audio.
#include "../Source/KeyPlugin/KeyDetector.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <cstdio>
#include <thread>

namespace
{
juce::String describe(const juce::File& file, bool parts)
{
    KeyDetector detector;
    const auto started = juce::Time::getMillisecondCounterHiRes();
    if (file.hasFileExtension("s16"))
    {
        juce::MemoryBlock data;
        file.loadFileAsData(data);
        const auto* in = static_cast<const juce::int16*>(data.getData());
        std::vector<float> samples(data.getSize() / 2);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = in[i] / 32768.0f;
        detector.prepare(11025.0);
        detector.setTime(0.0);
        detector.push(samples.data(), static_cast<int>(samples.size()));
    }
    else
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        if (reader == nullptr) return "unreadable";
        detector.prepare(reader->sampleRate);
        detector.setTime(0.0);
        juce::AudioBuffer<float> block(2, 4096);
        for (juce::int64 at = 0; at < reader->lengthInSamples; at += 4096)
        {
            const int n = static_cast<int>(std::min<juce::int64>(4096, reader->lengthInSamples - at));
            reader->read(&block, 0, n, at, true, true);
            block.addFrom(0, 0, block, 1, 0, n);
            block.applyGain(0, 0, n, 0.5f);
            detector.push(block.getReadPointer(0), n);
        }
    }
    const auto r = detector.analyse();
    if (!r.valid) return "too little sound";
    juce::String out;
    out << juce::String(r.seconds, 1) << "\t" << juce::String(r.referenceHz, 2) << "\t";
    static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (parts)
    {
        for (const auto& part : r.parts)
            out << juce::String(part.seconds, 1) << "=" << names[part.root] << (part.minor ? "m " : " ");
        std::array<float, 24> all{};
        for (const auto& key : r.keys) all[static_cast<size_t>(key.root + (key.minor ? 12 : 0))] = key.probability;
        out << "\t";
        for (const float v : all) out << juce::String(v, 4) << " ";
        return out << "\t" << juce::String(juce::Time::getMillisecondCounterHiRes() - started, 0);
    }
    for (int k = 0; k < 3; ++k)
        out << names[r.keys[static_cast<size_t>(k)].root] << (r.keys[static_cast<size_t>(k)].minor ? "m " : " ")
            << juce::String(r.keys[static_cast<size_t>(k)].probability, 2) << "  ";
    out << "\t";
    for (size_t n = 0; n < 12; ++n)
        if (r.notes[n].heard && std::abs(r.notes[n].cents) >= 10.0f)
            out << names[n] << " " << juce::String(r.notes[n].cents, 1) << "c  ";
    return out;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    juce::StringArray paths;
    juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(argv[1])).readLines(paths);
    paths.removeEmptyStrings();
    std::vector<juce::String> lines(static_cast<size_t>(paths.size()));
    std::atomic<int> next{0};
    std::vector<std::thread> workers;
    for (int w = 0; w < 6; ++w)
        workers.emplace_back([&] {
            for (int i; (i = next++) < paths.size();)
                lines[static_cast<size_t>(i)] = describe(juce::File::getCurrentWorkingDirectory().getChildFile(paths[i]), argc > 2);
        });
    for (auto& w : workers) w.join();
    for (int i = 0; i < paths.size(); ++i)
        std::printf("%s\t%s\n", paths[i].toRawUTF8(), lines[static_cast<size_t>(i)].toRawUTF8());
    return 0;
}
