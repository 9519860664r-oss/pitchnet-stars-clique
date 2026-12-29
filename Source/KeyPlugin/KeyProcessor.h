#pragma once

#include "../KeyLink/KeyLink.h"
#include "KeyDetector.h"
#include "KeyModes.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <optional>

/**
 * PitchNet Key: sits on the beat, passes it through untouched, finds its key,
 * tuning and out-of-tune notes, and sends them to PitchNet.
 *
 * The audio thread only copies samples into a FIFO; one worker thread owns
 * the detector.
 */
class KeyProcessor final : public juce::AudioProcessor, private juce::Thread
{
public:
    // A note is called out of tune from this many cents.
    static constexpr float kOutOfTuneCents = 10.0f;

    struct Key
    {
        int root = 0, mode = KeyModes::kMajor;
        bool operator==(const Key& o) const { return root == o.root && mode == o.mode; }
    };
    /** A stretch of the project in one key. */
    struct Part
    {
        double seconds = 0.0, length = 0.0;
        Key key;
    };
    /** What is known about the beat, for the window. */
    struct View
    {
        bool found = false;
        std::array<Key, 3> keys{}; // detected, most likely first
        std::array<float, 3> probability{};
        double referenceHz = 440.0;
        std::array<float, 12> cents{}; // only the out-of-tune notes, else 0
        double seconds = 0.0;          // listened to so far
        std::vector<Part> parts;       // in order of time; one when the key never changes
        juce::String file;             // the file it came from, if one was dropped
        bool readingFile = false, fileFailed = false;
    };

    KeyProcessor();
    ~KeyProcessor() override;

    View view() const;
    /** Input level now, 0..1, for the window. */
    float level() const { return inputLevel.load(); }

    /** The key to send: the one chosen by hand, or the detected one. */
    std::optional<Key> key() const;
    std::optional<Key> chosen() const;
    void choose(std::optional<Key> key);
    /** The parts to send: none unless several keys are wanted and heard, and
        no key was chosen by hand. Changes sit on the bars of the project. */
    std::vector<Part> parts() const;

    /** Forgets what was heard and listens afresh. */
    void listenAgain();
    /** Detects a file instead of the channel, until listenAgain(). */
    void analyseFile(const juce::File& file);

    std::atomic<bool> sendTuning{true}, sendNotes{false}, severalKeys{false};
    /** The person changed something: the project has something to save. */
    void changedByHand();

    /** Message thread. */
    bool send();
    KeyLink::Status linkStatus() { return link.status(); }
    /** True for a moment after send(), while what it sent is still what it
        would send. Later PitchNet may have been given another key. */
    bool justSent() const;

    static KeyLink::Message makeMessage(Key key, const View& view, bool tuning, bool notes,
                                        const std::vector<Part>& parts = {});

    void prepareToPlay(double sampleRate, int blockSize) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock& data) override;
    void setStateInformation(const void* data, int size) override;

private:
    void run() override;
    bool readFile(const juce::File& file);
    void publish(const KeyDetector::Result& result);

    mutable juce::CriticalSection lock; // `current`, `pinned`, `nextFile`
    View current;
    std::optional<Key> pinned;
    juce::File nextFile;

    juce::AbstractFifo fifo{1};
    std::vector<float> queue;
    // Where in the project the queued sound belongs: a mark wherever time does
    // not simply run on. Positions count samples since prepareToPlay.
    struct Mark
    {
        juce::int64 at = 0;
        double seconds = 0.0; // NaN: nowhere, the transport stands
    };
    juce::AbstractFifo markFifo{512};
    std::array<Mark, 512> marks{};
    juce::int64 written = 0, consumed = 0;
    double nextSeconds = 0.0;
    bool timeKnown = false;
    std::atomic<double> barSeconds{0.0}, firstBar{0.0}; // the bars of the project

    std::atomic<double> inputRate{0.0};
    std::atomic<bool> restart{false}, fromFile{false};
    // A result from before (the project's, or at another sample rate) stands
    // until as much has been heard again.
    double heldSeconds = 0.0;
    std::atomic<float> inputLevel{0.0f};
    juce::CriticalSection queueLock; // the queue's size against prepareToPlay

    KeyLink::Channel link;
    std::optional<KeyLink::Message> lastSent;
    juce::uint32 sentAt = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KeyProcessor)
};
