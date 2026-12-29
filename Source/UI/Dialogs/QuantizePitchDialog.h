#pragma once

#include "../../JuceHeader.h"
#include <functional>

namespace QuantizePitchDialog {

// Unedited controls preserve mixed per-note settings across the selection.
struct Settings {
  float center, drift, naturalness;
  bool snapToScale, includeManual;
  bool centerEdited = false, driftEdited = false, naturalnessEdited = false;
};

// The completion callback receives true only when the user explicitly
// confirms the edit. onPreview updates note positions during dragging;
// onRefreshPreview rebuilds curves and requests audio after release (or a non-drag edit).
void showPopup(juce::Component *parent,
               juce::Rectangle<int> anchorBounds,
               Settings initial,
               std::function<void(const Settings&)> onPreview,
               std::function<void(bool)> onComplete,
               std::function<void()> onRefreshPreview);

// Cancels the active preview, if any, and removes its popup.
// `within`: only a popup shown inside that component, so one window never
// closes the popup of another.
void dismissPopup(const juce::Component* within = nullptr);

// Test scripts: set the open popup's values and press OK.
void setAndAccept(float pitchCenter, bool snapToScale);

} // namespace QuantizePitchDialog
