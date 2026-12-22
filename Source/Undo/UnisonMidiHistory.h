#pragma once

#include "../Models/Note.h"

// A chord or selection can combine independent tracks and multiple doubles.
// Capture each note's own automatic reference at the time of the gesture.
class UnisonMidiHistory
{
public:
    explicit UnisonMidiHistory(const std::vector<Note*>& notes)
    {
        for (size_t i = 0; i < notes.size(); ++i)
            if (notes[i] && notes[i]->hasUnisonTarget())
            {
                if (references.empty()) references.resize(notes.size(), -10000.0f);
                references[i] = notes[i]->getUnisonTargetMidi();
            }
    }

    float rebase(const Note& note, size_t index, float midi) const
    {
        return index < references.size() ? note.rebaseUnisonMidi(midi, references[index]) : midi;
    }

private:
    std::vector<float> references;
};
