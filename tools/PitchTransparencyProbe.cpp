// Offline quality probe. Input: int32 frame count, then float32 mono PCM
// (512 samples/frame), original Hz, target Hz, voiced flags as float32.
// Outputs: .renders contains the full neural control (no dense F0 reference)
// followed by the local neural render. .classic contains the PSOLA comparison.
// Headerless little-endian float32 at 44100 Hz. Never opens a DAW project.
#include "../Source/Audio/Synthesis/IncrementalSynthesizer.h"
#include "../Source/Utils/Constants.h"
#include "../Source/Utils/MelSpectrogram.h"
#include <fstream>
#include <iostream>
#include <cmath>

static bool compare(Vocoder& vocoder, const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    int32_t frames = 0;
    if (!in.read(reinterpret_cast<char*>(&frames), sizeof(frames)) ||
        frames < 16 || frames > 4096) return false;
    Project project;
    auto& a = project.getAudioData();
    a.sampleRate = SAMPLE_RATE;
    const int count = frames * HOP_SIZE;
    a.originalWaveform.setSize(1, count);
    std::vector<float> reference(frames), target(frames), mask(frames);
    auto read = [&](float* data, int n) {
        return in.read(reinterpret_cast<char*>(data), sizeof(float) * n).good()
            && std::all_of(data, data + n, [](float x) { return std::isfinite(x); });
    };
    if (!read(a.originalWaveform.getWritePointer(0), count) ||
        !read(reference.data(), frames) || !read(target.data(), frames) ||
        !read(mask.data(), frames)) return false;

    MelSpectrogram mel(SAMPLE_RATE, N_FFT, HOP_SIZE, NUM_MELS, FMIN, FMAX);
    a.melSpectrogram = mel.compute(a.originalWaveform.getReadPointer(0), count);
    if (a.getNumFrames() < frames) return false;
    a.melSpectrogram.resize(frames);
    a.basePitch.resize(frames);
    a.deltaPitch.assign(frames, 0);
    a.f0 = target;
    a.voicedMask.resize(frames);
    for (int i = 0; i < frames; ++i) {
        if (target[i] <= 0) return false;
        a.basePitch[i] = 69.0f + 12.0f * std::log2(target[i] / 440.0f);
        a.voicedMask[i] = mask[i] > 0.5f;
    }
    project.addNote(Note(0, frames, 60));
    auto& note = project.getNotes().front();
    // Force a render even for the zero-shift control.
    note.setBakedDeltaPitch(a.deltaPitch);
    std::ofstream out(path + ".renders", std::ios::binary);
    std::ofstream classic(path + ".classic", std::ios::binary);
    enum class Pass { Reference, Candidate, Psola };
    for (auto pass : {Pass::Reference, Pass::Candidate, Pass::Psola}) {
        a.waveform = a.originalWaveform;
        if (pass != Pass::Reference) a.denseF0 = reference;
        note.setDirty(true);
        note.setSynthDirty(true);
        project.markNoteEditDirtyRange(0, frames);
        bool done = false, ok = false;
        IncrementalSynthesizer synth;
        synth.setProject(&project);
        synth.setVocoder(&vocoder);
        synth.setSynthesisEngine(pass == Pass::Psola ? SynthesisEngineType::Psola
                                                      : SynthesisEngineType::Vocoder);
        synth.synthesizeRegion({}, [&](bool success) { ok = success; done = true; });
        for (int i = 0; i < 3000 && !done; ++i)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        auto& result = pass == Pass::Psola ? classic : out;
        if (!ok || !result.write(reinterpret_cast<const char*>(a.waveform.getReadPointer(0)),
                                 count * sizeof(float))) return false;
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    juce::ScopedJuceInitialiser_GUI gui;
    Vocoder vocoder;
    vocoder.setExecutionDevice("CPU");
    if (!vocoder.loadModel(juce::File::getCurrentWorkingDirectory().getChildFile(argv[1])))
        return 3;
    for (int i = 2; i < argc; ++i) {
        std::cout << argv[i] << std::endl;
        if (!compare(vocoder, argv[i])) return 4;
    }
    return 0;
}
