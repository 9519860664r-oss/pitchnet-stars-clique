#include "../Source/Audio/EditorController.h"
#include "../Source/Plugin/PluginRenderState.h"
#include "../Source/Utils/Constants.h"
#include "TestAssert.h"
#include <cmath>
#include <iostream>

static void delayedPreviewUsesTheRightSplices()
{
    Project editor, backend, sibling;
    PluginRenderSplices cache;
    PluginRenderState renders;
    auto gesture = std::make_shared<PitchDrawSplices>(&editor);
    editor.pitchDrawSplices = gesture;
    CHECK(cache.forRender(editor, editor) == gesture);
    // Applying the stroke clears the editor's weak reference before the
    // linked processor gets to start the render.
    renders.begin(editor, 10, cache.forRender(editor, editor), true);
    std::weak_ptr<PitchDrawSplices> original = gesture;
    editor.pitchDrawSplices.reset();
    gesture.reset();
    auto delayed = renders.current();
    CHECK(delayed && delayed->deferred && delayed->notesRevision == 10);
    CHECK(delayed->preview && delayed->preview == original.lock());
    CHECK(renders.covers(editor) && !renders.covers(backend));
    auto running = renders.begin(editor, 10, delayed->preview, false);
    CHECK(!renders.finish(delayed));
    CHECK(renders.current() == running);
    delayed.reset();
    CHECK(renders.finish(running));
    running.reset();
    CHECK(original.expired() && !renders.current());

    // A copied ARA or co-edit backend must not share a mutable edge map
    // with the editor or any other worker. Only one gesture may reuse it.
    gesture = std::make_shared<PitchDrawSplices>(&editor);
    editor.pitchDrawSplices = gesture;
    backend = editor;
    auto copied = cache.forRender(editor, backend);
    CHECK(copied && copied != gesture && copied->owner == &backend);
    juce::AudioBuffer<float> clip(1, 8);
    clip.clear();
    clip.setSample(0, 4, 0.5f);
    copied->remember(clip, 4, 2);
    clip.setSample(0, 4, -0.5f);
    cache.forRender(editor, backend)->restore(clip.getWritePointer(0), 0, 0, 8, 4);
    CHECK(clip.getSample(0, 4) == 0.5f);
    CHECK(cache.forRender(backend, backend) == copied);
    auto other = cache.forRender(editor, sibling);
    CHECK(other && other != copied && other->owner == &sibling);
    auto next = std::make_shared<PitchDrawSplices>(&editor);
    editor.pitchDrawSplices = next;
    CHECK(cache.forRender(editor, sibling) != other);
    editor.pitchDrawSplices.reset();
    CHECK(!cache.forRender(editor, sibling));
    CHECK(!cache.forRender(backend, sibling)); // Stale gesture of another project.
    renders.begin(backend, 11, copied, true);
    renders.clear();
    CHECK(!renders.covers(backend));
}

// Submit several edits before JUCE delivers the first render completion.
// The retry must use the last edit's callback, including its registry revision.
int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    delayedPreviewUsesTheRightSplices();
    setPreferredSynthesisEngine(SynthesisEngineType::Psola);
    EditorController controller(false);
    auto& project = *controller.getProject();
    auto& audio = project.getAudioData();
    constexpr int frames = 96;
    audio.sampleRate = SAMPLE_RATE;
    audio.waveform.setSize(1, frames * HOP_SIZE);
    for (int i = 0; i < audio.waveform.getNumSamples(); ++i)
        audio.waveform.setSample(0, i, 0.2f * std::sin(juce::MathConstants<float>::twoPi * 220 * i / SAMPLE_RATE));
    audio.originalWaveform = audio.waveform;
    audio.f0.assign(frames, 220.0f);
    audio.rawF0 = audio.denseF0 = audio.f0;
    audio.voicedMask.assign(frames, true);
    audio.basePitch.assign(frames, 57.0f);
    audio.deltaPitch.assign(frames, 0.0f);
    audio.melSpectrogram.assign(frames, std::vector<float>(1, 0.0f));
    project.addNote(Note(5, frames - 5, 57.0f));
    auto& note = project.getNotes().front();
    note.setPitchOffset(1.0f);
    note.setDirty(true);
    note.setSynthDirty(true);
    std::atomic<bool> pending{false};
    std::vector<int> completed;
    const auto submit = [&](int revision) {
        controller.resynthesizeIncrementalAsync(project, {}, [&, revision](bool success) {
            CHECK(success);
            completed.push_back(revision);
        }, pending, true);
    };
    submit(1);
    CHECK(controller.getIncrementalSynth()->isSynthesizing());
    submit(2);
    submit(3);
    CHECK(pending.load());
    for (int i = 0; i < 250 && completed.empty(); ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(completed == std::vector<int>{3});
    CHECK(!pending.load() && !controller.getIncrementalSynth()->isSynthesizing());

    // A rapid Cancel restores the waveform only after the first job releases it.
    note.setDirty(true);
    note.setSynthDirty(true);
    submit(4);
    bool restored = false;
    controller.resynthesizeIncrementalAsync(project, {}, [&](bool ok) {
        CHECK(ok && restored);
        completed.push_back(5);
    }, pending, true, [&] {
        CHECK(!controller.getIncrementalSynth()->isSynthesizing());
        project.clearAllDirty();
        restored = true;
        return true;
    });
    CHECK(!restored && pending.load());
    for (int i = 0; i < 250 && !restored; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(restored && completed.size() == 2 && completed.back() == 5);
    completed.clear();

    // A newer edit to the same linked backend must keep its dirty flag until
    // the coordinator flushes it. The previous queued retry must not run.
    note.setDirty(true);
    note.setSynthDirty(true);
    controller.resynthesizeIncrementalAsync(project, {}, [&](bool ok) {
        CHECK(!ok);
    }, pending, true);
    submit(6);
    controller.deferIncrementalRender(pending);
    for (int i = 0; i < 250 && controller.getIncrementalSynth()->isSynthesizing(); ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(!pending.load() && completed.empty() && project.hasDirtyNotes());
    submit(7);
    for (int i = 0; i < 250 && completed.empty(); ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(completed == std::vector<int>{7});

    // Switching projects while a retry is pending must discard both requests.
    note.setDirty(true);
    note.setSynthDirty(true);
    submit(8);
    submit(9);
    CHECK(pending.load());
    controller.setProject(std::make_unique<Project>());
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    CHECK(completed == std::vector<int>{7});
    std::cout << "Latest render callback and project replacement passed" << std::endl;
}
