// PitchNet Key -> PitchNet: the message, what PitchNet does with it, and the
// detector itself on tones with a known answer.
#include "../Source/KeyLink/KeyLink.h"
#include "../Source/KeyPlugin/KeyDetector.h"
#include "../Source/KeyPlugin/KeyModes.h"
#include "../Source/Models/Project.h"
#include "../Source/Utils/ScaleUtils.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace
{
void scalesMatchPitchNet()
{
    for (const auto& mode : KeyModes::all)
        CHECK(mode.steps == ScaleUtils::getIntervalMaskForMode(static_cast<ScaleMode>(mode.id)));
    CHECK(KeyModes::notes(9, KeyModes::kMinor) == KeyModes::notes(0, KeyModes::kMajor));
    CHECK(KeyModes::notes(11, KeyModes::kMajor) == 0b110101011010);
}

#if defined(_WIN32)
void messagesArrive()
{
    const std::wstring name = L"Local\\StarsClique.PitchNetKey.test" + std::to_wstring(juce::Time::getHighResolutionTicks());
    KeyLink::Channel key(KeyLink::Channel::Options{10, name.c_str()});
    KeyLink::Channel same(KeyLink::Channel::Options{10, name.c_str()});  // PitchNet in the same host
    KeyLink::Channel other(KeyLink::Channel::Options{20, name.c_str()}); // and in another program
    KeyLink::Message sent, got;
    sent.root = 8;
    sent.mode = 2;
    sent.referenceHz = 450;
    sent.hasNoteCents = true;
    sent.notesUsed = 0b110101011010;
    sent.cents[4] = -11.5f;
    sent.changes = {{12.5, 3, 1}, {40.0, 5, 2}};

    CHECK(!key.send(sent)); // nobody there
    CHECK(key.status().tracks == 0);

    // Only the other program has PitchNets: they get it.
    CHECK(!other.receive(3, got));
    CHECK(key.status().tracks == 3);
    CHECK(key.send(sent));
    CHECK(!key.status().applied);
    CHECK(other.receive(3, got));
    CHECK(got.root == 8 && got.mode == 2 && got.referenceHz == 450 && got.hasNoteCents);
    CHECK(got.notesUsed == sent.notesUsed && got.cents == sent.cents);
    CHECK(got.changes.size() == 2 && got.changes[1].seconds == 40.0 && got.changes[1].root == 5 && got.changes[1].mode == 2);
    other.confirm();
    CHECK(key.status().applied);
    CHECK(!other.receive(3, got)); // once

    // A PitchNet opened later does not take the old message...
    CHECK(!same.receive(2, got));
    CHECK(!same.receive(2, got));
    // ...and from now on this host's own PitchNets are the ones addressed.
    CHECK(key.status().tracks == 2);
    sent.root = 1;
    sent.changes.clear(); // one key again
    CHECK(key.send(sent));
    CHECK(!other.receive(3, got));
    CHECK(same.receive(2, got) && got.root == 1 && got.changes.empty());
    CHECK(!key.status().applied);
    same.confirm();
    CHECK(key.status().applied);
    same.leave();
    CHECK(key.status().tracks == 3);
}
#endif

/** Chords i-VI-III-VII of a minor key, `tuning` cents sharp, one note off. */
std::vector<float> beat(double rate, int minorRoot, double tuning, int offNote, double offCents)
{
    static const int chords[4][4] = {{0, 12, 15, 19}, {-4, 8, 12, 15}, {3, 15, 19, 22}, {-2, 10, 14, 17}};
    std::vector<float> out(static_cast<size_t>(rate * 32.0));
    for (size_t bar = 0; bar < 16; ++bar)
        for (int v = 0; v < 4; ++v)
        {
            const int note = 36 + minorRoot + chords[bar % 4][v];
            const double cents = tuning + (note % 12 == offNote ? offCents : 0.0);
            const double f = 440.0 * std::pow(2.0, (note - 69 + cents / 100.0) / 12.0);
            const auto start = static_cast<size_t>(rate * 2.0 * static_cast<double>(bar));
            for (size_t i = 0; i < static_cast<size_t>(rate * 2.0); ++i)
            {
                const double t = static_cast<double>(i) / rate, fade = std::exp(-t * 1.2);
                for (int h = 1; h <= 5; ++h)
                    out[start + i] += static_cast<float>(0.12 / (h * h) * fade * std::sin(2.0 * juce::MathConstants<double>::pi * f * h * t));
            }
        }
    return out;
}

void detectorHearsKeyTuningAndOffNotes()
{
    for (const double rate : {44100.0, 48000.0, 96000.0})
        for (const int root : {0, 5, 8, 11})
        {
            const double tuning = root == 5 ? 40.0 : root == 8 ? -32.0 : 0.0;
            const int off = (root + 7) % 12; // the fifth, in the first and third chords
            const auto audio = beat(rate, root, tuning, off, root == 0 ? 0.0 : 18.0);
            KeyDetector detector;
            detector.prepare(rate);
            for (size_t at = 0; at < audio.size(); at += 333) // any block size
                detector.push(audio.data() + at, static_cast<int>(std::min<size_t>(333, audio.size() - at)));
            const auto r = detector.analyse();
            CHECK(r.valid);
            const auto notes = KeyModes::notes(r.keys[0].root, r.keys[0].minor ? 2 : 1);
            std::printf("%.0f Hz, %s minor: heard %s %s, A4 %.2f, note %s %+.1f ct\n", rate, KeyModes::noteNames[root],
                        KeyModes::noteNames[r.keys[0].root], r.keys[0].minor ? "minor" : "major", r.referenceHz,
                        KeyModes::noteNames[off], r.notes[off].cents);
            CHECK(notes == KeyModes::notes(root, 2)); // the relative major has the same notes
            CHECK(std::abs(1200.0 * std::log2(r.referenceHz / 440.0) - tuning) < 2.0);
            for (int n = 0; n < 12; ++n)
                CHECK(std::abs(r.notes[n].cents - (n == off && root != 0 ? 18.0f : 0.0f)) < 3.0f);
        }
    KeyDetector silent;
    const std::vector<float> nothing(44100 * 10);
    silent.push(nothing.data(), static_cast<int>(nothing.size()));
    CHECK(!silent.analyse().valid);
}
} // namespace

int main()
{
    scalesMatchPitchNet();
#if defined(_WIN32)
    messagesArrive();
#endif
    detectorHearsKeyTuningAndOffNotes();
    std::puts("KeyLinkTests passed");
    return 0;
}
