#pragma once

#include <array>
#include <vector>

/**
 * The small neural network that names a key from the notes of a beat.
 *
 * Input: frames of 84 semitones (C1..B7), about 0.19 s each; four frames make
 * a step. Output per step: how much each of the 24 keys fits, and how much the
 * step has to say. The same weights read all twelve transpositions, so a key
 * learnt in C is known in F#. Weights: KeyNetWeights.cpp, written by
 * tools/key/train.py.
 */
namespace KeyNet
{
constexpr int kPitches = 84, kStepFrames = 4;
/** An output is final once this many later steps are known. */
constexpr int kReach = 6;

struct Step
{
    std::array<float, 24> key{}; // 12 major roots from C, then 12 minor
    float weight = 0.0f;
};

/** `frames` holds steps * kStepFrames rows of kPitches. */
std::vector<Step> run(const std::vector<float>& frames, int steps);

namespace Weights
{
extern const unsigned int data[];
}
} // namespace KeyNet
