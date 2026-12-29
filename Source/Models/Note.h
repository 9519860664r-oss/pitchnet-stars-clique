#pragma once
#include <cmath>

#include "../JuceHeader.h"
#include "EdgePitch.h"
#include "../Utils/NoteGainCurve.h"
#include <memory>
#include <vector>

/**
 * Represents a single note/pitch segment.
 *
 * Timing model:
 * - srcStartFrame/srcEndFrame: Position in original waveform (fixed after detection)
 * - startFrame/endFrame: Position in output timeline
 *
 * Pitch model:
 * - midiNote: The base pitch of the note (can be changed by dragging)
 * - deltaPitch: Per-frame deviation from base pitch (preserved during drag)
 * - f0Values: Original F0 values from detection (for reference)
 *
 * When dragging a note up/down:
 * - midiNote changes
 * - deltaPitch stays the same
 * - Actual pitch = midiNote + deltaPitch[frame]
 *
 */
class Note
{
public:
    Note() = default;
    Note(int startFrame, int endFrame, float midiNote);

    // Source frame range (position in original waveform, fixed after detection)
    int getSrcStartFrame() const { return srcStartFrame; }
    int getSrcEndFrame() const { return srcEndFrame; }
    // A note cut from other source frames (a split, a join, a slice) finds
    // its sibilants again and loses warp anchors measured on the old frames.
    void setSrcStartFrame(int frame)
    {
        if (frame != srcStartFrame)
            forgetSourceShape();
        srcStartFrame = frame;
    }
    void setSrcEndFrame(int frame)
    {
        if (frame != srcEndFrame)
            forgetSourceShape();
        srcEndFrame = frame;
    }
    int getSrcDurationFrames() const { return srcEndFrame - srcStartFrame; }

    // Destination frame range (position in output timeline, can be changed)
    int getStartFrame() const { return startFrame; }
    int getEndFrame() const { return endFrame; }
    void setStartFrame(int frame) { startFrame = frame; }
    void setEndFrame(int frame) { endFrame = frame; }
    int getDurationFrames() const { return endFrame - startFrame; }

    // Sub-frame timing preview used while dragging timing boundaries. These
    // values are deliberately transient: only mouse-up commits integer frame
    // positions to the project and undo history.
    float getVisualStartFrame() const
    {
        return timingPreviewStartActive
                   ? timingPreviewStartFrame
                   : static_cast<float>(startFrame);
    }
    float getVisualEndFrame() const
    {
        return timingPreviewEndActive
                   ? timingPreviewEndFrame
                   : static_cast<float>(endFrame);
    }
    float getVisualDurationFrames() const
    {
        return getVisualEndFrame() - getVisualStartFrame();
    }
    void setTimingPreviewStartFrame(float frame)
    {
        timingPreviewStartFrame = frame;
        timingPreviewStartActive = true;
    }
    void setTimingPreviewEndFrame(float frame)
    {
        timingPreviewEndFrame = frame;
        timingPreviewEndActive = true;
    }
    void clearTimingPreview()
    {
        timingPreviewStartActive = false;
        timingPreviewEndActive = false;
    }
    bool hasTimingPreview() const
    {
        return timingPreviewStartActive || timingPreviewEndActive;
    }

    // Pitch
    float getMidiNote() const { return midiNote; }
    // Regular pitch edits become the source for the next Pitch Center macro
    // pass. The macro uses the dedicated setter below so that repeatedly
    // previewing/applying correction never compounds its own output.
    void setMidiNote(float note)
    {
        midiNote = note;
        lastNonMacroMidiNote = note;
    }
    float getLastNonMacroMidiNote() const { return lastNonMacroMidiNote; }
    // A pinned double keeps its current performance, including timing, while
    // the lead changes. Pinning never disables direct edits to this note.
    bool isDoubleLocked() const { return doubleLocked; }
    void setDoubleLocked(bool locked) { doubleLocked = locked; }
    // Doubles in unison: the note's own pitch while it follows its lead note.
    bool hasUnisonSource() const { return unisonSourceMidi > -1000.0f; }
    float getUnisonSourceMidi() const { return unisonSourceMidi; }
    void setUnisonSourceMidi(float midi) { unisonSourceMidi = midi; }
    void clearUnisonSource()
    {
        unisonSourceMidi = -10000.0f;
        unisonSourceDelta.clear();
        unisonTargetDelta.clear();
        unisonTargetMidi = -10000.0f;
        legacyUnisonTarget = false;
        savedLegacyUnison.reset();
        unisonSourceWasBaked = false;
    }
    // ...and its own pitch contour (the active delta), and whether that was
    // an edited (baked) contour, so switching unison off restores both.
    const std::vector<float>& getUnisonSourceDelta() const { return unisonSourceDelta; }
    bool getUnisonSourceWasBaked() const { return unisonSourceWasBaked; }
    void setUnisonSourceDelta(std::vector<float> delta, bool wasBaked)
    {
        unisonSourceDelta = std::move(delta);
        unisonSourceWasBaked = wasBaked;
    }
    // Last automatic result before the singer's local edits. Their difference
    // from this baseline is carried forward when the lead changes.
    bool hasUnisonTarget() const { return unisonTargetMidi > -1000.0f; }
    float getUnisonTargetMidi() const { return unisonTargetMidi; }
    const std::vector<float>& getUnisonTargetDelta() const { return unisonTargetDelta; }
    bool hasLegacyUnisonTarget() const { return legacyUnisonTarget; }
    // A lead preview can temporarily move an older note onto the new response.
    // Keep its exact saved result only for this link, outside the undo stack
    // and the project file. Copies of the note share the immutable contour.
    struct SavedUnisonTarget
    {
        float midi, audibleMidi;
        std::vector<float> delta;
        // Absent when there was no hand-drawn overlay on the older target.
        std::vector<float> audibleDelta;
    };
    const auto& getSavedLegacyUnison() const { return savedLegacyUnison; }
    void setUnisonTarget(float midi, std::vector<float> delta, bool legacy = false)
    {
        unisonTargetMidi = midi;
        unisonTargetDelta = std::move(delta);
        legacyUnisonTarget = legacy;
        savedLegacyUnison.reset();
    }
    void rememberLegacyUnison()
    {
        if (legacyUnisonTarget && !savedLegacyUnison)
            savedLegacyUnison = std::make_shared<const SavedUnisonTarget>(
                SavedUnisonTarget{unisonTargetMidi, midiNote, unisonTargetDelta,
                                  bakedDeltaPitch != unisonTargetDelta ? bakedDeltaPitch : std::vector<float>{}});
    }
    void restoreLegacyUnison()
    {
        const auto saved = savedLegacyUnison;
        if (!saved) return;
        const auto sameEdit = [](float original, float current, bool contour) {
            // Older archives store the automatic target at four decimal places
            // and the actual baked contour in full precision. The follower
            // intentionally carries only contour edits larger than 1e-4;
            // those rounding crumbs will have vanished during a preview.
            return std::abs(current - original) <= 1.0e-5f ||
                   (contour && std::abs(original) <= 1.0e-4f && std::abs(current) <= 1.0e-5f);
        };
        const auto restore = [&](float savedBase, float savedValue, float base, float value, bool contour) {
            return sameEdit(savedValue - savedBase, value - base, contour)
                ? savedValue : savedBase + (value - base);
        };
        midiNote = restore(saved->midi, saved->audibleMidi, unisonTargetMidi, midiNote, false);
        const auto &oldAudible = saved->audibleDelta.empty() ? saved->delta : saved->audibleDelta;
        // A hand-drawn contour may have a different sample count from the
        // automatic target. Compare their local layers on a common duration,
        // and retain the edited resolution rather than discarding the gesture.
        const auto sample = [](const std::vector<float>& v, size_t i, size_t count) {
            if (v.empty()) return 0.0f;
            if (v.size() == count) return v[i];
            const double at = double(i) * double(v.size() - 1) / double(std::max<size_t>(1, count - 1));
            const auto left = std::min(v.size() - 1, size_t(at));
            const auto right = std::min(left + 1, v.size() - 1);
            return v[left] + float(at - left) * (v[right] - v[left]);
        };
        if (!bakedDeltaPitch.empty()) {
            const size_t count = bakedDeltaPitch.size();
            bool sameLayer = count == unisonTargetDelta.size();
            auto restored = bakedDeltaPitch;
            for (size_t i = 0; i < count; ++i) {
                const float oldBase = sample(saved->delta, i, count);
                const float oldValue = sample(oldAudible, i, count);
                const float base = sample(unisonTargetDelta, i, count);
                const float value = bakedDeltaPitch[i];
                sameLayer = sameLayer && sameEdit(oldValue - oldBase, value - base, true);
                restored[i] = restore(oldBase, oldValue, base, value, true);
            }
            bakedDeltaPitch = sameLayer ? oldAudible : std::move(restored);
        }
        setUnisonTarget(saved->midi, saved->delta, true);
    }
    void followUnisonTarget(float midi, std::vector<float> delta)
    {
        unisonTargetMidi = midi;
        unisonTargetDelta = std::move(delta);
        legacyUnisonTarget = false;
    }
    float withUnisonMidiEdit(float target) const
    {
        return hasUnisonTarget() ? target + (midiNote - unisonTargetMidi) : target;
    }
    // History belongs to the double. A separate history on the lead may
    // have shifted this note's automatic centre between capture and undo.
    float rebaseUnisonMidi(float savedMidi, float savedTarget) const
    {
        return hasUnisonTarget() && savedTarget > -1000.0f
            ? savedMidi + (unisonTargetMidi - savedTarget) : savedMidi;
    }
    void setLastNonMacroMidiNote(float note) { lastNonMacroMidiNote = note; }

    // Sibilants: unpitched frames at the start / end of the note,
    // counted in source frames; -1 until detected. They move with the note
    // but keep their own sound and length. A head covering the whole note
    // is a breath or a lone consonant.
    bool hasSibilantInfo() const { return sibilantHead >= 0; }
    int getSibilantHead() const { return sibilantHead; }
    int getSibilantTail() const { return sibilantTail; }
    bool getSibilantsSetByHand() const { return sibilantsByHand; }
    void setSibilants(int head, int tail, bool byHand)
    {
        const int length = std::max(0, getSrcDurationFrames());
        sibilantHead = juce::jlimit(0, length, head);
        sibilantTail = juce::jlimit(0, length - sibilantHead, tail);
        sibilantsByHand = byHand;
    }
    void clearSibilantInfo()
    {
        sibilantHead = sibilantTail = -1;
        sibilantsByHand = false;
    }
    bool isAllSibilant() const
    {
        return getSrcDurationFrames() > 0 && sibilantHead >= getSrcDurationFrames();
    }
    // Sibilant Balance: -1 mutes the sibilants, 0 is as sung,
    // +1 leaves only the sibilants (mutes the pitched part).
    float getSibilantBalance() const { return sibilantBalance; }
    void setSibilantBalance(float balance) { sibilantBalance = juce::jlimit(-1.0f, 1.0f, balance); }

    // Warp anchors: moments inside the note pinned by timing alignment, as
    // shares (0..1) of the source length and of the output length.
    struct WarpAnchor
    {
        float src = 0.0f;
        float dst = 0.0f;
        bool operator==(const WarpAnchor &o) const { return src == o.src && dst == o.dst; }
    };
    const std::vector<WarpAnchor> &getWarpAnchors() const { return warpAnchors; }
    void setWarpAnchors(std::vector<WarpAnchor> anchors) { warpAnchors = std::move(anchors); }

    // Doubles aligned to their lead: the note's own timing before it
    // followed, so switching Timing off puts it back.
    bool hasAlignSource() const { return alignSourceEnd > alignSourceStart; }
    int getAlignSourceStart() const { return alignSourceStart; }
    int getAlignSourceEnd() const { return alignSourceEnd; }
    const std::vector<WarpAnchor> &getAlignSourceAnchors() const { return alignSourceAnchors; }
    void setAlignSource(int start, int end, std::vector<WarpAnchor> anchors)
    {
        alignSourceStart = start;
        alignSourceEnd = end;
        alignSourceAnchors = std::move(anchors);
    }
    void clearAlignSource()
    {
        alignSourceStart = alignSourceEnd = -1;
        alignSourceAnchors.clear();
        alignTargetStart = alignTargetEnd = -1;
        alignTargetAnchors.clear();
    }
    // The last automatic alignment is distinct from the current (possibly
    // hand-edited) boundaries, just as with the automatic pitch contour.
    bool hasAlignTarget() const { return alignTargetEnd > alignTargetStart; }
    int getAlignTargetStart() const { return alignTargetStart; }
    int getAlignTargetEnd() const { return alignTargetEnd; }
    const std::vector<WarpAnchor> &getAlignTargetAnchors() const { return alignTargetAnchors; }
    void setAlignTarget(int start, int end, std::vector<WarpAnchor> anchors)
    {
        alignTargetStart = start;
        alignTargetEnd = end;
        alignTargetAnchors = std::move(anchors);
    }
    // Correct Pitch values last applied to this note (remembered
    // per note); negative: never corrected.
    float getPitchCenterMacro() const { return pitchCenterMacro; }
    void setPitchCenterMacro(float amount) { pitchCenterMacro = amount; }
    static constexpr float defaultPitchNaturalness = 80.0f;
    float getPitchNaturalness() const { return pitchNaturalness; }
    void setPitchNaturalness(float value) { pitchNaturalness = juce::jlimit(0.0f, 100.0f, value); }

    // The renderer and older readers use the ordinary baked curve. Retain
    // its source separately so a new amount can always start from the same
    // performance. A later drawing supersedes this layer; undoing the drawing
    // reactivates it. Unison temporarily parks it in the note's own contour.
    struct PitchCenterLayer
    {
        std::vector<float> sourceBaked, applied;
        // While linked these are local edits relative to the automatic
        // target. Another track can change that target outside our history.
        bool linked = false;
        float sourceMidi = 0.0f, appliedMidi = 0.0f;
    };
    using PitchCenterLayerPtr = std::shared_ptr<const PitchCenterLayer>;
    const PitchCenterLayerPtr& getPitchCenterLayer() const { return pitchCenterLayer; }
    void setPitchCenterLayer(PitchCenterLayerPtr layer) { pitchCenterLayer = std::move(layer); }
    std::vector<float> relativePitchContour(std::vector<float> curve, float direction) const
    {
        if (hasUnisonTarget() && curve.size() == unisonTargetDelta.size())
            for (size_t i = 0; i < curve.size(); ++i)
                curve[i] += direction * unisonTargetDelta[i];
        return curve;
    }
    bool hasActivePitchCenterLayer() const
    {
        if (!pitchCenterLayer) return false;
        const auto& layer = *pitchCenterLayer;
        if (!layer.linked)
            return !layer.applied.empty() && (hasUnisonSource()
                ? getUnisonSourceWasBaked() && layer.applied == unisonSourceDelta
                : layer.applied == bakedDeltaPitch);
        if (!hasUnisonTarget() ||
            std::abs((midiNote - unisonTargetMidi) - layer.appliedMidi) > 0.0001f ||
            layer.applied.size() != bakedDeltaPitch.size()) return false;
        const auto local = relativePitchContour(bakedDeltaPitch, -1.0f);
        for (size_t i = 0; i < local.size(); ++i)
            if (std::abs(local[i] - layer.applied[i]) > 0.0001f) return false;
        return true;
    }
    void rememberPitchCenterSource(std::vector<float> sourceBaked,
                                   bool linked = false, float sourceMidi = 0.0f)
    {
        const auto& own = hasUnisonSource() ? unisonSourceDelta : bakedDeltaPitch;
        pitchCenterLayer = std::make_shared<PitchCenterLayer>(
            PitchCenterLayer{std::move(sourceBaked),
                             linked ? relativePitchContour(bakedDeltaPitch, -1.0f) : own,
                             linked, sourceMidi, linked ? midiNote - unisonTargetMidi : 0.0f});
    }
    // Pitch edited by hand (not by a macro) since analysis.
    bool hasManualPitchEdit() const { return std::abs(lastNonMacroMidiNote - originalMidiNote) > 0.01f; }
    void setMidiNoteFromPitchCorrection(float note) { midiNote = note; }
    float getOriginalMidiNote() const { return originalMidiNote; }
    void setOriginalMidiNote(float note) { originalMidiNote = note; }
    float getPitchOffset() const { return pitchOffset; }
    void setPitchOffset(float offset) { pitchOffset = offset; }
    float getAdjustedMidiNote() const { return midiNote + pitchOffset; }
    float getFormantShift() const { return formantShift; }
    void setFormantShift(float st) { formantShift = juce::jlimit(-12.0f, 12.0f, st); }
    float getVolumeDb() const { return volumeDb; }
    void setVolumeDb(float db)
    {
        if (db <= NoteGainCurve::kDeletedNoteDb + 0.5f && volumeDb > NoteGainCurve::kDeletedNoteDb + 0.5f)
            unmutedVolumeDb = volumeDb;
        volumeDb = db;
    }
    // The level a muted note comes back at.
    float getUnmutedVolumeDb() const { return unmutedVolumeDb; }
    void setUnmutedVolumeDb(float db) { unmutedVolumeDb = db; }
    // True when the note was moved in time by hand rather than by a macro.
    bool isHandTimed() const { return startFrame != getSrcStartFrame() && startFrame != macroStartFrame; }
    int getMacroStartFrame() const { return macroStartFrame; }
    void setMacroStartFrame(int frame) { macroStartFrame = frame; }

    // RMS of pristine source audio; gain edits are applied separately.
    float getSourceAmplitude() const { return sourceAmplitude; }
    void setSourceAmplitude(float rms) { sourceAmplitude = rms; }

    // Delta pitch (per-frame deviation from base pitch in semitones)
    const std::vector<float>& getDeltaPitch() const { return deltaPitch; }
    void setDeltaPitch(std::vector<float> delta) { deltaPitch = std::move(delta); }
    bool hasDeltaPitch() const { return !deltaPitch.empty(); }

    // Original delta pitch (pristine curve from analysis, never modified)
    const std::vector<float>& getOriginalDeltaPitch() const { return originalDeltaPitch; }
    void setOriginalDeltaPitch(std::vector<float> delta) { originalDeltaPitch = std::move(delta); }
    bool hasOriginalDeltaPitch() const { return !originalDeltaPitch.empty(); }

    // Optional committed per-frame contour. This is the editable source used
    // by pitch tools after a destructive/baked curve operation, while
    // originalDeltaPitch remains the immutable analysis result.
    const std::vector<float>& getBakedDeltaPitch() const { return bakedDeltaPitch; }
    void setBakedDeltaPitch(std::vector<float> delta) { bakedDeltaPitch = std::move(delta); }
    void clearBakedDeltaPitch() { bakedDeltaPitch.clear(); }
    bool hasBakedDeltaPitch() const { return !bakedDeltaPitch.empty(); }
    const std::vector<float>& getActiveDeltaPitch() const
    {
        if (hasBakedDeltaPitch())
            return bakedDeltaPitch;
        if (hasOriginalDeltaPitch())
            return originalDeltaPitch;
        return deltaPitch;
    }

    // Pitch tool transformation parameters (non-destructive)
    float getTiltLeft() const { return tiltLeft; }
    void setTiltLeft(float tilt) { tiltLeft = tilt; }
    float getTiltRight() const { return tiltRight; }
    void setTiltRight(float tilt) { tiltRight = tilt; }
    // Scales deviations from the note center: 1.0 preserves the recorded
    // contour, 0.0 flattens it, and negative values invert it. The range is
    // limited to -10.0 through 10.0 (-1000% through 1000%).
    float getVibrato() const { return vibrato; }
    void setVibrato(float scale) { vibrato = juce::jlimit(-10.0f, 10.0f, scale); }
    // Slow pitch-trend scale: 100% original, 0% removed, negative inverted.
    float getPitchDrift() const { return pitchDrift; }
    const EdgePitch& getEdgePitch() const { return edgePitch; }
    void setEdgePitch(EdgePitch value) { value.normalize(); edgePitch = value; }
    void resetEdgePitch() { edgePitch = {}; }
    void setPitchDrift(float scale) { pitchDrift = juce::jlimit(-10.0f, 10.0f, scale); }
    int getSmoothLeftFrames() const { return smoothLeftFrames; }
    void setSmoothLeftFrames(int frames) { smoothLeftFrames = frames; }
    int getSmoothRightFrames() const { return smoothRightFrames; }
    void setSmoothRightFrames(int frames) { smoothRightFrames = frames; }

    // Delta scale/offset (post-transformation, from delta control handles)
    float getDeltaScale() const { return deltaScale; }
    void setDeltaScale(float scale) { deltaScale = scale; }
    float getDeltaOffset() const { return deltaOffset; }
    void setDeltaOffset(float offset) { deltaOffset = offset; }

    // F0 values (original detected values)
    const std::vector<float>& getF0Values() const { return f0Values; }
    void setF0Values(std::vector<float> values) { f0Values = std::move(values); }
    std::vector<float> getAdjustedF0() const;

    // Get F0 values based on current midiNote + deltaPitch
    std::vector<float> computeF0FromDelta() const;

    // True after this note has contributed to the rendered composite waveform.
    // This lightweight state replaces the former per-note audio cache and lets
    // incremental synthesis refresh connected edited-note clusters.
    bool hasRenderedEdit() const { return renderedEdit; }
    void setRenderedEdit(bool rendered)
    {
        renderedEdit = rendered;
        renderedStartFrame = startFrame;
        renderedEndFrame = endFrame;
    }
    int getRenderedStartFrame() const { return renderedStartFrame; }
    int getRenderedEndFrame() const { return renderedEndFrame; }
    // Relocate the rendered bounds together with the note. Anything that moves
    // a note's timeline coordinates wholesale (non-ARA capture padding/merge)
    // must move these too, or the synthesizer mistakes the relocation for a
    // pending timing edit and clears audio before the region's first note.
    void setRenderedFrames(int start, int end)
    {
        renderedStartFrame = start;
        renderedEndFrame = end;
    }

    // Synth dirty flag (needs re-synthesis; separate from display dirty flag)
    bool isSynthDirty() const { return synthDirty; }
    void setSynthDirty(bool d) { synthDirty = d; }
    void markSynthDirty() { synthDirty = true; }

    // Selection
    bool isSelected() const { return selected; }
    void setSelected(bool sel) { selected = sel; }

    // Dirty flag (for incremental synthesis)
    bool isDirty() const { return dirty; }
    void setDirty(bool d) { dirty = d; }
    void markDirty() { dirty = true; }
    void clearDirty() { dirty = false; }

    // Rest note (no pitch, just a placeholder for silence)
    bool isRest() const { return rest; }
    void setRest(bool r) { rest = r; }

    // Lyric (character/syllable for this note)
    juce::String getLyric() const { return lyric; }
    void setLyric(const juce::String& text) { lyric = text; }
    bool hasLyric() const { return lyric.isNotEmpty(); }

    // Phoneme (pronunciation for this note)
    juce::String getPhoneme() const { return phoneme; }
    void setPhoneme(const juce::String& ph) { phoneme = ph; }
    bool hasPhoneme() const { return phoneme.isNotEmpty(); }

    // Check if frame is within note
    bool containsFrame(int frame) const;
    bool isNeutralForOriginalWaveform() const;

private:
    // Source position (in original waveform, fixed after detection)
    int srcStartFrame = 0;
    int srcEndFrame = 0;

    // Destination position in the output timeline
    int startFrame = 0;
    int endFrame = 0;
    float timingPreviewStartFrame = 0.0f;
    float timingPreviewEndFrame = 0.0f;
    bool timingPreviewStartActive = false;
    bool timingPreviewEndActive = false;

    float midiNote = 60.0f;
    float lastNonMacroMidiNote = 60.0f;
    bool doubleLocked = false;
    bool legacyUnisonTarget = false;
    std::shared_ptr<const SavedUnisonTarget> savedLegacyUnison;
    float unisonSourceMidi = -10000.0f; // none
    std::vector<float> unisonSourceDelta;
    bool unisonSourceWasBaked = false;
    float unisonTargetMidi = -10000.0f;
    std::vector<float> unisonTargetDelta;
    int sibilantHead = -1; // source frames; -1: not detected yet
    int sibilantTail = -1;
    bool sibilantsByHand = false;
    float sibilantBalance = 0.0f;
    std::vector<WarpAnchor> warpAnchors;
    int alignSourceStart = -1; // none
    int alignSourceEnd = -1;
    std::vector<WarpAnchor> alignSourceAnchors;
    int alignTargetStart = -1;
    int alignTargetEnd = -1;
    std::vector<WarpAnchor> alignTargetAnchors;

    void forgetSourceShape()
    {
        savedLegacyUnison.reset();
        if (!sibilantsByHand)
            sibilantHead = sibilantTail = -1;
        warpAnchors.clear();
    }
    float pitchCenterMacro = -1.0f;
    float pitchNaturalness = defaultPitchNaturalness;
    PitchCenterLayerPtr pitchCenterLayer;
    float originalMidiNote = 60.0f;
    float pitchOffset = 0.0f;
    float formantShift = 0.0f; // Semitones, independent of F0
    float sourceAmplitude = 0.0f;
    float volumeDb = 0.0f; // Per-note gain in dB (0 = unity)
    float unmutedVolumeDb = 0.0f;
    int macroStartFrame = -1;

    std::vector<float> deltaPitch;  // Per-frame deviation from midiNote in semitones
    std::vector<float> originalDeltaPitch;  // Pristine curve from analysis (never modified)
    std::vector<float> bakedDeltaPitch; // Optional committed editable contour

    // Pitch tool transformation parameters (non-destructive, stored as parameters)
    float tiltLeft = 0.0f;           // Tilt amount at left edge (semitones)
    float tiltRight = 0.0f;          // Tilt amount at right edge (semitones)
    float vibrato = 1.0f;            // 1.0=original, 0.0=flat, >1.0=amplify, <0.0=invert
    float pitchDrift = 1.0f;
    EdgePitch edgePitch;
    int smoothLeftFrames = 0;        // Smoothing transition length at left boundary
    int smoothRightFrames = 0;       // Smoothing transition length at right boundary

    // Post-transformation scale/offset from delta control handles
    float deltaScale = 1.0f;        // Applied after all other transformations (1.0=unchanged)
    float deltaOffset = 0.0f;       // Added after scale (0.0=unchanged)

    std::vector<float> f0Values;
    bool renderedEdit = false; // Audio for this note is present in the composite
    // Timeline bounds represented by the current composite waveform. These can
    // differ from both the immutable source bounds and the next pending edit.
    int renderedStartFrame = 0;
    int renderedEndFrame = 0;
    bool selected = false;
    bool dirty = false;       // For incremental synthesis (display/trigger)
    bool synthDirty = true;   // Needs re-synthesis (separate from display dirty)
    bool rest = false;        // Rest note (silence placeholder)

    juce::String lyric;   // Lyric text (e.g., "a", "SP" for silence)
    juce::String phoneme; // Phoneme (e.g., "a", "sp", for pronunciation)
};
