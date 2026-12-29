#include "NoteMacros.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NoteMacros
{
std::vector<Span> quantizeStarts(const std::vector<Span>& notes, double gridFrames,
                                 double originFrame, double intensity,
                                 const std::vector<int>& references,
                                 int maxReachFrames,
                                 const std::vector<bool>& movable,
                                 const std::vector<int>& leads)
{
    // What a note keeps at least when its neighbour lands on the same line.
    constexpr int shortest = 8;
    const auto leadOf = [&leads](size_t i) { return i < leads.size() ? leads[i] : 0; };
    std::vector<Span> result = notes;
    const double amount = std::clamp(intensity, 0.0, 1.0);
    for (size_t i = 0; i < notes.size(); ++i)
    {
        // Notes outside the selection (and rests) keep their start; only
        // their end follows a connected note that moves.
        if (!movable.empty() && (i >= movable.size() || !movable[i]))
            continue;
        const auto& note = notes[i];
        double target = note.start;
        if (!references.empty())
        {
            int best = -1, bestDistance = std::numeric_limits<int>::max();
            for (int ref : references)
            {
                const int d = std::abs(ref - note.start);
                if (d < bestDistance) { bestDistance = d; best = ref; }
            }
            if (best >= 0 && (maxReachFrames <= 0 || bestDistance <= maxReachFrames))
                target = best;
        }
        else if (gridFrames > 0.0)
        {
            target = originFrame +
                     std::round((note.start - originFrame) / gridFrames) * gridFrames;
        }

        int start = static_cast<int>(std::lround(note.start + (target - note.start) * amount));
        const int lead = leadOf(i);
        start = std::min(start, note.end - 1);
        if (i > 0)
        {
            // Two notes on one grid line: the second stays behind the first
            // by as much as it was, rather than cutting it to nothing.
            const auto& previous = notes[i - 1];
            const int room = std::min({shortest, previous.end - previous.start, note.start - lead - previous.start});
            if (start - lead < result[i - 1].start + room)
                start = std::max(result[i - 1].start + (note.start - previous.start), result[i - 1].start + room + lead);
            start = std::max(std::min(start, note.end - 1), result[i - 1].start + 1 + lead);
        }
        start = std::max(lead, start);
        result[i].start = start;

        // A connected previous note follows with its end; any other only gives way.
        if (i > 0 && (notes[i - 1].end == note.start - lead || result[i - 1].end > start - lead))
            result[i - 1].end = start - lead;
    }
    return result;
}

std::vector<AlignedNote> alignToReference(const std::vector<Span>& notes,
                                          const std::vector<float>& midi,
                                          const std::vector<RefNote>& references,
                                          const AlignOptions& options)
{
    std::vector<AlignedNote> result(notes.size());
    std::vector<bool> taken(references.size(), false);
    const double t = std::clamp(options.timingIntensity, 0.0, 1.0);
    const double p = std::clamp(options.pitchIntensity, 0.0, 1.0);

    for (size_t i = 0; i < notes.size(); ++i)
    {
        const auto& note = notes[i];
        auto& out = result[i];
        out.span = note;
        out.midi = i < midi.size() ? midi[i] : 0.0f;

        // Most overlap first; otherwise the nearest start within reach.
        int best = -1, bestOverlap = 0, bestDistance = std::numeric_limits<int>::max();
        for (size_t r = 0; r < references.size(); ++r)
        {
            if (taken[r])
                continue;
            const auto& ref = references[r];
            const int overlap = std::min(note.end, ref.end) - std::max(note.start, ref.start);
            const int distance = std::abs(ref.start - note.start);
            if (overlap > bestOverlap ||
                (bestOverlap == 0 && overlap <= 0 && distance < bestDistance &&
                 distance <= options.maxReachFrames))
            {
                best = static_cast<int>(r);
                bestOverlap = std::max(0, overlap);
                bestDistance = distance;
            }
        }
        if (best < 0)
            continue;
        taken[static_cast<size_t>(best)] = true;
        out.reference = best;
        const auto& ref = references[static_cast<size_t>(best)];

        int start = static_cast<int>(std::lround(note.start + (ref.start - note.start) * t));
        int end = options.alignEnds
                      ? static_cast<int>(std::lround(note.end + (ref.end - note.end) * t))
                      : note.end;
        if (end <= start)
            end = start + 1;
        out.span = {std::max(0, start), end};

        if (options.pitchMode != 0)
        {
            const double interval = options.pitchMode == 2 ? options.intervalSemitones : 0.0;
            const double target = ref.midi + interval;
            out.midi = static_cast<float>(out.midi + (target - out.midi) * p);
        }
    }

    // Keep notes in order and apart: a note may not start before the
    // previous one ends after alignment moved them.
    for (size_t i = 1; i < result.size(); ++i)
    {
        auto& prev = result[i - 1].span;
        auto& cur = result[i].span;
        if (cur.start < prev.end)
        {
            if (cur.start <= prev.start)
                cur.start = prev.start + 1;
            prev.end = cur.start;
        }
        if (cur.end <= cur.start)
            cur.end = cur.start + 1;
    }
    return result;
}

namespace
{
bool canBeLevelled(const std::vector<float>& levels, float loudest, size_t i)
{
    return levels[i] >= loudest - 50.0f; // otherwise there is nothing in it
}
} // namespace

std::pair<float, float> levelRange(const std::vector<float>& levelsDb,
                                   const std::vector<int>& lengthsFrames,
                                   int minFramesForQuiet)
{
    if (levelsDb.empty())
        return {0.0f, 0.0f};
    const float loudest = *std::max_element(levelsDb.begin(), levelsDb.end());
    float quietest = loudest;
    for (size_t i = 0; i < levelsDb.size(); ++i)
        if (canBeLevelled(levelsDb, loudest, i) &&
            (i >= lengthsFrames.size() || lengthsFrames[i] >= minFramesForQuiet))
            quietest = std::min(quietest, levelsDb[i]);
    return {quietest, loudest};
}

std::vector<float> rangeGains(const std::vector<float>& levelsDb,
                              const std::vector<int>& lengthsFrames,
                              float floorDb, float ceilingDb, int minFramesForQuiet)
{
    std::vector<float> gains(levelsDb.size(), 0.0f);
    if (levelsDb.empty())
        return gains;
    const float loudest = *std::max_element(levelsDb.begin(), levelsDb.end());
    for (size_t i = 0; i < levelsDb.size(); ++i)
    {
        if (levelsDb[i] > ceilingDb)
            gains[i] = ceilingDb - levelsDb[i];
        else if (levelsDb[i] < floorDb && canBeLevelled(levelsDb, loudest, i) &&
                 (i >= lengthsFrames.size() || lengthsFrames[i] >= minFramesForQuiet))
            gains[i] = floorDb - levelsDb[i];
    }
    return gains;
}
} // namespace NoteMacros
