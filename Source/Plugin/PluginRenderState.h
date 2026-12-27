#pragma once

#include "../Audio/Synthesis/PitchDrawSplices.h"
#include "../Models/Project.h"
#include "../Models/ProjectSerializer.h"
#include <atomic>
#include <cstdint>
#include <memory>

// The region canvas and co-edited tracks render into a different Project.
// Keep their splice windows local to that backend's serialized apply worker.
class PluginRenderSplices {
public:
  std::shared_ptr<PitchDrawSplices> forRender(const Project &source, Project &backend) {
    auto gesture = source.pitchDrawSplices.lock();
    if (gesture && gesture == lastGesture.lock() && copy && copy->owner == &backend)
      return copy;
    lastGesture.reset();
    copy.reset();
    if (!gesture || gesture->owner != &source)
      return {};
    if (&source == &backend)
      return gesture;
    lastGesture = gesture;
    copy = std::make_shared<PitchDrawSplices>(&backend);
    return copy;
  }

private:
  std::weak_ptr<PitchDrawSplices> lastGesture;
  std::shared_ptr<PitchDrawSplices> copy;
};

// A double can wait for its lead, and the renderer can wait for a model or
// a cancelled job. Keep the exact preview alive through all three waits.
class PluginRenderState {
public:
  struct Request {
    Project *project;
    std::uint64_t notesRevision;
    std::shared_ptr<PitchDrawSplices> preview;
    bool deferred;
    std::shared_ptr<const Project> playback, edit;
  };
  using Ticket = std::shared_ptr<const Request>;

  Ticket begin(Project &project, std::uint64_t revision,
               std::shared_ptr<PitchDrawSplices> preview, bool deferred,
               std::shared_ptr<const Project> playback = {}, Ticket staged = {}) {
    // Host state may be requested from another thread before synthesis
    // finishes. Freeze notes and curves now, never the writable waveform.
    std::shared_ptr<const Project> edit;
    if (staged)
      edit = staged->edit;
    else if (playback && (project.hasDirtyNotes() || project.hasF0DirtyRange())) {
      auto guide = project.makeLightCopy(false, false);
      guide->setMacroParameters(std::make_shared<MacroParameters>(*project.getMacroParameters()));
      edit = std::move(guide);
    }
    auto request = std::make_shared<const Request>(
        Request{&project, revision, std::move(preview), deferred, std::move(playback), std::move(edit)});
    std::atomic_store(&pending, request);
    return request;
  }

  Ticket current() const { return std::atomic_load(&pending); }
  bool covers(const Project &project) const {
    const auto request = current();
    return request && request->project == &project;
  }
  bool finish(Ticket request) {
    return std::atomic_compare_exchange_strong(&pending, &request, Ticket{});
  }
  void clear() { std::atomic_store(&pending, Ticket{}); }

private:
  Ticket pending;
};

// Only immutable audio is read off the message thread. The shared controls
// and replace ranges may still change while a linked track is being prepared.
class HeadlessProjectCopy {
public:
  explicit HeadlessProjectCopy(std::shared_ptr<const Project> project)
      : source(std::move(project)) {}

  void copyAudio() {
    audio = source->getAudioData();
    if (audio.deferredMel)
      ProjectSerializer::restoreMel(audio);
  }

  std::unique_ptr<Project> takeFor(const std::shared_ptr<const Project> &current) {
    if (!source || current != source)
      return {};
    auto project = source->makeLightCopy(false, false);
    project->getAudioData() = std::move(audio);
    source.reset();
    return std::make_unique<Project>(std::move(*project));
  }

private:
  std::shared_ptr<const Project> source;
  AudioData audio;
};
