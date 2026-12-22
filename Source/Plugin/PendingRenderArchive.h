#pragma once

#include "PluginRenderState.h"
#include "../Models/ProjectSerializer.h"
#include <algorithm>
#include <limits>

// A host can save before a queued edit has produced audio. Store its frozen
// notes and curves in the usual archive alongside the last complete buffers.
// Older readers stop at the archive length. New readers resume just the dirty
// ranges recorded after it, including the previous boundaries of moved notes.
namespace PendingRenderArchive {
constexpr int magic = 0x504e5251; // PNRQ
constexpr int version = 1;
constexpr size_t maxNotes = 262144; // at most 2.25 MiB of resume data
constexpr int headerBytes = 6 * 4;
constexpr int noteBytes = 1 + 2 * 4;

// Replace ranges and shared key settings can be published after a render
// starts. Freeze just those fields with the archive. The same guide survives
// a deferred render starting, but a newer edit must use its own metadata.
class Metadata {
public:
  Metadata() = default;
  Metadata(const PluginRenderState::Ticket &request, const std::shared_ptr<const Project> &playback) {
    if (request && request->edit && playback && request->playback == playback) {
      guide = request->edit;
      controls = std::make_shared<const MacroParameters>(*playback->getMacroParameters());
      ranges = playback->getReplaceRanges();
    }
  }

  std::shared_ptr<const Project> apply(const std::shared_ptr<const Project> &edit) const {
    if (!edit || !controls || guide.lock() != edit)
      return edit;
    auto updated = edit->makeLightCopy(false, false);
    updated->setMacroParameters(std::make_shared<MacroParameters>(*controls));
    updated->setReplaceRanges(ranges);
    return updated;
  }

private:
  std::weak_ptr<const Project> guide;
  std::shared_ptr<const MacroParameters> controls;
  std::vector<std::pair<double, double>> ranges;
};

inline std::shared_ptr<const Project> editFor(
    const PluginRenderState::Ticket &request, const std::shared_ptr<const Project> &playback,
    const Metadata &metadata = {}) {
  if (!request || !request->edit || !playback || request->playback != playback)
    return {};
  const auto &edit = *request->edit;
  const auto &audio = edit.getAudioData();
  const auto &source = playback->getAudioData();
  if (source.waveform.getNumSamples() == 0 || source.originalWaveform.getNumSamples() == 0 ||
      audio.sampleRate != source.sampleRate || audio.timelineOffsetSeconds != source.timelineOffsetSeconds ||
      audio.f0.empty() || audio.f0.size() > std::numeric_limits<int>::max() ||
      audio.f0.size() != source.f0.size() || audio.rawF0 != source.rawF0 ||
      edit.getAudioSha256() != playback->getAudioSha256() || edit.getNotes().size() > maxNotes)
    return {};
  return metadata.apply(request->edit);
}

inline bool write(juce::OutputStream &out, const Project &edit) {
  if (edit.getNotes().size() > maxNotes)
    return false;
  const auto [start, end] = edit.getF0DirtyRange();
  if (!out.writeInt(magic) || !out.writeInt(version) ||
      !out.writeInt(static_cast<int>(edit.getAudioData().f0.size())) ||
      !out.writeInt(start) || !out.writeInt(end) ||
      !out.writeInt(static_cast<int>(edit.getNotes().size())))
    return false;
  for (const auto &note : edit.getNotes()) {
    const auto flags = (note.isDirty() ? 1 : 0) | (note.isSynthDirty() ? 2 : 0);
    // Timing edits may extend past the take. Only the overlap can be
    // restored, and its bounds must be valid for the archive reader.
    const auto limit = static_cast<int>(edit.getAudioData().f0.size());
    const auto first = std::clamp(note.getRenderedStartFrame(), 0, limit);
    const auto last = std::clamp(note.getRenderedEndFrame(), first, limit);
    if (!out.writeByte(static_cast<char>(flags)) ||
        !out.writeInt(first) || !out.writeInt(last))
      return false;
  }
  return true;
}

inline bool restore(const void *data, size_t bytes, Project &target) {
  if (!data || bytes < headerBytes || target.getNotes().size() > maxNotes ||
      bytes != headerBytes + noteBytes * target.getNotes().size())
    return false;
  juce::MemoryInputStream in(data, bytes, false);
  if (in.readInt() != magic || in.readInt() != version)
    return false;
  const int frames = in.readInt(), start = in.readInt(), end = in.readInt(), count = in.readInt();
  const bool hasRange = start >= 0 && end > start && end <= frames;
  if (frames <= 0 || size_t(frames) != target.getAudioData().f0.size() ||
      count < 0 || size_t(count) != target.getNotes().size() ||
      (!hasRange && (start != -1 || end != -1)))
    return false;

  // Validate the complete tail before changing even one note. Unknown or
  // truncated extensions must not prevent a valid base archive from loading.
  bool dirty = hasRange;
  for (int i = 0; i < count; ++i) {
    const int flags = in.readByte(), first = in.readInt(), last = in.readInt();
    if ((flags & ~3) != 0 || first < 0 || last < first || last > frames)
      return false;
    dirty = dirty || (flags & 1) != 0;
  }
  if (!dirty)
    return false;
  in.setPosition(headerBytes);
  target.clearAllDirty();
  if (hasRange)
    target.setF0DirtyRange(start, end);
  for (auto &note : target.getNotes()) {
    const int flags = in.readByte(), first = in.readInt(), last = in.readInt();
    note.setDirty((flags & 1) != 0);
    note.setSynthDirty((flags & 2) != 0);
    note.setRenderedFrames(first, last);
  }
  return true;
}
} // namespace PendingRenderArchive
