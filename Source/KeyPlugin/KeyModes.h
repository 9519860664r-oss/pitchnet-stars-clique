#pragma once

#include <array>
#include <cstdint>

/** PitchNet's scales as PitchNet Key names and sends them: the same numbers
    as ScaleMode and the same notes as ScaleUtils (KeyLinkTests compares). */
namespace KeyModes
{
struct Mode
{
    int id;
    const char* name;
    std::uint16_t steps; // bit n = n semitones above the root
};

constexpr int kMajor = 1, kMinor = 2;

constexpr std::array<Mode, 14> all{{
    {1, "Major", 0b101010110101},
    {2, "Minor", 0b010110101101},
    {5, "Harmonic Minor", 0b100110101101},
    {9, "Melodic Minor", 0b101010101101},
    {4, "Dorian", 0b011010101101},
    {12, "Phrygian", 0b010110101011},
    {13, "Phrygian Dominant", 0b010110110011},
    {7, "Lydian", 0b101011010101},
    {11, "Mixolydian", 0b011010110101},
    {6, "Locrian", 0b010101101011},
    {8, "Major Pentatonic", 0b001010010101},
    {10, "Minor Pentatonic", 0b010010101001},
    {3, "Blues", 0b010011101001},
    {14, "Whole Tone", 0b010101010101},
}};

constexpr const Mode* find(int id)
{
    for (const auto& mode : all)
        if (mode.id == id) return &mode;
    return nullptr;
}

/** The notes of a key, bit 0 = C. */
constexpr std::uint16_t notes(int root, int mode)
{
    const auto* found = find(mode);
    const unsigned steps = found != nullptr ? found->steps : 0u;
    return static_cast<std::uint16_t>(((steps << root) | (steps >> (12 - root))) & 0x0FFFu);
}

constexpr std::array<const char*, 12> noteNames{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
} // namespace KeyModes
