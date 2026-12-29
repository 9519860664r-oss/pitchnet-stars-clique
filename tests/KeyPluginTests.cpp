// PitchNet Key driven like a host drives it.
#include "../Source/KeyPlugin/KeyEditor.h"
#include "../Source/KeyPlugin/KeyProcessor.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
using Key = KeyProcessor::Key;

/** Dm chords (i VI III VII), `tuning` cents sharp, with A played `off` cents off. */
juce::AudioBuffer<float> beat(double rate, double seconds, double tuning, double off, int up = 0)
{
    static const int chords[4][4] = {{38, 50, 53, 57}, {34, 46, 50, 53}, {41, 53, 57, 60}, {36, 48, 52, 55}};
    juce::AudioBuffer<float> out(2, static_cast<int>(rate * seconds));
    for (int i = 0; i < out.getNumSamples(); ++i)
    {
        const double t = i / rate, in = std::fmod(t, 2.0);
        double sum = 0.0;
        for (const int note : chords[static_cast<int>(t / 2.0) % 4])
        {
            const double f = 440.0 * std::pow(2.0, (note + up - 69 + (tuning + (note % 12 == 9 ? off : 0.0)) / 100.0) / 12.0);
            for (int h = 1; h <= 4; ++h) sum += 0.1 / (h * h) * std::sin(2.0 * juce::MathConstants<double>::pi * f * h * in);
        }
        for (int c = 0; c < 2; ++c) out.setSample(c, i, static_cast<float>(sum * std::exp(-in)));
    }
    return out;
}

template <class Done> bool waitFor(Done done)
{
    for (int i = 0; i < 200 && !done(); ++i) juce::Thread::sleep(50);
    return done();
}

/** A host plays no faster than the song; here, no faster than it is heard. */
void keepUp(const KeyProcessor& key, double played)
{
    juce::Thread::sleep(played > 8.0 ? 20 : 250);
    if (played > 8.0) CHECK(waitFor([&] { return key.view().seconds > played - 5.0; }));
}

void messages()
{
    KeyProcessor::View view;
    auto m = KeyProcessor::makeMessage({3, 4}, view, true, true);
    CHECK(m.root == 3 && m.mode == 4 && m.referenceHz == 0 && !m.hasNoteCents); // nothing heard: only the key
    view.found = true;
    view.referenceHz = 450.4;
    m = KeyProcessor::makeMessage({2, KeyModes::kMinor}, view, true, true);
    CHECK(m.referenceHz == 450 && !m.hasNoteCents && m.notesUsed == 0); // all in tune: a plain key
    view.cents[9] = 18.0f;  // A, in D minor
    view.cents[1] = -20.0f; // C#, not in it
    m = KeyProcessor::makeMessage({2, KeyModes::kMinor}, view, false, false);
    CHECK(m.referenceHz == 0 && !m.hasNoteCents);
    m = KeyProcessor::makeMessage({2, KeyModes::kMinor}, view, false, true);
    CHECK(m.hasNoteCents && m.notesUsed == KeyModes::notes(2, KeyModes::kMinor));
    CHECK(m.cents[9] == 18.0f && m.cents[1] == 0.0f && m.cents[2] == 0.0f);
    m = KeyProcessor::makeMessage({2, KeyModes::kMinor}, view, true, true);
    const double rest = 1200.0 * std::log2(450.4 / 450.0);
    CHECK(std::abs(m.cents[9] - 18.0 - rest) < 0.01 && std::abs(m.cents[2] - rest) < 0.01 && m.cents[1] == 0.0f);
}

void hears()
{
    constexpr double rate = 48000.0;
    const auto audio = beat(rate, 24.0, 40.0, 18.0);
    KeyProcessor key;
    key.prepareToPlay(rate, 512);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> block(2, 512);
    CHECK(!key.key());
    for (int at = 0; at + 512 <= audio.getNumSamples(); at += 512)
    {
        for (int c = 0; c < 2; ++c) block.copyFrom(c, 0, audio, c, at, 512);
        key.processBlock(block, midi);
        for (int c = 0; c < 2; ++c) // the sound is untouched
            CHECK(std::memcmp(block.getReadPointer(c), audio.getReadPointer(c, at), 512 * sizeof(float)) == 0);
        if (at % (512 * 256) == 0) keepUp(key, at / rate);
    }
    CHECK(waitFor([&] { return key.view().seconds > 20.0; }));
    const auto view = key.view();
    std::printf("heard %.1f s: %s %s, A4 %.2f, A %+.1f ct\n", view.seconds, KeyModes::noteNames[static_cast<size_t>(view.keys[0].root)],
                KeyModes::find(view.keys[0].mode)->name, view.referenceHz, static_cast<double>(view.cents[9]));
    CHECK(view.found && KeyModes::notes(view.keys[0].root, view.keys[0].mode) == KeyModes::notes(2, KeyModes::kMinor));
    CHECK(std::abs(view.referenceHz - 450.28) < 0.4);
    CHECK(std::abs(view.cents[9] - 18.0f) < 3.0f && view.cents[2] == 0.0f);

    // By hand, and through the host's project.
    key.choose(Key{7, 5});
    key.sendTuning = false;
    key.sendNotes = true;
    CHECK(*key.key() == (Key{7, 5}));
    juce::MemoryBlock state;
    key.getStateInformation(state);
    KeyProcessor again;
    again.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    CHECK(*again.key() == (Key{7, 5}) && !again.sendTuning && again.sendNotes);
    again.choose(std::nullopt);
    CHECK(*again.key() == view.keys[0]);
    CHECK(std::abs(again.view().referenceHz - view.referenceHz) < 0.01 && std::abs(again.view().cents[9] - view.cents[9]) < 0.01f);
    const char junk[] = "not a state";
    again.setStateInformation(junk, sizeof(junk));
    CHECK(again.key());

    again.listenAgain();
    CHECK(!again.key() && !again.view().found);
}

struct PlayHead final : juce::AudioPlayHead
{
    bool playing = false;
    double seconds = 0.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying(playing);
        info.setTimeInSeconds(seconds);
        info.setBpm(120.0);
        info.setTimeSignature(juce::AudioPlayHead::TimeSignature{4, 4});
        info.setPpqPosition(seconds * 2.0);
        info.setPpqPositionOfLastBarStart(std::floor(seconds / 2.0) * 4.0);
        return info;
    }
};

bool sameNotes(Key a, Key b) { return KeyModes::notes(a.root, a.mode) == KeyModes::notes(b.root, b.mode); }

/** A song that goes up by three semitones at 1:40 + 0:40, played in two goes:
    the end first. */
void hearsKeyChanges()
{
    constexpr double rate = 44100.0;
    const auto first = beat(rate, 40.0, 0.0, 0.0), second = beat(rate, 40.0, 0.0, 0.0, 3);
    const Key before{2, KeyModes::kMinor}, after{5, KeyModes::kMinor};
    KeyProcessor key;
    PlayHead head;
    key.setPlayHead(&head);
    key.prepareToPlay(rate, 512);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> block(2, 512);
    double played = 0.0;
    const auto play = [&](const juce::AudioBuffer<float>& audio, double at) {
        head.playing = true;
        for (int i = 0; i + 512 <= audio.getNumSamples(); i += 512)
        {
            head.seconds = at + i / rate;
            for (int c = 0; c < 2; ++c) block.copyFrom(c, 0, audio, c, i, 512);
            key.processBlock(block, midi);
            if (i % (512 * 256) == 0) keepUp(key, played + i / rate);
        }
        played += audio.getNumSamples() / rate;
        head.playing = false;
        block.clear();
        key.processBlock(block, midi);
    };
    play(second, 140.0);
    play(first, 100.0);
    CHECK(waitFor([&] { return key.view().seconds > 70.0; }));
    CHECK(waitFor([&] { return key.view().parts.size() == 2; }));
    CHECK(key.parts().empty()); // not asked for
    key.severalKeys = true;
    const auto parts = key.parts();
    for (const auto& p : parts)
        std::printf("from %.2f s: %s %s\n", p.seconds, KeyModes::noteNames[static_cast<size_t>(p.key.root)], KeyModes::find(p.key.mode)->name);
    CHECK(parts.size() == 2 && sameNotes(parts[0].key, before) && sameNotes(parts[1].key, after));
    CHECK(std::abs(parts[1].seconds - 140.0) < 0.01); // on the bar

    const auto message = KeyProcessor::makeMessage(*key.key(), key.view(), true, true, parts);
    CHECK(message.changes.size() == 1 && std::abs(message.changes[0].seconds - 140.0) < 0.01);
    CHECK(sameNotes({message.root, message.mode}, before) && sameNotes({message.changes[0].root, message.changes[0].mode}, after));
    CHECK(!message.hasNoteCents);

    juce::MemoryBlock state;
    key.getStateInformation(state);
    KeyProcessor again;
    again.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    CHECK(again.severalKeys && again.parts().size() == 2 && std::abs(again.parts()[1].seconds - 140.0) < 0.01);
    // One key by hand is one key.
    again.choose(Key{7, 5});
    CHECK(again.parts().empty());
    key.setPlayHead(nullptr);
}

void readsFiles()
{
    const auto folder = juce::File::createTempFile("keytest");
    folder.createDirectory();
    const auto good = folder.getChildFile("beat.wav"), bad = folder.getChildFile("bad.wav");
    bad.replaceWithText("this is not audio");
    {
        const auto audio = beat(44100.0, 16.0, 0.0, 0.0);
        std::unique_ptr<juce::AudioFormatWriter> writer(juce::WavAudioFormat().createWriterFor(
            new juce::FileOutputStream(good), 44100.0, 2, 16, {}, 0));
        CHECK(writer != nullptr && writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    }
    KeyProcessor key;
    key.analyseFile(good);
    CHECK(key.view().readingFile);
    CHECK(waitFor([&] { return !key.view().readingFile; }));
    CHECK(key.view().found && !key.view().fileFailed && key.view().file == "beat.wav");
    CHECK(KeyModes::notes(key.key()->root, key.key()->mode) == KeyModes::notes(2, KeyModes::kMinor));
    key.analyseFile(bad);
    CHECK(waitFor([&] { return !key.view().readingFile; }));
    CHECK(key.view().fileFailed && !key.key());
    folder.deleteRecursively();
}
juce::Button* findButton(juce::Component& in, const juce::String& text)
{
    for (auto* child : in.getChildren())
    {
        if (auto* button = dynamic_cast<juce::Button*>(child); button != nullptr && button->getButtonText() == text) return button;
        if (auto* found = findButton(*child, text)) return found;
    }
    return nullptr;
}

#if JUCE_WINDOWS
/** The whole way through the window: drop the beat, press the switches and
    Send, with a stand-in PitchNet in this process. */
void window(const juce::File& pictures)
{
    const auto file = juce::File::createTempFile("dropped.wav");
    {
        const auto audio = beat(44100.0, 24.0, 40.0, 18.0);
        std::unique_ptr<juce::AudioFormatWriter> writer(juce::WavAudioFormat().createWriterFor(
            new juce::FileOutputStream(file), 44100.0, 2, 16, {}, 0));
        CHECK(writer != nullptr && writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    }
    // The plug-in is built without JUCE's modal loops, so pump Windows' own.
    const auto pump = [](int ms) {
        const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(ms);
        while (juce::Time::getMillisecondCounter() < end)
        {
            for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
            juce::Thread::sleep(2);
        }
    };
    KeyLink::Channel pitchNet;
    KeyLink::Message got;
    CHECK(!pitchNet.receive(1, got));
    KeyProcessor key;
    std::unique_ptr<juce::AudioProcessorEditor> editor(key.createEditor());
    auto& target = dynamic_cast<juce::FileDragAndDropTarget&>(*editor);
    const auto picture = [&](const juce::String& name) {
        if (pictures == juce::File()) return;
        const auto image = editor->createComponentSnapshot(editor->getLocalBounds(), true, 2.0f, juce::SoftwareImageType());
        const auto out = pictures.getChildFile(name + ".png");
        out.deleteFile();
        juce::FileOutputStream stream(out);
        juce::PNGImageFormat().writeImageToStream(image, stream);
    };
    CHECK(target.isInterestedInFileDrag({file.getFullPathName()}));
    CHECK(target.isInterestedInFileDrag({"C:\\beat.mp3"}) && !target.isInterestedInFileDrag({"C:\\song.flp"}));
    target.fileDragEnter({file.getFullPathName()}, 10, 10);
    picture("drop");
    const auto started = juce::Time::getMillisecondCounter();
    target.filesDropped({file.getFullPathName()}, 10, 10);
    while (key.view().readingFile && juce::Time::getMillisecondCounter() - started < 10000) pump(20);
    std::printf("a dropped 24 s beat is analysed in %d ms\n", static_cast<int>(juce::Time::getMillisecondCounter() - started));
    CHECK(key.view().found);
    pump(600);
    auto* tuning = findButton(*editor, "Send A4 tuning");
    auto* notes = findButton(*editor, "Send off-pitch notes");
    auto* send = findButton(*editor, "Send to PitchNet");
    CHECK(tuning != nullptr && notes != nullptr && send != nullptr);
    CHECK(tuning->getToggleState() && !notes->getToggleState() && notes->isEnabled() && send->isEnabled());
    notes->triggerClick();
    pump(600);
    CHECK(notes->getToggleState() && key.sendNotes);
    picture("ready");
    send->triggerClick();
    pump(600);
    CHECK(pitchNet.receive(1, got));
    CHECK(KeyModes::notes(got.root, got.mode) == KeyModes::notes(2, KeyModes::kMinor));
    CHECK(got.referenceHz == 450 && got.hasNoteCents && std::abs(got.cents[9] - 18.0f) < 4.0f);
    pitchNet.confirm();
    pump(600);
    CHECK(send->getButtonText() == "PitchNet has this key" && !send->isEnabled());
    picture("sent");
    // Any other key by hand can be sent again.
    key.choose(Key{0, KeyModes::kMajor});
    pump(600);
    CHECK(send->getButtonText() == "Send to PitchNet" && send->isEnabled());
    CHECK(findButton(*editor, "Heard " + juce::String(KeyModes::noteNames[static_cast<size_t>(key.view().keys[0].root)]) + " " +
                                  KeyModes::find(key.view().keys[0].mode)->name) != nullptr);
    picture("by-hand");
    file.deleteFile();

    // A song in three keys, dropped with "Several keys" on.
    const auto song = juce::File::createTempFile("song.wav");
    {
        std::unique_ptr<juce::AudioFormatWriter> writer(juce::WavAudioFormat().createWriterFor(
            new juce::FileOutputStream(song), 44100.0, 2, 16, {}, 0));
        CHECK(writer != nullptr);
        for (const int up : {0, 3, 1})
        {
            const auto audio = beat(44100.0, up == 3 ? 40.0 : 32.0, 0.0, 0.0, up);
            CHECK(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
        }
    }
    key.choose(std::nullopt);
    auto* several = findButton(*editor, "Several keys");
    CHECK(several != nullptr);
    several->triggerClick();
    target.filesDropped({song.getFullPathName()}, 10, 10);
    pump(200);
    while (key.view().readingFile && juce::Time::getMillisecondCounter() - started < 60000) pump(20);
    CHECK(!pitchNet.receive(1, got));
    pump(600);
    for (int i = 0; i < 9; ++i) editor->createComponentSnapshot(editor->getLocalBounds()); // the switches slide as they are drawn
    picture("several");
    CHECK(key.severalKeys && key.parts().size() == 3);
    CHECK(std::abs(key.parts()[1].seconds - 32.0) < 1.6 && std::abs(key.parts()[2].seconds - 72.0) < 1.6);
    CHECK(!pitchNet.receive(1, got)); // PitchNet is still there
    pump(600);
    CHECK(send->isEnabled());
    send->triggerClick();
    pump(600);
    CHECK(pitchNet.receive(1, got) && got.changes.size() == 2);
    song.deleteFile();
}
#endif
} // namespace

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    messages();
    hears();
    hearsKeyChanges();
    readsFiles();
#if JUCE_WINDOWS
    // Optional: a folder for pictures of the window.
    window(argc > 1 ? juce::File(juce::String::fromUTF8(argv[1])) : juce::File());
#else
    juce::ignoreUnused(argc, argv);
#endif
    std::puts("KeyPluginTests passed");
    return 0;
}
