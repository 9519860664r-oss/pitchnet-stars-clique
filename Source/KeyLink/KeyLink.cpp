#include "KeyLink.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <algorithm>
#include <string>
#endif

namespace KeyLink
{
#if defined(_WIN32)
namespace
{
constexpr std::uint32_t kMagic = 0x4B4E5032; // "2PNK"
constexpr ULONGLONG kReceiverTimeoutMs = 3000;
constexpr int kMaxReceivers = 32;

// Plain fixed-size fields only: both DLLs map this block.
struct Receiver
{
    std::uint32_t processId;
    std::int32_t tracks;
    std::uint64_t lastSeenMs;
    std::uint64_t applied;
};

struct Block
{
    std::uint32_t magic;
    std::uint32_t targetProcess; // 0 = everyone
    std::uint64_t sequence;
    std::int32_t root, mode, referenceHz, hasNoteCents;
    std::uint32_t notesUsed;
    float cents[12];
    std::int32_t changes;
    struct
    {
        double seconds;
        std::int32_t root, mode;
    } change[Message::kMaxChanges];
    Receiver receivers[kMaxReceivers];
};
} // namespace

struct Channel::Impl
{
    HANDLE mutex = nullptr, mapping = nullptr;
    Block* block = nullptr;
    std::uint32_t self = 0;
    std::uint64_t sent = 0;     // sequence of the last message sent here
    std::uint32_t sentTo = 0;   // its target process
    std::uint64_t received = 0; // sequence of the last message taken
    std::uint64_t applied = 0;  // sequence of the last message confirmed
    bool listening = false;

    explicit Impl(const Options& options)
    {
        self = options.processId != 0 ? options.processId : GetCurrentProcessId();
        const std::wstring name = options.name != nullptr
                                      ? options.name
                                      : L"Local\\StarsClique.PitchNetKey.v2";
        mutex = CreateMutexW(nullptr, FALSE, (name + L".lock").c_str());
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(Block), name.c_str());
        if (mapping != nullptr)
            block = static_cast<Block*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block)));
        const Lock lock(*this);
        if (lock && block->magic != kMagic)
        {
            ZeroMemory(block, sizeof(Block)); // new pages are zero already
            block->magic = kMagic;
        }
    }

    ~Impl()
    {
        if (block != nullptr) UnmapViewOfFile(block);
        if (mapping != nullptr) CloseHandle(mapping);
        if (mutex != nullptr) CloseHandle(mutex);
    }

    struct Lock
    {
        explicit Lock(Impl& i) : impl(i)
        {
            if (impl.block == nullptr || impl.mutex == nullptr) return;
            const auto result = WaitForSingleObject(impl.mutex, 50);
            // Abandoned: the owner died. Every field is still a plain value.
            held = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        }
        ~Lock() { if (held) ReleaseMutex(impl.mutex); }
        explicit operator bool() const { return held; }
        Impl& impl;
        bool held = false;
    };

    static bool alive(const Receiver& r)
    {
        return r.processId != 0 && GetTickCount64() - r.lastSeenMs < kReceiverTimeoutMs;
    }

    Receiver* find(std::uint32_t processId)
    {
        for (auto& r : block->receivers)
            if (r.processId == processId && alive(r)) return &r;
        return nullptr;
    }

    /** Tracks a message would reach, and the process it would be sent to. */
    int reachable(std::uint32_t& target)
    {
        if (const auto* own = find(self); own != nullptr && own->tracks > 0)
        {
            target = self;
            return own->tracks;
        }
        target = 0;
        int tracks = 0;
        for (const auto& r : block->receivers)
            if (alive(r)) tracks += r.tracks;
        return tracks;
    }
};

Channel::Channel() : Channel(Options{}) {}
Channel::Channel(const Options& options) : impl(std::make_unique<Impl>(options)) {}
Channel::~Channel() { leave(); }

bool Channel::send(const Message& message)
{
    const Impl::Lock lock(*impl);
    if (!lock) return false;
    std::uint32_t target = 0;
    if (impl->reachable(target) == 0) return false;
    auto& b = *impl->block;
    b.targetProcess = target;
    b.root = message.root;
    b.mode = message.mode;
    b.referenceHz = message.referenceHz;
    b.hasNoteCents = message.hasNoteCents ? 1 : 0;
    b.notesUsed = message.notesUsed;
    for (std::size_t i = 0; i < 12; ++i) b.cents[i] = message.cents[i];
    b.changes = std::min(static_cast<int>(message.changes.size()), Message::kMaxChanges);
    for (int i = 0; i < b.changes; ++i)
    {
        const auto& c = message.changes[static_cast<std::size_t>(i)];
        b.change[i].seconds = c.seconds;
        b.change[i].root = c.root;
        b.change[i].mode = c.mode;
    }
    impl->sent = ++b.sequence;
    impl->sentTo = target;
    return true;
}

Status Channel::status()
{
    Status result;
    const Impl::Lock lock(*impl);
    if (!lock) return result;
    std::uint32_t target = 0;
    result.tracks = impl->reachable(target);
    result.elsewhere = result.tracks > 0 && target == 0;
    if (impl->sent != 0)
        for (const auto& r : impl->block->receivers)
            if (Impl::alive(r) && (impl->sentTo == 0 || r.processId == impl->sentTo) &&
                r.applied >= impl->sent)
                result.applied = true;
    return result;
}

bool Channel::receive(int tracks, Message& message)
{
    const Impl::Lock lock(*impl);
    if (!lock) return false;
    auto& b = *impl->block;
    auto* entry = impl->find(impl->self);
    if (entry == nullptr)
        for (auto& r : b.receivers)
            if (!Impl::alive(r))
            {
                entry = &r;
                *entry = {};
                entry->processId = impl->self;
                entry->applied = impl->applied;
                break;
            }
    if (entry != nullptr)
    {
        entry->tracks = tracks;
        entry->lastSeenMs = GetTickCount64();
    }
    if (!impl->listening)
    {
        impl->listening = true;
        impl->received = b.sequence;
        return false;
    }
    if (b.sequence == impl->received) return false;
    impl->received = b.sequence;
    if (b.targetProcess != 0 && b.targetProcess != impl->self) return false;
    message.root = b.root;
    message.mode = b.mode;
    message.referenceHz = b.referenceHz;
    message.hasNoteCents = b.hasNoteCents != 0;
    message.notesUsed = static_cast<std::uint16_t>(b.notesUsed & 0x0FFFu);
    for (std::size_t i = 0; i < 12; ++i) message.cents[i] = b.cents[i];
    message.changes.clear();
    for (int i = 0; i < std::clamp(b.changes, 0, Message::kMaxChanges); ++i)
        message.changes.push_back({b.change[i].seconds, b.change[i].root, b.change[i].mode});
    return true;
}

void Channel::confirm()
{
    const Impl::Lock lock(*impl);
    if (!lock) return;
    impl->applied = impl->received;
    if (auto* entry = impl->find(impl->self)) entry->applied = impl->applied;
}

void Channel::leave()
{
    if (!impl->listening) return;
    const Impl::Lock lock(*impl);
    if (lock)
        if (auto* entry = impl->find(impl->self)) *entry = {};
    impl->listening = false;
}

#else

struct Channel::Impl {};
Channel::Channel() : impl(std::make_unique<Impl>()) {}
Channel::Channel(const Options&) : impl(std::make_unique<Impl>()) {}
Channel::~Channel() = default;
bool Channel::send(const Message&) { return false; }
Status Channel::status() { return {}; }
bool Channel::receive(int, Message&) { return false; }
void Channel::confirm() {}
void Channel::leave() {}

#endif
} // namespace KeyLink
