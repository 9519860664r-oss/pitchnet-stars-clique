#pragma once

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Utils/Localization.h"
#include "Buttons.h"
#include "PianoRollComponent.h"
#include "LoudnessReadout.h"
#include "NoteInspector.h"
#include "ZoomPad.h"
#include "PianoRoll/OverviewPanel.h"
#include "Workspace/RoundedCard.h"
#include <functional>

class PianoRollWorkspaceView : public juce::Component, private juce::Timer {
public:
  explicit PianoRollWorkspaceView(PianoRollComponent &pianoRoll);
  ~PianoRollWorkspaceView() override;

  void paint(juce::Graphics &g) override;
  void resized() override;
  void timerCallback() override;

  void setProject(Project *project);
  void setLoudnessShown(bool shown) { loudness.setShown(shown); }
  // Cancels Correct Pitch and the macro popups of this view. Their previews
  // live in the notes, so this comes before anything replaces or edits those.
  void dismissEditPopups();
  void showPitchCenterPopup();
  // Canvas-menu macros: 0 Quantize Time, 1 Align to Reference, 2 Leveling.
  void showMacro(int which);
  void showQuantizeTimePopup();
  void showAlignPopup();
  void showLevelingPopup();
  void showRandomDeviationsPopup();
  void commitTiming(Project &project, const std::vector<struct NoteTimingState> &before,
                    const std::vector<struct NoteTimingState> &after,
                    const juce::String &name,
                    std::unique_ptr<UndoableAction> pitch = nullptr);
  std::function<std::vector<TrackPitchMacroTarget>()> getTrackPitchMacroTargets;
  void refreshOverview();
  void repaintOverviewViewport();
  void setOverviewVisible(bool visible);
  std::function<void(bool)> onOverviewVisibilityChanged;
  void setRegionPreviews(MainViewRegionPreviewList previews);
  // Clip / Track mode (ARA only). The toggle itself lives in the toolbar.
  void setTrackViewModeAvailable(bool available);
  void setTrackViewMode(bool track);
  bool isTrackViewMode() const { return pianoRoll.isTrackViewMode(); }
  void setShowSegmentsDebug(bool show);
  PianoRollComponent &getPianoRoll() { return pianoRoll; }

private:
  void updateOverviewVisibility();
  void updateOverviewAnimation();
  PianoRollComponent &pianoRoll;
  OverviewPanel overviewPanel;
  NoteInspector noteInspector{pianoRoll};
  LoudnessReadout loudness{[this] { return pianoRoll.getProject(); }};

  RoundedCard pianoCard;
  RoundedCard overviewCard;

  ToggleButton overviewToggleButton;
  bool trackViewModeAvailable = false;
  bool overviewVisible = false;
  bool pitchCenterSnapToScale = false;
  bool pitchCenterIncludeManual = false;

  ZoomPad zoomPad;
  double lastOverviewCursorTime = -1.0;
  float overviewAnimationProgress = 0.0f;
  float overviewAnimationStartProgress = 0.0f;
  juce::uint32 overviewAnimationStartMs = 0;
  bool overviewAnimationActive = false;

  static constexpr int overviewHeight = 84;
  static constexpr int overviewAnimationMs = 220;
  static constexpr int thumbnailOuterHorizontalPadding = 7;
  static constexpr int thumbnailOuterBottomPadding = 6;
  static constexpr int cardGap = 6;
  static constexpr int thumbnailButtonSize = 21;
  static constexpr int floatingControlInset = 15;
  static constexpr int overlayControlGap = 12;

  void refreshLocalisedText();

  LocalisationWatcher languageWatcher{[this] { refreshLocalisedText(); }};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollWorkspaceView)
};
