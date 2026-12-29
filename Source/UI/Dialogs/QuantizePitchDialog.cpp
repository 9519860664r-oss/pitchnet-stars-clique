#include "QuantizePitchDialog.h"
#include "../Components/AppFont.h"
#include "../Components/DarkLookAndFeel.h"
#include "../Components/StyledWidgets.h"
#include "../../Utils/Localization.h"
#include "../../Utils/UI/Theme.h"
#include <utility>

namespace QuantizePitchDialog {
namespace {

class Content final : public juce::Component
{
public:
  Content(Settings initial, std::function<void(const Settings&)> preview,
          std::function<void(bool)> completed, std::function<void()> refreshPreview)
      : settings(initial), onPreview(std::move(preview)), onComplete(std::move(completed)),
        onRefreshPreview(std::move(refreshPreview))
  {
    const auto setupSlider = [this](juce::Label& label, MacroSlider& slider,
                                    const juce::String& name, float value, bool& edited) {
      label.setText(name, juce::dontSendNotification);
      label.setFont(AppFont::getFont(15.0f));
      label.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
      slider.setTitle(name);
      slider.setRange(0.0, 100.0, 1.0);
      slider.setTextValueSuffix(" %");
      slider.setValue(value, juce::dontSendNotification);
      slider.onDragStart = [this] { sliderDragging = true; };
      slider.onDragEnd = [this] { sliderDragging = false; refreshCorrection(); };
      slider.onValueChange = [this, &edited] { edited = true; previewCorrection(); };
      addAndMakeVisible(label);
      addAndMakeVisible(slider);
    };
    setupSlider(pitchCenterLabel, pitchCenter, TR("quantize.pitch_center"),
                initial.center, settings.centerEdited);
    setupSlider(pitchDriftLabel, pitchDrift, TR("quantize.pitch_drift"),
                initial.drift, settings.driftEdited);
    setupSlider(naturalnessLabel, naturalness, TR("quantize.naturalness"),
                initial.naturalness, settings.naturalnessEdited);
    naturalness.setTooltip(TR("quantize.naturalness_tip"));

    snapToScale.setToggleState(initial.snapToScale, juce::dontSendNotification);
    snapToScale.onClick = [this] { settings.centerEdited = true; previewCorrection(); };

    snapToScale.setButtonText(TR("quantize.snap_to_scale"));

    // Notes edited by hand are left alone unless included.
    includeManual.setToggleState(initial.includeManual, juce::dontSendNotification);
    includeManual.onClick = [this] { previewCorrection(); };
    includeManual.setButtonText(TR("quantize.include_manual"));
    includeManual.setTooltip(TR("quantize.include_manual_tip"));

    setupButton(cancelButton, TR("dialog.cancel"));
    setupButton(okButton, TR("dialog.ok"));
    cancelButton.onClick = [this] { finish(false); };
    okButton.onClick = [this] { finish(true); };

    addAndMakeVisible(snapToScale);
    addAndMakeVisible(includeManual);
    addAndMakeVisible(cancelButton);
    addAndMakeVisible(okButton);
  }

  ~Content() override
  {
    // Covers Escape/window dismissal as well as the explicit Cancel button.
    if (!finished && onComplete)
      onComplete(false);
  }

  void cancel() { finish(false); }

  void paint(juce::Graphics &g) override
  {
    g.setColour(Skin::colour(0xFF181818u));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 10.0f);
    g.setColour(APP_COLOR_BORDER.withAlpha(0.55f));
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 10.0f, 1.0f);
  }

  void resized() override
  {
    auto area = getLocalBounds().reduced(16, 10);
    const auto placeSlider = [&area](juce::Label& label, MacroSlider& slider) {
      auto row = area.removeFromTop(32);
      label.setBounds(row.removeFromLeft(106));
      slider.setBounds(row);
      area.removeFromTop(6);
    };
    placeSlider(pitchCenterLabel, pitchCenter);
    placeSlider(pitchDriftLabel, pitchDrift);
    placeSlider(naturalnessLabel, naturalness);
    includeManual.setBounds(area.removeFromTop(24));
    area.removeFromTop(6);
    auto actionRow = area.removeFromTop(24);
    snapToScale.setBounds(actionRow.removeFromLeft(148));
    auto buttons = actionRow.removeFromRight(160).translated(1, 0);
    cancelButton.setBounds(buttons.removeFromLeft(75));
    buttons.removeFromLeft(10);
    okButton.setBounds(buttons);
  }

private:
  static void setupButton(juce::TextButton &button, const juce::String &text)
  {
    button.setButtonText(text);
    button.setLookAndFeel(&DarkLookAndFeel::getInstance());
    button.setColour(juce::TextButton::buttonColourId, Skin::colour(0xFF5B5B5Bu));
    button.setColour(juce::TextButton::buttonOnColourId, Skin::colour(0xFF3E3E3Eu));
    button.setColour(juce::TextButton::textColourOffId, Skin::colour(0xFFEFEFEFu));
    button.setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

public:
  void setAndAccept(float value, bool snap)
  {
    snapToScale.setToggleState(snap, juce::dontSendNotification);
    pitchCenter.setValue(value, juce::dontSendNotification);
    settings.centerEdited = true;
    previewCorrection();
    finish(true);
  }

private:
  void finish(bool accepted)
  {
    if (finished)
      return;
    if (accepted) refreshCorrection();
    finished = true;
    if (onComplete)
      onComplete(accepted);
    auto safeThis = juce::Component::SafePointer<Content>(this);
    juce::MessageManager::callAsync([safeThis]
    {
      if (auto *content = safeThis.getComponent())
      {
        if (auto *parent = content->getParentComponent())
          parent->removeChildComponent(content);
        delete content;
      }
    });
  }

  void previewCorrection()
  {
    if (finished)
      return;
    settings.center = static_cast<float>(pitchCenter.getValue());
    settings.drift = static_cast<float>(pitchDrift.getValue());
    settings.naturalness = static_cast<float>(naturalness.getValue());
    settings.snapToScale = snapToScale.getToggleState();
    settings.includeManual = includeManual.getToggleState();
    if (onPreview) onPreview(settings);
    previewPending = true;
    if (!sliderDragging)
      refreshCorrection();
  }

  void refreshCorrection()
  {
    if (!previewPending || finished)
      return;
    previewPending = false;
    if (onRefreshPreview)
      onRefreshPreview();
  }

  Settings settings;
  std::function<void(const Settings&)> onPreview;
  std::function<void(bool)> onComplete;
  std::function<void()> onRefreshPreview;
  bool sliderDragging = false;
  bool previewPending = false;
  juce::Label pitchCenterLabel;
  MacroSlider pitchCenter;
  juce::Label pitchDriftLabel;
  MacroSlider pitchDrift;
  juce::Label naturalnessLabel;
  MacroSlider naturalness;
  StyledToggleButton snapToScale;
  StyledToggleButton includeManual;
  juce::TextButton cancelButton, okButton;
  bool finished = false;
};

juce::Component::SafePointer<Content> activePopup;
} // namespace

void setAndAccept(float pitchCenter, bool snapToScale)
{
  if (auto *content = activePopup.getComponent())
    content->setAndAccept(pitchCenter, snapToScale);
}

void dismissPopup(const juce::Component *within)
{
  if (auto *content = activePopup.getComponent())
    if (within == nullptr || within->isParentOf(content))
      content->cancel();
}

void showPopup(juce::Component *parent, juce::Rectangle<int> anchorBounds,
               Settings initial, std::function<void(const Settings&)> onPreview,
               std::function<void(bool)> onComplete,
               std::function<void()> onRefreshPreview)
{
  if (parent == nullptr)
    return;

  dismissPopup();

  constexpr int width = 340;
  constexpr int height = 192;
  auto *content = new Content(initial,
                              std::move(onPreview), std::move(onComplete),
                              std::move(onRefreshPreview));
  content->setSize(width, height);
  const auto bounds = parent->getLocalBounds();
  const int x = juce::jlimit(8, juce::jmax(8, bounds.getWidth() - width - 8),
                             anchorBounds.getRight() - width);
  const int y = juce::jlimit(0, juce::jmax(0, bounds.getHeight() - height),
                             anchorBounds.getY());
  parent->addAndMakeVisible(content);
  content->setBounds(x, y, width, height);
  content->toFront(false);
  activePopup = content;
}

} // namespace QuantizePitchDialog
