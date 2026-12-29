#pragma once

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Utils/Constants.h"
#include "../Utils/Localization.h"
#include "../Utils/BasePitchPreview.h"
#include "../Utils/NoteMacros.h"
#include "../Undo/UndoActions.h"
#include "Commands.h"
#include "PianoRoll/BoxSelector.h"
#include "PianoRoll/CoordinateMapper.h"
#include "PianoRoll/GridRenderer.h"
#include "PianoRoll/NoteRenderer.h"
#include "PianoRoll/NoteSplitter.h"
#include "PianoRoll/PianoKeysRenderer.h"
#include "PianoRoll/PitchCurveRenderer.h"
#include "PianoRoll/PitchEditor.h"
#include "PianoRoll/TimelineRenderer.h"
#include "PianoRoll/WaveformBackgroundRenderer.h"
#include "PianoRoll/PitchToolController.h"
#include "PianoRoll/PitchToolHandles.h"
#include "PianoRoll/PianoRollViewState.h"
#include "PianoRoll/ScrollZoomController.h"
#include "Buttons.h"
#include "RegionPreview.h"

#include <cstdint>
#include <set>
#include <memory>
#include <optional>

class PitchUndoManager;
class PianoRollInteractionContext;

// Interaction handler forward declarations
class InteractionHandler;
class LoopDragHandler;
class SelectHandler;
class SplitHandler;
class PitchDrawingHandler;
class TimingHandler;
class PitchDrawingConfirmationPanel;

/**
 * Piano roll component for displaying and editing notes.
 * Supports DPI-aware scaling for multi-monitor setups.
 */
class PianoRollComponent : public juce::Component,
                           public juce::ScrollBar::Listener,
                           public juce::KeyListener,
                           public juce::TooltipClient
{
  friend class PianoRollInteractionContext;

public:
  using juce::Component::keyPressed;

  static constexpr int pianoKeysWidth = 30;
  static constexpr int timelineHeight = 18;
  static constexpr int loopTimelineHeight = 16;
  static constexpr int headerHeight = timelineHeight + loopTimelineHeight;
  static constexpr juce::int64 minDragRepaintInterval = 16; // ~60fps max

  PianoRollComponent();
  ~PianoRollComponent() override;

  void paint(juce::Graphics &g) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent &e) override;
  void mouseDrag(const juce::MouseEvent &e) override;
  void mouseUp(const juce::MouseEvent &e) override;
  void mouseMove(const juce::MouseEvent &e) override;
  void mouseEnter(const juce::MouseEvent &e) override;
  void mouseExit(const juce::MouseEvent &e) override;
  juce::String getTooltip() override;
  void mouseDoubleClick(const juce::MouseEvent &e) override;
  void mouseWheelMove(const juce::MouseEvent &e,
                      const juce::MouseWheelDetails &wheel) override;
  void mouseMagnify(const juce::MouseEvent &e, float scaleFactor) override;
  void modifierKeysChanged(const juce::ModifierKeys &modifiers) override;

  // Focus handling - re-grab focus when lost (important for plugin mode)
  void focusLost(FocusChangeType cause) override;
  void focusGained(FocusChangeType cause) override;

  // KeyListener
  bool keyPressed(const juce::KeyPress &key) override;
  bool keyPressed(const juce::KeyPress &key,
                  juce::Component *originatingComponent) override;

  void requestCanvasKeyboardFocus();

  // ScrollBar::Listener
  void scrollBarMoved(juce::ScrollBar *scrollBar,
                      double newRangeStart) override;

  // Project
  void setProject(Project *proj);
  void beginLiveRecordingWaveform(double sampleRate,
                                  double timelineOffsetSeconds);
  void appendLiveRecordingWaveform(const juce::AudioBuffer<float> &buffer);
  // Extends the plugin canvas to include the furthest host playhead position.
  bool extendTimelineTo(double endSeconds);
  Project *getProject() const { return project; }
  std::vector<Note *> getSelectedNotes() const;

  // Note Inspector: set one property of every selected note, with undo.
  enum class NoteProperty { Pitch, Modulation, Drift, Formant, Amplitude, SlopeLeft, SlopeRight };
  bool setSelectedNotesProperty(NoteProperty property,
                                const std::function<float(const Note &)> &valueFor);
  // Note Off: mute the selection, or bring it back when all muted.
  bool toggleMuteSelectedNotes();

  // Selection: remember before a change, restore it, invert it,
  // Select Special (0 same pitch, 1 same pitch in all octaves, 2 all
  // following the first selected note), select by pitch-ruler key.
  void rememberSelection();
  void restoreLastSelection();
  // Undo All Changes for every note of this track (pitch, formant, level,
  // timing), as one undo step.
  void restoreWholeTrack();
  void invertSelection();
  /** Every note of the tracks being edited. */
  void selectAllNotes();
  /** "<selected> of <notes>: <pitches of the selected notes>", for tests. */
  juce::String selectionSummary();
  /** Select Special (adds to the selection): 0 same pitch,
      1 same pitch in all octaves, 2 all following notes, 3 fifths above and
      below in all octaves, 4 same beat in all bars, 5 notes in the cycle,
      6 notes outside the key. With the cycle on, 0/1/3/4/6 stay inside it. */
  void selectSpecial(int kind);
  /** The pitch ruler: mode 0 selects only these notes, 1 adds them, 2 adds
      them or, when all are already selected, removes them. */
  void selectNotesOfPitch(int midiNote, bool allOctaves, int mode);
  /** Notes from lowMidi to highMidi (either order): mode 0 selects only
      them, 1 adds them to the selection the drag started from, 2 removes
      them from it. */
  void selectNotesInPitchRange(int lowMidi, int highMidi, int mode);
  // For the probe host: the pointer rests on the index-th selected note in
  // view, in time order, and on its handle-th control (-1: on the note), so
  // they are shown without a real mouse.
  void hoverSelectedNote(int index, int handle = -1);
  // For the probe host: a point of the pitch drawing at `seconds`.
  bool addPitchDrawingPoint(double seconds, float midi);
  // Undo while drawing: the last point goes. False with no drawing open.
  bool removeLastPitchDrawingPoint();
  // A double-click on the index-th control of the hovered note: its value
  // goes back to the default. Also run by the probe host.
  bool resetHoveredControl(int index);
  bool probeShiftWheel(float delta);
  // The hovered note's control values, for the probe's log.
  juce::String hoveredNoteState() const;
  bool probeHoverLocked = false;
  void showSelectSpecialMenu(juce::Point<int> screenPosition);
  Note *selectionAnchor = nullptr;
  // Ctrl+C / Ctrl+X / Ctrl+V of notes with their audio (pitch-editor rules).
  bool copySelectedNotes(bool cut);
  bool pasteNotes();
  std::vector<TrackPitchMacroTarget> editableTracks();
  // Notes of the reference (grey) tracks, in this project's frames.
  std::vector<NoteMacros::RefNote> referenceTrackNotes() const;
  // Canvas menu: 0 Quantize Time, 1 Align to Reference, 2 Leveling.
  std::function<void(int)> onMacroRequested;

  // Replace Ranges (Transfer without ARA): a light band on the time
  // ruler where this track replaces the DAW track; edges drag; right-click
  // the ruler for Show / Set to Notes / Reset.
  void setReplaceRangesAvailable(bool available) { replaceRangesAvailable = available; repaint(); }
  void setReplaceRangesToNotes();

  // Key changes on the time ruler (shared by every track): from a marker on,
  // its key applies. Right-click the ruler to add or remove one.
  void addKeyMarker(double hostSeconds, int root, ScaleMode mode);
  void removeKeyMarker(int index);
  std::function<void()> onKeyMarkersChanged;
  void resetReplaceRanges();
  std::function<void(const std::vector<std::pair<double, double>> &)> onReplaceRangesEdited;
  PianoRollInteractionContext &getInteractionContext()
  {
    return *interactionContext;
  }

  // Undo Manager
  void setUndoManager(PitchUndoManager *manager);
  PitchUndoManager *getUndoManager() const { return undoManager; }

  // Cursor
  void setCursorTime(double time);
  void setPlaybackActive(bool active);
  double getCursorTime() const { return cursorTime; }

  // Zoom with optional center point
  void setPixelsPerSecond(float pps, bool centerOnCursor = false);
  void setPixelsPerSemitone(float pps, float anchorContentY = -1.0f);
  float getPixelsPerSecond() const { return pixelsPerSecond; }
  float getPixelsPerSemitone() const { return pixelsPerSemitone; }

  // Scale-grid visualization
  void setScaleMode(ScaleMode mode);
  void setScaleRootNote(int noteInOctave);
  void refreshScaleFromProject();
  void setScaleRootPreview(std::optional<int> noteInOctave);
  void setScaleModePreview(std::optional<ScaleMode> mode);
  void setSnapToSemitoneDrag(bool enabled);
  void setDragSnapMode(DragSnapMode mode);
  void setPitchReferenceHz(int hz);
  void setTimelineDisplayMode(TimelineDisplayMode mode);

  // Where the drawn content currently sits on the host timeline. Display only:
  // nothing in the project moves. May be negative. See CoordinateMapper.
  void setTimelineDisplayOffset(double seconds);
  double projectToTimeline(double projectSeconds) const;
  double timelineToProject(double timelineSeconds) const;
  /** Selected notes up or down by semitones (arrow keys; test scripts). */
  bool transposeSelected(int semitones) { return nudgeSelectedNotesBySemitones(semitones); }
  static ScaleMode keyModeOf(const Project *p);
  void setTimelineBeatSignature(int numerator, int denominator);
  void setTimelineTempoBpm(double bpm);
  void setTimelineGridDivision(TimelineGridDivision division);
  void setTimelineSnapCycle(bool enabled);

  // Enable/disable cycle (loop) range editing on the timeline strip.
  // Turned off in non-ARA plugin mode, where the host transport is not ours
  // to drive.
  void setCycleEditEnabled(bool enabled);
  bool isCycleEditEnabled() const { return cycleEditEnabled; }

  // Scroll
  void setScrollX(double x);
  double getScrollX() const { return scrollX; }
  void setScrollY(double y);
  double getScrollY() const { return scrollY; }
  // End of the scrollable timeline, in the canvas's (project) time.
  double getTimelineDuration() const;
  // Start of the scrollable timeline: 0 in Clip mode; the host's time zero,
  // expressed in project time, in Track mode (may be negative).
  double getTimelineStart() const;
  double getTimelineLength() const;
  // Host-timeline seconds at the left edge of the view.
  double getHostScrollSeconds() const;

  // Track mode (ARA): show the whole track on the host timeline. The canvas
  // stays in the active modification's time; only its scrollable range
  // widens to the song, the active take is clipped to its region, and the
  // other regions (setRegionPreviews) are drawn and clickable. Clip mode is
  // the plain source view.
  void setTrackViewMode(bool shouldShowTrack);
  bool isTrackViewMode() const { return trackViewMode; }
  // Hosts without ARA: other instances' tracks are open for editing in this
  // canvas (Ctrl+Edit). Enables the multi-project gestures,
  // drawing and macros Track mode uses, without Track mode's timeline.
  void setCoEditInClipMode(bool enabled)
  {
    if (coEditInClipMode == enabled)
      return;
    coEditInClipMode = enabled;
    inactiveLayer = {};
    repaint();
  }
  bool isCoEditInClipMode() const { return coEditInClipMode; }
  bool multiTrackEditing() const { return trackViewMode || coEditInClipMode; }
  // Spread Unison Tracks: draw each other track's notes a little lower, so
  // notes of the same pitch on different tracks can be told apart.
  void setSpreadUnison(bool on) { spreadUnison = on; inactiveLayer = {}; repaint(); }
  // The window's own track, like every other, can be switched off (Edit
  // off): its notes, curves and waveform are then hidden here and nothing
  // of it can be selected or edited. As a ghost it is drawn grey instead.
  void setOwnTrackEditable(bool editable);
  void setActiveDouble(bool isDouble) { activeDouble = isDouble; }
  // Navigation: see every note (or the cycle range), zoom to a note
  // or the selection, go back to the previous zoom.
  void zoomToFitAll();
  /** Test scripts: show this time span and pitch range. */
  void zoomToRange(double startSeconds, double endSeconds, float lowMidi, float highMidi)
  {
    zoomToSpan(startSeconds, endSeconds, lowMidi, highMidi);
  }
  void zoomToNotes(Note *clicked);
  void restorePreviousZoom();
  /** The zoom pad: zooms around the selected notes, else the playhead, else
      the middle of what is on screen. */
  void zoomAroundFocus(float timeFactor, float pitchFactor);
  void panBy(float dx, float dy);
  /** Every note on screen; asked again, back to the view before. */
  void toggleShowAll();
  /** The zoom from smallest (0) to largest (1): time, pitch. */
  juce::Point<float> getZoomLevels() const;
  // Redraw everything cached (waveform, other tracks) in a new skin.
  bool isOwnTrackEditable() const { return ownTrackEditable; }
  // Editor background: keyboard rows, or Pitch Lines.
  void setPitchLinesBackground(bool on) { pitchLinesBackground = on; repaint(); }
  bool getPitchLinesBackground() const { return pitchLinesBackground; }
  float spreadOffsetFor(const MainViewRegionPreview &region) const;
  void centerOnPitchRange(float minMidi, float maxMidi);
  bool centerOnCurrentPitchRange();
  void fitPitchRangeToView(float minMidi, float maxMidi);
  int getVisibleContentWidth() const;
  int getVisibleContentHeight() const;
  void setHorizontalScrollBarVisible(bool shouldShow);

  // Edit mode
  void setEditMode(EditMode mode);
  EditMode getEditMode() const { return editMode; }

  // Cancel any transient pitch edit before undo/redo changes project history.
  void cancelPitchDrawingPreview();
  /** A note or handle is being dragged, or notes are being boxed, right now. */
  bool isGestureActive() const;
  /** Takes back an unfinished drawing or drag. Call before the notes are
      replaced from outside: both write through the notes they started on. */
  void cancelTransientEdits();
  /** The note vector changed: drops everything that points into it. */
  void notesReplaced();
  /** Before the canvas changes notes itself, so popups that preview on the
      old ones can close. */
  std::function<void()> onBeforeNotesChange;
  /** Notes were split or merged. */
  std::function<void()> onNotesRestructured;

  // View settings
  void setShowDeltaPitch(bool show)
  {
    showDeltaPitch = show;
    repaint();
  }
  void setShowBasePitch(bool show)
  {
    showBasePitch = show;
    repaint();
  }
  void setShowSegmentsDebug(bool show)
  {
    showSegmentsDebug = show;
    repaint();
  }
  void setShowGameValuesDebug(bool show)
  {
    showGameValuesDebug = show;
    repaint();
  }
  void setShowNoteFramesDebug(bool show)
  {
    showNoteFramesDebug = show;
    repaint();
  }
  void setShowUvInterpolationDebug(bool show)
  {
    showUvInterpolationDebug = show;
    repaint();
  }
  void setShowActualF0Debug(bool show)
  {
    showActualF0Debug = show;
    repaint();
  }
  void setShowCleanedF0Debug(bool show)
  {
    showCleanedF0Debug = show;
    repaint();
  }
  void setShowVocoderF0Debug(bool show)
  {
    showVocoderF0Debug = show;
    repaint();
  }
  bool getShowDeltaPitch() const { return showDeltaPitch; }
  bool getShowBasePitch() const { return showBasePitch; }

  // Callbacks
  std::function<void(EditMode)> onEditModeRequested;
  std::function<void()> onUndoRequested;
  std::function<void()> onRedoRequested;
  std::function<void(Note *)> onNoteSelected;
  std::function<void()> onPitchEdited;
  std::function<void()> onPitchEditFinished; // Called when dragging ends
  std::function<void()> onAmplitudeEdited; // Gain commit, undo, or redo
  // Note levels a macro shows before they are committed (see
  // PitchToolController::previewAmplitudes), and what its commit calls so the
  // sound follows, exactly as after the amplitude handle.
  void previewAmplitudes(std::vector<Note *> notes, std::vector<float> originalDb);
  std::function<void()> amplitudeCommitted() const;
  // Restore actions are applied here and then handed to the host exactly as
  // an undo/redo is: same UI refresh, same resynthesis trigger, nothing sent
  // to the plugin before the render lands. The argument mirrors
  // UndoableAction::requiresAudioResynthesis().
  std::function<void(bool requiresResynthesis)> onHistoryActionApplied;
  std::function<void()> onPitchPreviewRenderRequested;
  std::function<void()> onPitchEditCommitted;
  std::function<void(const Note &)> onNoteDragAudition;
  std::function<void()> onNoteDragAuditionFinished;
  std::function<void(int midiNote)> onPianoKeyAudition;
  std::function<void()> onPianoKeyAuditionFinished;
  std::function<void()> onCursorMoved;
  std::function<void(double)> onSeek;
  // Invoked for a double-click on unoccupied canvas space. The owner seeks
  // before toggling transport so playback starts or stops at that position.
  std::function<void(double)> onCanvasEmptyDoubleClick;
  // Double-click on a reference (pinned, grey) note: its region's key.
  std::function<void(const juce::String &)> onReferenceNoteDoubleClicked;
  juce::String pinnedNoteKeyAt(float worldX, float worldY) const;
  void drawTrackAffiliationDimming(juce::Graphics &g);
  const Project *affiliationOwner = nullptr; // track of the note held
  std::function<void(float)> onZoomChanged;
  std::function<void(double)> onScrollChanged;
  std::function<void(const LoopRange &)> onLoopRangeChanged;
  std::function<void(int, int)> onPreviewRegionRequested;
  std::function<void(int, int)>
      onReinterpolateUV; // Called to re-infer UV regions (startFrame, endFrame)

  void setPreviewPlaybackState(bool active, int startFrame, int endFrame);
  void setPreviewPlaybackPosition(double timeSeconds);

  // ARA: every region of the track, drawn behind the editable project. The
  // active entry keeps the region backdrop; the others are dimmed read-only
  // previews. A click inside an inactive region fires onInactiveRegionClicked
  // so the owner can make it active; if the owner swaps the project in
  // synchronously, the same click continues into the new region (selecting
  // or dragging the note under the pointer).
  void setRegionPreviews(MainViewRegionPreviewList previews);
  // Draw pinned tracks' notes in Clip mode too (hosts without ARA, where the
  // pinned tracks are other PitchNet instances).
  void setPinnedNotesInClipMode(bool enabled)
  {
    if (pinnedNotesInClipMode == enabled)
      return;
    pinnedNotesInClipMode = enabled;
    repaint();
  }
  std::function<void(const juce::String &)> onInactiveRegionClicked;

private:
  enum class NoteRenderPass
  {
    Body,
    Overlay,
    HoverShadow,
    HoveredBody
  };

  void drawBackgroundWaveform(juce::Graphics &g,
                              const juce::Rectangle<int> &visibleArea);
  void drawGrid(juce::Graphics &g, bool drawRowBackgrounds = true,
                bool drawGridLines = true);
  void drawTimeline(juce::Graphics &g);
  void drawLoopTimeline(juce::Graphics &g);
  void drawNotes(juce::Graphics &g, NoteRenderPass pass);
  void drawPitchCurves(juce::Graphics &g);
  void drawPianoKeys(juce::Graphics &g);
  void drawSelectionRect(juce::Graphics &g); // Box selection rectangle
  void drawAudioSourceRegionOverlay(juce::Graphics &g);
  void drawRegionPreviews(juce::Graphics &g);
  // Track mode: inactive regions' notes and pitch curves, drawn with the same
  // renderers as the active region and then greyed.
  // Notes of pinned tracks: inactive-region bodies, outlined in track colour.
  void drawPinnedTrackNotes(juce::Graphics &g,
                            const juce::Rectangle<int> &mainArea);
  void drawInactiveRegionEdits(juce::Graphics &g,
                               const juce::Rectangle<int> &mainArea);
  const MainViewRegionPreview *findActiveRegionPreview() const;
  bool previewContains(const MainViewRegionPreview &region,
                       double projectSeconds) const;
  double clampScrollX(double x) const;
  // The active region's span in project time, only in Track mode.
  std::optional<std::pair<double, double>> getTrackModeActiveSpan() const;
  const MainViewRegionPreview* findTrackRegionAtPointer(juce::Point<float>, bool notesOnly = false) const;
  bool prepareTrackPointer(juce::Point<float>, bool notesOnly = false);
  void drawLoopOverlay(juce::Graphics &g);
  void drawGameChunksDebugOverlay(juce::Graphics &g);
  void drawGameValuesDebugOverlay(juce::Graphics &g);
  void updatePitchToolHandlesFromSelection();
  void updatePitchDrawingConfirmationPopup();

  float midiToY(float midiNote) const;
  float yToMidi(float y) const;
  float timeToX(double time) const;
  double xToTime(float x) const;
  double getTimelineQuarterNoteSeconds() const;
  double getTimelineBeatSeconds() const;
  double getTimelineBarSeconds() const;
  double getTimelineGridSeconds() const;
  bool shouldSnapCycleToGrid() const;
  double snapTimeToTimelineGrid(double timeSeconds) const;
  bool isCanvasPoint(const juce::MouseEvent &e) const;
  static bool isModifierZoomDrag(const juce::ModifierKeys &mods);
  void applyModifierZoomDrag(const juce::MouseEvent &e);
  static bool isModifierPanDrag(const juce::ModifierKeys &mods);
  void applyModifierPanDrag(const juce::MouseEvent &e);
  void updateMouseCursorForEditMode();

  Note *findNoteAt(float x, float y);
  Note *findPreviewButtonNoteAt(float x, float y) const;
  juce::Rectangle<float> getPreviewButtonBounds(const Note &note) const;
  juce::Rectangle<float> getNoteHoverShadowBounds(const Note &note) const;
  juce::Rectangle<float> getResetButtonBounds(const Note &note) const;
  juce::Rectangle<float> getPreviewHoverBounds(const Note &note) const;
  juce::Rectangle<int> getPreviewButtonLocalBounds(const Note &note) const;
  juce::Rectangle<int> getResetButtonLocalBounds(const Note &note) const;
  void updatePreviewButtonBounds();
  void triggerPreviewForNote(Note &note);
  std::vector<Note *> getResetTargetNotes(Note &note) const;
  enum class NoteRestoreMode { Pitch, Formant, Amplitude, All };
  void resetNoteEdits(Note &note, NoteRestoreMode mode = NoteRestoreMode::Pitch);
  void resetNoteEdits(const std::vector<Note *> &targets, NoteRestoreMode mode);
  std::unique_ptr<UndoableAction> createResetTimingAction(const std::vector<Note *> &targets);
  void resetNoteTiming(Note &note);
  // Runs a Restore action, records it, and reports it via
  // onHistoryActionApplied so it is processed like undo/redo.
  void applyRestoreAction(std::unique_ptr<UndoableAction> action);
  void showResetMenu(Note &note);
  // Sibilant tools: Show Sibilants, the sibilant range of the
  // selected notes (or the one clicked) and their Sibilant Balance.
  void showSibilantMenu(juce::Point<int> screenPosition, double clickFrame, Note *clicked);
  void setHoveredNote(Note *note);
  void updateScrollBars();
  bool nudgeSelectedNotesBySemitones(int semitoneDelta);
  // Delete / Backspace: silence the selected notes (undoable).
  bool deleteSelectedNotes();
  void reapplyBasePitchForNote(
      Note *note); // Recalculate F0 from base pitch + delta after undo/redo

  Project *project = nullptr;
  PitchUndoManager *undoManager = nullptr;

  // New modular components
  std::unique_ptr<CoordinateMapper> coordMapper;
  std::unique_ptr<PianoKeysRenderer> pianoKeysRenderer;
  std::unique_ptr<GridRenderer> gridRenderer;
  std::unique_ptr<TimelineRenderer> timelineRenderer;
  std::unique_ptr<WaveformBackgroundRenderer> waveformBackgroundRenderer;
  double liveTimelineEndSeconds = 0.0;
  double hostTimelineEndSeconds = 0.0;
  double liveRecordingSampleRate = 0.0;
  std::unique_ptr<NoteRenderer> noteRenderer;
  std::unique_ptr<PitchCurveRenderer> pitchCurveRenderer;
  std::unique_ptr<NoteRenderer> previewNoteRenderer;
  std::unique_ptr<PitchCurveRenderer> previewCurveRenderer;
  struct InactiveLayerKey
  {
    double scrollX = 0.0, scrollY = 0.0, displayOffset = 0.0;
    float pixelsPerSecond = 0.0f, pixelsPerSemitone = 0.0f;
    int width = 0, height = 0;
    const void *previews = nullptr;
    bool showDeltaPitch = false, showBasePitch = false;
    bool operator==(const InactiveLayerKey &o) const
    {
      return scrollX == o.scrollX && scrollY == o.scrollY &&
             displayOffset == o.displayOffset &&
             pixelsPerSecond == o.pixelsPerSecond &&
             pixelsPerSemitone == o.pixelsPerSemitone && width == o.width &&
             height == o.height && previews == o.previews &&
             showDeltaPitch == o.showDeltaPitch &&
             showBasePitch == o.showBasePitch;
    }
  };
  struct InactiveMacroPreview {
    struct Binding {
      Note* display;
      const Note* source;
      float originalMidi, originalDrift;
    };
    std::shared_ptr<Project> project;
    std::function<bool()> isValid;
    std::vector<Binding> bindings;
    std::unique_ptr<PitchCurveRenderer> renderer;
  };
  std::vector<InactiveMacroPreview> inactiveMacroPreviews;
  double lastInactiveMacroUpdate = 0.0;
  struct TrackGestureNote {
    TrackGestureNote(Project& project, const Note& note)
        : owner(&project), target(project, &note), midi(note.getMidiNote()), finalMidi(midi),
          manual(note.getLastNonMacroMidiNote()) {}
    Note* resolve() const { return target.resolve(*owner); }
    Project* owner;
    PitchDragTarget target;
    float midi, finalMidi, manual;
  };
  bool trackGestureActive = false, trackBoxSelecting = false;
  juce::Point<float> trackGestureStart, trackGestureEnd;
  float trackGestureHitMidi = 60.0f; // the note that was grabbed
  std::vector<TrackPitchMacroTarget> trackGestureTargets;
  std::vector<TrackGestureNote> trackGestureNotes;
  std::vector<const Note*> trackBoxInitialSelection;
  std::vector<juce::Rectangle<float>> trackNoteBounds(const Note&, const Project&) const;
  void syncTrackPreviewSelection();
  InactiveLayerKey inactiveLayerKey;
  juce::Image inactiveLayer;
  // The layer is a strip wider than the view (world x of its first pixel),
  // so scrolling only moves it; while zooming the old strip is stretched.
  int inactiveStripX = 0, inactiveStripY = 0;
  double inactiveZoomChangedAt = 0.0;
  float inactiveSeenPixelsPerSecond = 0.0f, inactiveSeenPixelsPerSemitone = 0.0f;
  bool inactiveSettleQueued = false;
  std::unique_ptr<ScrollZoomController> scrollZoomController;
  std::unique_ptr<PitchEditor> pitchEditor;
  std::unique_ptr<BoxSelector> boxSelector;
  std::unique_ptr<NoteSplitter> noteSplitter;
  std::unique_ptr<PitchToolHandles> pitchToolHandles;
  std::unique_ptr<PitchToolController> pitchToolController;

  std::unique_ptr<PianoRollInteractionContext> interactionContext;

  PianoRollViewState viewState;
  int &hoveredPitchToolHandle = viewState.hoveredPitchToolHandle;
  Note *hoveredNote = nullptr;
  Button previewButton;
  Button resetButton;
  int previewButtonWidth = 28;
  int previewButtonHeight = 28;
  int resetButtonWidth = 28;
  int resetButtonHeight = 28;
  bool previewPlaybackActive = false;
  int previewPlaybackStartFrame = 0;
  int previewPlaybackEndFrame = 0;
  double previewPlaybackCurrentTime = 0.0;

  float &pixelsPerSecond = viewState.pixelsPerSecond;
  float &pixelsPerSemitone = viewState.pixelsPerSemitone;

  double &cursorTime = viewState.cursorTime;
  bool playbackActive = false;
  double &scrollX = viewState.scrollX;
  double &scrollY = viewState.scrollY;

  // Edit mode
  EditMode &editMode = viewState.editMode;
  juce::MouseCursor splitMouseCursor;
  juce::MouseCursor mergeMouseCursor;
  juce::MouseCursor zoomMouseCursor;

  // View settings
  bool &showDeltaPitch = viewState.showDeltaPitch;
  bool &showBasePitch = viewState.showBasePitch;
  bool &showSegmentsDebug = viewState.showSegmentsDebug;
  bool &showGameValuesDebug = viewState.showGameValuesDebug;
  bool &showNoteFramesDebug = viewState.showNoteFramesDebug;
  bool &showUvInterpolationDebug = viewState.showUvInterpolationDebug;
  bool &showActualF0Debug = viewState.showActualF0Debug;
  bool &showCleanedF0Debug = viewState.showCleanedF0Debug;
  bool &showVocoderF0Debug = viewState.showVocoderF0Debug;
  bool &snapToSemitoneDrag = viewState.snapToSemitoneDrag;
  DragSnapMode &dragSnapMode = viewState.dragSnapMode;
  int &pitchReferenceHz = viewState.pitchReferenceHz;
  TimelineDisplayMode &timelineDisplayMode = viewState.timelineDisplayMode;
  int &timelineBeatNumerator = viewState.timelineBeatNumerator;
  int &timelineBeatDenominator = viewState.timelineBeatDenominator;
  double &timelineTempoBpm = viewState.timelineTempoBpm;
  TimelineGridDivision &timelineGridDivision = viewState.timelineGridDivision;
  bool &timelineSnapCycle = viewState.timelineSnapCycle;
  bool &cycleEditEnabled = viewState.cycleEditEnabled;
  ScaleMode &selectedScaleMode = viewState.selectedScaleMode;
  int &selectedScaleRootNote = viewState.selectedScaleRootNote;
  std::optional<int> &previewScaleRootNote = viewState.previewScaleRootNote;
  std::optional<ScaleMode> &previewScaleMode = viewState.previewScaleMode;

  // Interaction handlers (state machine pattern)
  std::unique_ptr<LoopDragHandler> loopDragHandler_;
  std::unique_ptr<SelectHandler> selectHandler_;
  std::unique_ptr<SplitHandler> splitHandler_;
  std::unique_ptr<PitchDrawingHandler> pitchDrawingHandler_;
  std::unique_ptr<TimingHandler> timingHandler_;
  InteractionHandler *currentHandler_ = nullptr;

  std::unique_ptr<PitchDrawingConfirmationPanel> pitchDrawingConfirmationPanel;

  // Scrollbars
  juce::ScrollBar horizontalScrollBar{false};
  juce::ScrollBar verticalScrollBar{true};
  bool showHorizontalScrollBar = true;

public:
  void invalidateWaveformCache();
  void invalidateBasePitchCache();
  void beginMacroCurvePreview(const std::vector<Note*>& notes);
  void endMacroCurvePreview();
  std::function<std::vector<TrackPitchMacroTarget>()> getTrackEditTargets;
  bool beginTrackGesture(const juce::MouseEvent&);
  void updateTrackGesture(const juce::MouseEvent&);
  void finishTrackGesture();
  void beginInactiveMacroPreview(const std::vector<TrackPitchMacroTarget>& targets);

private:
  // Mouse drag throttling
  juce::int64 lastDragRepaintTime = 0;
  bool modifierZoomDragActive = false;
  juce::Point<float> modifierZoomLastPosition;
  bool modifierPanDragActive = false;
  juce::Point<float> modifierPanLastPosition;
  bool pianoKeyAuditionMouseDown = false;
  // A drag along the pitch ruler selects a range of pitches.
  bool pitchRulerSelecting = false, pitchRulerRangeActive = false;
  int pitchRulerStartMidi = 0, pitchRulerLastMidi = 0, pitchRulerMode = 0;
  std::vector<const Note *> pitchRulerBase;
  int pitchRulerMidiAt(float componentY) const;
  // The pitches selected on the ruler, shown as bands across the whole
  // timeline until the selection changes in any other way.
  std::set<int> pitchBandRows, pitchBandBase;
  std::uint64_t pitchBandKey = 0;
  std::uint64_t pitchBandSelectionKey();
  void drawPitchSelectionBands(juce::Graphics &g, juce::Rectangle<int> area, bool onKeys);
  // The notes selection commands act on: this track's, and with several
  // tracks open for editing theirs too, with times on this canvas.
  struct SelectableNote { Note *note; double start, end; };
  std::vector<SelectableNote> selectableNotes();
  bool inSelectionScope(const SelectableNote &item) const;
  void selectionChanged();
  bool middleButtonScrubActive = false;
  MainViewRegionPreviewList regionPreviews;
  bool trackViewMode = false;
  bool pinnedNotesInClipMode = false;
  bool coEditInClipMode = false;
  bool spreadUnison = false;
  // Navigation: zoom history, ruler drag, fit zooms.
  struct ZoomState { float pps; float ppsSemitone; double scrollX; double scrollY; };
  std::vector<ZoomState> zoomHistory;
  double lastZoomRememberMs = 0.0;
  juce::Point<float> shownAllZoom; // what the last "show all" set
  void rememberZoom();
  void rememberZoomThrottled();
  void applyZoomState(float pps, float ppsSemitone, double newScrollX, double newScrollY);
  void zoomToSpan(double startSeconds, double endSeconds, float lowMidi, float highMidi);
  bool rulerDragActive = false;
  int rulerDragAxis = 0; // 0 undecided, 1 cursor, 2 zoom
  juce::Point<float> rulerDragStart;
  float rulerDragStartPps = 0.0f;
  double rulerDragAnchorTime = 0.0;
  juce::Point<float> modifierZoomAnchor;
  struct ScrollBarDoubleClick : public juce::MouseListener
  {
    explicit ScrollBarDoubleClick(PianoRollComponent &o) : owner(o) {}
    void mouseDoubleClick(const juce::MouseEvent &) override { owner.zoomToFitAll(); }
    PianoRollComponent &owner;
  };
  ScrollBarDoubleClick scrollBarDoubleClick{*this};
  bool ownTrackEditable = true;
  bool activeDouble = false;
  bool pitchLinesBackground = false;
  std::vector<std::pair<int, int>> lastSelectionKeys;
  bool replaceRangesAvailable = false;
  bool replaceRangesShown = true;
  int replaceDragIndex = -1;
  bool replaceDragStart = false;
  bool replaceRangesActive() const;
  int keyMarkerAt(int componentX) const;
  void keyMarkersChanged();
  void drawKeyMarkers(juce::Graphics &g);
  void drawReplaceRanges(juce::Graphics &g);
  void showReplaceRangesMenu(const juce::MouseEvent &e);
  void commitReplaceRanges(std::vector<std::pair<double, double>> ranges);
  double regionPreviewsEndSeconds = 0.0;
  // Set when a click only activated another region (its project was not
  // ready yet), so the rest of that gesture must not edit anything.
  bool swallowGestureUntilMouseUp = false;

  // Re-applies the hover-button tooltips after a language change; the menus
  // and handle labels are built on demand, so they need nothing here.
  void refreshLocalisedText();

  LocalisationWatcher languageWatcher{[this] { refreshLocalisedText(); }};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollComponent)
};
