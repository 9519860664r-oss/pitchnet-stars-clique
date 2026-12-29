#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

/**
 * The line between PitchNet Key (the key detector, its own plug-in DLL) and
 * every PitchNet in the session.
 *
 * Two plug-in DLLs do not share statics even inside one host, and some hosts
 * run plug-ins in separate processes, so the message travels through a small
 * named block of shared memory. Nothing here is called on the audio thread.
 *
 * Only Windows has an implementation; elsewhere the link reports no PitchNet.
 */
namespace KeyLink
{
struct Message
{
    int root = 0;        // 0 = C ... 11 = B
    int mode = 1;        // PitchNet's ScaleMode as an integer
    int referenceHz = 0; // A4; 0 leaves PitchNet's own value
    // Tuning of single notes. When set, PitchNet gets the key as a custom
    // scale: the notes in `notesUsed` (bit 0 = C), each moved by its cents.
    bool hasNoteCents = false;
    std::uint16_t notesUsed = 0;
    std::array<float, 12> cents{};
    // A track in more than one key: `root` and `mode` hold until the first of
    // these, and each holds until the next. Seconds on the host timeline.
    struct Change
    {
        double seconds = 0.0;
        int root = 0, mode = 1;
    };
    static constexpr int kMaxChanges = 64;
    std::vector<Change> changes;
};

/** What the sender can see of the other side. */
struct Status
{
    int tracks = 0;       // PitchNet instances that would get a message now
    bool applied = false; // the last message sent here has arrived
    bool elsewhere = false; // they live in another program or process
};

class Channel
{
public:
    Channel();
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    // Detector side.
    /** Sends to the PitchNets in this process, or, when there are none (a
        host that separates plug-ins), to every PitchNet of the user's
        session. False when nobody is there to receive it. */
    bool send(const Message& message);
    Status status();

    // PitchNet side: one receiver per process.
    /** Announces `tracks` instances and returns true when a new message for
        this process arrived. Messages sent before the first call are old. */
    bool receive(int tracks, Message& message);
    /** Confirms the message from the last receive() took effect. */
    void confirm();
    /** Stops being listed as a receiver. */
    void leave();

    /** Tests: act as another process / use a private block. */
    struct Options
    {
        std::uint32_t processId = 0; // 0 = the real one
        const wchar_t* name = nullptr;
    };
    explicit Channel(const Options& options);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace KeyLink
