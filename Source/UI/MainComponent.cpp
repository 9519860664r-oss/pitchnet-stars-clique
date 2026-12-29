#include "MainComponent.h"
#include "../Utils/PerfTrace.h"
#include "../Utils/UI/Skin.h"
#include "Dialogs/CreditsDialog.h"
#include "Dialogs/MacroDialog.h"
#include "Dialogs/CustomScaleDialog.h"
#include "../Models/ProjectTimelineOffset.h"
#include "GpuDeviceList.h"
#include "Main/ExportHelper.h"
#include "Main/MacMenuIconHelper.h"
#include "Components/DarkLookAndFeel.h"
#include "Components/LinkedTextView.h"
#include "../Audio/RealtimePitchProcessor.h"
#include "../Audio/IO/MidiExporter.h"
#include "../Models/ProjectSerializer.h"
#include "../Utils/AppLogger.h"
#include "../Utils/Constants.h"
#include "../Utils/UI/Theme.h"
#include "../Utils/Localization.h"
#include "../Utils/OnnxRuntime.h"
#include "../Utils/OnnxRuntimeLoader.h"
#include "../Utils/PlatformPaths.h"
#include "../Utils/SHA256Utils.h"
#include "../Utils/UI/WindowSizing.h"
#if JUCE_WINDOWS
#include "../Utils/WindowsRelease.h"
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <thread>

namespace
{
class EditorTooltipWindow final : public juce::TooltipWindow
{
public:
  juce::String getTipFor(juce::Component &component) override
  {
    for (auto *ancestor = &component; ancestor != nullptr;
         ancestor = ancestor->getParentComponent())
      if (dynamic_cast<MainComponent *>(ancestor) != nullptr
          || dynamic_cast<LinkedTextView *>(ancestor) != nullptr)
        return juce::TooltipWindow::getTipFor(component);

    return {};
  }
};

std::shared_ptr<juce::TooltipWindow> getEditorTooltipWindow()
{
  // Share one native window across plugin instances in the host process.
  static std::weak_ptr<juce::TooltipWindow> sharedWindow;
  auto window = sharedWindow.lock();
  if (window == nullptr)
  {
    window = std::make_shared<EditorTooltipWindow>();
    window->setLookAndFeel(&DarkLookAndFeel::getInstance());
    sharedWindow = window;
  }
  return window;
}

constexpr float updateSubtitleFontSize = 14.0f;
constexpr float aboutNoticesFontSize = 12.0f;
const juce::Colour updateLogScrollbarTrack(0xFF0D0B0Bu);
const juce::Colour updateLogScrollbarThumb(0xFF565656u);

struct UpdateInfo
{
  juce::String version;
  juce::String releaseNotes;
};

juce::String normalizeVersionString(juce::String version)
{
  version = version.trim();
  if (version.startsWithIgnoreCase("v"))
    version = version.substring(1);
  return version;
}

juce::String getCurrentApplicationVersion()
{
#if defined(JUCE_APPLICATION_VERSION_STRING)
  return JUCE_APPLICATION_VERSION_STRING;
#elif defined(JucePlugin_VersionString)
  return JucePlugin_VersionString;
#else
  return "1.0.0";
#endif
}

std::array<int, 4> parseVersionParts(const juce::String &version)
{
  std::array<int, 4> parts{};
  juce::StringArray tokens;
  tokens.addTokens(normalizeVersionString(version), ".", "");

  for (int i = 0; i < juce::jmin(tokens.size(), static_cast<int>(parts.size())); ++i)
    parts[static_cast<size_t>(i)] = tokens[i].getIntValue();

  return parts;
}

int compareVersions(const juce::String &lhs, const juce::String &rhs)
{
  const auto left = parseVersionParts(lhs);
  const auto right = parseVersionParts(rhs);

  for (size_t i = 0; i < left.size(); ++i)
  {
    if (left[i] < right[i])
      return -1;
    if (left[i] > right[i])
      return 1;
  }

  return 0;
}

std::optional<UpdateInfo> fetchLatestUpdateInfo(juce::WebInputStream &request)
{
  if (!request.connect(nullptr))
    return std::nullopt;

  // The Stars Clique edition checks its own GitHub releases (the latest
  // published release: tag "v1.2.3", notes in "body").
  const auto response = request.readEntireStreamAsString();
  auto release = juce::JSON::parse(response);
  if (!release.isObject())
    return std::nullopt;

  const auto latestVersion =
      normalizeVersionString(release.getProperty("tag_name", "").toString());

  if (latestVersion.isEmpty() ||
      compareVersions(latestVersion, getCurrentApplicationVersion()) <= 0)
    return std::nullopt;

#if JUCE_WINDOWS
  // A dated source snapshot can compare newer than the installed app.
  if (!WindowsRelease::hasInstaller(release))
    return std::nullopt;
#endif

  UpdateInfo info;
  info.version = latestVersion;
  info.releaseNotes = release.getProperty("body", "").toString();
  return info;
}

void styleUpdateButton(juce::TextButton &button)
{
  button.setLookAndFeel(&DarkLookAndFeel::getInstance());
  button.setColour(juce::TextButton::buttonColourId, Skin::colour(0xFF5B5B5Bu));
  button.setColour(juce::TextButton::buttonOnColourId, Skin::colour(0xFF3E3E3Eu));
  button.setColour(juce::TextButton::textColourOffId, Skin::colour(0xFFEFEFEFu));
  button.setColour(juce::TextButton::textColourOnId, Skin::colour(0xFFEFEFEFu));
  button.setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

void styleUpdateLogScrollBars(juce::Component &component)
{
  if (auto *scrollBar = dynamic_cast<juce::ScrollBar *>(&component))
  {
    scrollBar->setLookAndFeel(&DarkLookAndFeel::getInstance());
    scrollBar->setColour(juce::ScrollBar::backgroundColourId, updateLogScrollbarTrack);
    scrollBar->setColour(juce::ScrollBar::trackColourId, updateLogScrollbarTrack);
    scrollBar->setColour(juce::ScrollBar::thumbColourId, updateLogScrollbarThumb);
  }

  for (int i = 0; i < component.getNumChildComponents(); ++i)
    if (auto *child = component.getChildComponent(i))
      styleUpdateLogScrollBars(*child);
}

class UpdateAvailableContent : public juce::Component
{
public:
  UpdateAvailableContent(const juce::String &latestVersion,
                         const juce::String &currentVersion,
                         const juce::String &releaseNotes)
      : latest(latestVersion),
        current(currentVersion),
        cancelButton(TR("update.ask_later")),
        skipButton(TR("update.skip_version")),
        downloadButton(TR("update.download_now")),
        releaseNotesEditor(releaseNotes, updateSubtitleFontSize, Skin::colour(0xFF191717u))
  {
    releaseNotesEditor.setScrollBarThickness(8);
    releaseNotesEditor.setLookAndFeel(&DarkLookAndFeel::getInstance());
    styleUpdateLogScrollBars(releaseNotesEditor);
    addAndMakeVisible(releaseNotesEditor);

    for (auto *button : {&cancelButton, &skipButton, &downloadButton})
    {
      styleUpdateButton(*button);
      addAndMakeVisible(*button);
    }

    setSize(550, 386);
  }

  ~UpdateAvailableContent() override
  {
    releaseNotesEditor.setLookAndFeel(nullptr);
    cancelButton.setLookAndFeel(nullptr);
    skipButton.setLookAndFeel(nullptr);
    downloadButton.setLookAndFeel(nullptr);
  }

  void resized() override
  {
    auto bounds = getLocalBounds().reduced(24, 20);
    bounds.removeFromTop(36);
    bounds.removeFromTop(40);
    releaseNotesEditor.setBounds(bounds.removeFromTop(231));
    styleUpdateLogScrollBars(releaseNotesEditor);

    auto buttonRow = getLocalBounds().removeFromBottom(46);
    const int buttonY = buttonRow.getY() + 5;
    const int buttonH = 26;
    const int gap = 12;
    const int cancelW = 150;
    const int skipW = 150;
    const int downloadW = 150;
    const int totalW = cancelW + skipW + downloadW + gap * 2;
    int x = (getWidth() - totalW) / 2;

    downloadButton.setBounds(x, buttonY, downloadW, buttonH);
    x += downloadW + gap;
    cancelButton.setBounds(x, buttonY, cancelW, buttonH);
    x += cancelW + gap;
    skipButton.setBounds(x, buttonY, skipW, buttonH);
  }

  void paint(juce::Graphics &g) override
  {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(Skin::colour(0xFF333333u));
    g.fillRoundedRectangle(bounds, 7.0f);

    g.setColour(Skin::colour(0xFFEFEFEFu));
    g.setFont(AppFont::getFont(16.0f));
    g.drawText(TR("update.title"), 24, 24, getWidth() - 48, 24,
               juce::Justification::centred, false);

    g.setFont(juce::Font(juce::FontOptions(updateSubtitleFontSize)).boldened());
    juce::ignoreUnused(latest, current);
    g.drawFittedText(TR("update.message"),
                     24, 54, getWidth() - 48, 34,
                     juce::Justification::centred, 2);
  }

  std::function<void()> onCancel;
  std::function<void()> onSkip;
  std::function<void()> onDownload;

  juce::TextButton cancelButton;
  juce::TextButton skipButton;
  juce::TextButton downloadButton;

private:
  juce::String latest;
  juce::String current;
  LinkedTextView releaseNotesEditor;
};

class UpdateAvailableDialog : public juce::DialogWindow
{
public:
  UpdateAvailableDialog(juce::Component *parent,
                        const juce::String &latestVersion,
                        const juce::String &releaseNotes,
                        std::function<void()> onSkipVersion,
                        std::function<void()> onDownloadUpdate)
      : juce::DialogWindow("", APP_COLOR_BACKGROUND, true),
        skipCallback(std::move(onSkipVersion)),
        downloadCallback(std::move(onDownloadUpdate))
  {
    setOpaque(false);
    setUsingNativeTitleBar(false);
    setTitleBarHeight(0);
    setResizable(false, false);
    setTitleBarButtonsRequired(0, false);

    auto *content = new UpdateAvailableContent(latestVersion,
                                               getCurrentApplicationVersion(),
                                               releaseNotes);
    content->onCancel = [this] { closeButtonPressed(); };
    content->onSkip = [this]
    {
      if (skipCallback)
        skipCallback();
      closeButtonPressed();
    };
    content->onDownload = [this]
    {
      if (downloadCallback)
        downloadCallback();
      closeButtonPressed();
    };
    content->cancelButton.onClick = content->onCancel;
    content->skipButton.onClick = content->onSkip;
    content->downloadButton.onClick = content->onDownload;

    setContentOwned(content, true);
    setSize(550, 386);

    if (parent != nullptr)
      centreAroundComponent(parent, getWidth(), getHeight());
    else
      centreWithSize(getWidth(), getHeight());
  }

  void closeButtonPressed() override
  {
    exitModalState(0);
  }

  void paint(juce::Graphics &g) override
  {
    juce::ignoreUnused(g);
  }

private:
  std::function<void()> skipCallback;
  std::function<void()> downloadCallback;
};

// Keep the editor's dark styling while drawing its scrollbar like the side panel.
class AboutLookAndFeel : public DarkLookAndFeel
{
public:
  void drawScrollbar(juce::Graphics &g, juce::ScrollBar &scrollBar,
                     int x, int y, int width, int height, bool isVertical,
                     int thumbStart, int thumbSize, bool isMouseOver,
                     bool isMouseDown) override
  {
    g.fillAll(APP_COLOR_SCROLLBAR_TRACK);
    juce::LookAndFeel_V4::drawScrollbar(g, scrollBar, x, y, width, height,
                                      isVertical, thumbStart, thumbSize,
                                      isMouseOver, isMouseDown);
  }
};

void styleAboutScrollBars(juce::Component &component)
{
  if (auto *scrollBar = dynamic_cast<juce::ScrollBar *>(&component))
    styleCanvasScrollBar(*scrollBar);

  for (int i = 0; i < component.getNumChildComponents(); ++i)
    if (auto *child = component.getChildComponent(i))
      styleAboutScrollBars(*child);
}

class AboutContent : public juce::Component
{
public:
  AboutContent()
      : closeButton(TR("dialog.close")),
        noticesEditor(CreditsDialog::aboutText(), aboutNoticesFontSize,
                      Skin::colour(0xFF191717u))
  {
    noticesEditor.setScrollBarThickness(APP_SCROLLBAR_THICKNESS);
    noticesEditor.setLookAndFeel(&lookAndFeel);
    styleAboutScrollBars(noticesEditor);
    addAndMakeVisible(noticesEditor);

    styleUpdateButton(closeButton);
    addAndMakeVisible(closeButton);

    setSize(550, 386);
  }

  ~AboutContent() override
  {
    noticesEditor.setLookAndFeel(nullptr);
    closeButton.setLookAndFeel(nullptr);
  }

  void resized() override
  {
    auto bounds = getLocalBounds().reduced(24, 20);
    noticesEditor.setBounds(bounds.removeFromTop(311));
    styleAboutScrollBars(noticesEditor);

    auto buttonRow = getLocalBounds().removeFromBottom(46);
    const int buttonW = 150;
    const int buttonH = 26;
    closeButton.setBounds((getWidth() - buttonW) / 2, buttonRow.getY() + 5,
                          buttonW, buttonH);
  }

  void paint(juce::Graphics &g) override
  {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(Skin::colour(0xFF333333u));
    g.fillRoundedRectangle(bounds, 7.0f);
  }

  std::function<void()> onClose;
  juce::TextButton closeButton;

private:
  AboutLookAndFeel lookAndFeel;
  LinkedTextView noticesEditor;
};

class AboutDialog : public juce::DialogWindow
{
public:
  explicit AboutDialog(juce::Component *parent)
      : juce::DialogWindow("", APP_COLOR_BACKGROUND, true)
  {
    setOpaque(false);
    setUsingNativeTitleBar(false);
    setTitleBarHeight(0);
    setResizable(false, false);
    setTitleBarButtonsRequired(0, false);

    auto *content = new AboutContent();
    content->onClose = [this] { closeButtonPressed(); };
    content->closeButton.onClick = content->onClose;

    setContentOwned(content, true);
    setSize(550, 386);

    if (parent != nullptr)
      centreAroundComponent(parent, getWidth(), getHeight());
    else
      centreWithSize(getWidth(), getHeight());
  }

  void closeButtonPressed() override
  {
    exitModalState(0);
  }

  void paint(juce::Graphics &g) override
  {
    juce::ignoreUnused(g);
  }
};
} // namespace

class UiBrightnessEffect final : public juce::ImageEffectFilter
{
public:
  void setBrightnessPercent(double percent)
  {
    brightnessFactor = static_cast<float>(
        juce::jlimit(75.0, 200.0, percent) / 100.0);
  }

  void applyEffect(juce::Image &sourceImage, juce::Graphics &destContext,
                   float scaleFactor, float alpha) override
  {
    juce::ignoreUnused(scaleFactor);
    juce::Image::BitmapData pixels(sourceImage,
                                   juce::Image::BitmapData::readWrite);

    const auto adjustedChannel = [this](juce::uint8 channel,
                                        int maximum = 255)
    {
      return static_cast<juce::uint8>(juce::jlimit(
          0, maximum,
          static_cast<int>(std::round(static_cast<float>(channel) *
                                      brightnessFactor))));
    };

    for (int y = 0; y < pixels.height; ++y)
    {
      auto *line = pixels.getLinePointer(y);
      for (int x = 0; x < pixels.width; ++x)
      {
        auto *pixelData = line + x * pixels.pixelStride;
        if (pixels.pixelFormat == juce::Image::RGB)
        {
          auto &pixel = *reinterpret_cast<juce::PixelRGB *>(pixelData);
          pixel.setARGB(255, adjustedChannel(pixel.getRed()),
                        adjustedChannel(pixel.getGreen()),
                        adjustedChannel(pixel.getBlue()));
        }
        else if (pixels.pixelFormat == juce::Image::ARGB)
        {
          auto &pixel = *reinterpret_cast<juce::PixelARGB *>(pixelData);
          const auto pixelAlpha = pixel.getAlpha();
          pixel.setARGB(pixelAlpha,
                        adjustedChannel(pixel.getRed(), pixelAlpha),
                        adjustedChannel(pixel.getGreen(), pixelAlpha),
                        adjustedChannel(pixel.getBlue(), pixelAlpha));
        }
      }
    }

    destContext.setOpacity(alpha);
    destContext.drawImageAt(sourceImage, 0, 0, false);
  }

private:
  float brightnessFactor = 1.0f;
};

MainComponent::MainComponent(bool enableAudioDevice)
    : enableAudioDeviceFlag(enableAudioDevice), pianoRollView(pianoRoll)
{
  OnnxRuntimeLoader::ensureLoadedFromLocalDirectory();

  juce::String onnxRuntimeError;
  if (!OnnxRuntime::initialise(&onnxRuntimeError))
  {
    DBG("PitchNet: failed to initialise ONNX Runtime: " + onnxRuntimeError);
    jassertfalse;
  }

  LOG("MainComponent: constructor start");
  setSize(WindowSizing::kDefaultWidth, WindowSizing::kDefaultHeight);
  setOpaque(true); // Required for native title bar

  tooltipWindow = getEditorTooltipWindow();

  LOG("MainComponent: creating core components...");
  // Initialize components
  if (enableAudioDeviceFlag)
  {
    ownedEditorController = std::make_unique<EditorController>(true);
    editorController = ownedEditorController.get();
    if (auto *project = editorController->getProject())
      project->setTimelineDisplayMode(TimelineDisplayMode::Time);

  }
  juce::Component::SafePointer<MainComponent> safeThis(this);
  resampledLoopAudition = std::make_unique<ResampledLoopAudition>(
      [safeThis](juce::AudioBuffer<float> preview) mutable
      {
        if (!safeThis || preview.getNumSamples() == 0 ||
            !safeThis->noteDragAuditionActive)
          return;
        double auditionSampleRate = SAMPLE_RATE;
        if (auto *project = safeThis->getProject())
          auditionSampleRate = project->getAudioData().sampleRate > 0
              ? static_cast<double>(project->getAudioData().sampleRate)
              : auditionSampleRate;
        if (safeThis->isPluginMode())
        {
          // Start the host/ARA preview using the established transport path.
          // The callback below then replaces that path's source with the
          // resampled audition buffer.
          if (!safeThis->noteDragAuditionBackendPreviewStarted)
          {
            if (auto *project = safeThis->getProject(); project &&
                safeThis->onRequestBackendPreview)
            {
              safeThis->onRequestBackendPreview(
                  *project, safeThis->noteDragAuditionStartFrame,
                  safeThis->noteDragAuditionEndFrame);
            }
            safeThis->noteDragAuditionBackendPreviewStarted = true;
          }
          if (safeThis->onRequestDragAudition)
            safeThis->onRequestDragAudition(preview, auditionSampleRate);
          return;
        }
        if (auto *engine = safeThis->editorController->getAudioEngine())
        {
          engine->beginAuditionLoop(preview, auditionSampleRate);
        }
      });
  if (!isPluginMode())
  {
    ownedUndoManager = std::make_unique<PitchUndoManager>(100);
    undoManager = ownedUndoManager.get();
  }
  commandManager = std::make_unique<juce::ApplicationCommandManager>();
  if (undoManager)
  {
    undoManager->onHistoryChanged = [this]()
    {
      if (commandManager)
        commandManager->commandStatusChanged();
      toolbar.setUndoRedoEnabled(undoManager && undoManager->canUndo(),
                                 undoManager && undoManager->canRedo());
    };
  }

  // Initialize new modular components
  fileManager = std::make_unique<AudioFileManager>();
  settingsManager = std::make_unique<SettingsManager>();
  uiBrightnessEffect = std::make_unique<UiBrightnessEffect>();
  if (!isPluginMode())
    menuHandler = std::make_unique<MenuHandler>();

  LOG("MainComponent: loading ONNX models...");
  if (editorController)
  {
    editorController->setPitchDetectorType(
        settingsManager->getPitchDetectorType());
    editorController->setSynthesisEngineType(
        settingsManager->getSynthesisEngineType());
    editorController->setDeviceConfig(settingsManager->getDevice(),
                                      settingsManager->getGPUDeviceId());
    editorController->reloadInferenceModels(false);
  }

  LOG("MainComponent: wiring up components...");
  recentFiles = settingsManager->getRecentFiles();
  if (menuHandler)
  {
    menuHandler->setUndoManager(undoManager);
    menuHandler->setCommandManager(commandManager.get());
    menuHandler->setPluginMode(false);
    refreshRecentFilesMenu();
    menuHandler->setOnRecentFileSelected(
        [this](const juce::File &file)
        { openRecentFile(file); });
  }
  settingsManager->setVocoder(editorController ? editorController->getVocoder()
                                               : nullptr);

  // Load vocoder settings
  settingsManager->applySettings();

  LOG("MainComponent: initializing audio device...");
  // Initialize audio (standalone app only)
  if (auto *audioEngine = editorController
                              ? editorController->getAudioEngine()
                              : nullptr)
    audioEngine->initializeAudio(
        settingsManager->getAudioDeviceState(),
        settingsManager->getFollowSystemAudioOutput());
  LOG("MainComponent: audio initialized");

  LOG("MainComponent: setting up callbacks...");

  // Initialize view state from settings
  pianoRollView.setOverviewVisible(settingsManager->getOverviewVisible());
  pianoRollView.onOverviewVisibilityChanged = [this](bool visible)
  {
    if (auto *project = getProject())
      project->thumbnailVisible = visible;
    settingsManager->setOverviewVisible(visible);
    settingsManager->saveConfig();
  };
  toolbar.onTrackViewModeChanged = [this](bool track)
  {
    pianoRollView.setTrackViewMode(track);
    toolbar.setTrackViewMode(track);
    settingsManager->setTrackViewMode(track);
    settingsManager->saveConfig();
    if (onTrackViewModeChanged)
      onTrackViewModeChanged(track);
  };
  pianoRollView.setLoudnessShown(settingsManager->getShowLoudness());
  pianoRoll.setShowDeltaPitch(settingsManager->getShowDeltaPitch());
  pianoRoll.setShowBasePitch(settingsManager->getShowBasePitch());
  pianoRoll.setShowSegmentsDebug(
      settingsManager->getShowSegmentsDebug());
  pianoRoll.setShowGameValuesDebug(
      settingsManager->getShowGameValuesDebug());
  pianoRoll.setShowNoteFramesDebug(
      settingsManager->getShowNoteFramesDebug());
  pianoRoll.setShowUvInterpolationDebug(
      settingsManager->getShowUvInterpolationDebug());
  pianoRoll.setShowActualF0Debug(
      settingsManager->getShowActualF0Debug());
  pianoRoll.setShowCleanedF0Debug(
      settingsManager->getShowCleanedF0Debug());
  pianoRoll.setShowVocoderF0Debug(
      settingsManager->getShowVocoderF0Debug());
  pianoRollView.setShowSegmentsDebug(
      settingsManager->getShowSegmentsDebug());
  dragAuditionEnabled = settingsManager->getLiveAuditionEnabled();
  toolbar.setAuditionEnabled(dragAuditionEnabled);

  // Add child components - standalone uses menus; plugin instances do not.
#if JUCE_MAC
#else
  if (!isPluginMode() && menuHandler)
  {
    menuBar.setModel(menuHandler.get());
    menuBar.setLookAndFeel(&menuBarLookAndFeel);
    addAndMakeVisible(menuBar);
  }
#endif
  addAndMakeVisible(toolbar);
  addAndMakeVisible(workspace);
  addChildComponent(analysisBackdrop);
  addChildComponent(analysisProgressPopup);

  // Setup workspace with stacked piano roll + overview cards
  workspace.setMainContent(&pianoRollView);

  // Add parameter panel to workspace.
  workspace.addPanel("parameters", TR("panel.parameters"), &parameterPanel,
                     false);

  // Left side panel (slides in from the left, same width as the right panel).
  workspace.setLeftPanelContent("tracks", TR("panel.tracks"), &trackListPanel);
  trackListPanel.onSpreadUnisonChanged = [this](bool on) { pianoRoll.setSpreadUnison(on); };
  trackListPanel.onPreferredHeightChanged = [this]()
  {
    workspace.refreshLeftPanelContentHeight();
  };
  trackListPanel.setUseDawTrackColour(settingsManager->getUseDawTrackColour());
  trackListPanel.onUseDawTrackColourChanged = [this](bool use)
  {
    settingsManager->setUseDawTrackColour(use);
    settingsManager->saveConfig();
    // Pinned notes are outlined in the track colour; redraw them.
    if (onTrackColourModeChanged)
      onTrackColourModeChanged();
  };

  // Configure toolbar for plugin mode
  if (isPluginMode())
    toolbar.setPluginMode(true);
  toolbar.setTransportEnabled(isPluginMode());

  // Set undo manager for piano roll
  pianoRoll.setUndoManager(undoManager);
  parameterPanel.setUndoManager(undoManager);
  parameterPanel.setPluginMode(isPluginMode());
  parameterPanel.setUiBrightness(settingsManager->getUiBrightnessPercent());
  applyUiBrightness(settingsManager->getUiBrightnessPercent());
  parameterPanel.onProjectBound = [this](Project* project)
  {
    toolbar.setProject(project);
    if (hasCachedHostTimelineState)
      updateHostTimelineState(cachedHostTempoBpm, cachedHostBeatNumerator,
                              cachedHostBeatDenominator);
  };
  // The Regions card changes the panel's natural height when it appears, and
  // that height is what the side panel scrolls against.
  parameterPanel.onPreferredHeightChanged = [this]()
  {
    workspace.refreshPanelContentHeight("parameters");
  };
  parameterPanel.onUiBrightnessChanged = [this](double brightnessPercent)
  {
    settingsManager->setUiBrightnessPercent(brightnessPercent);
    applyUiBrightness(brightnessPercent);
  };
  parameterPanel.onUiBrightnessSettled = [this] { settingsManager->saveConfig(); };
  parameterPanel.onLanguageChanged = [this](const juce::String &languageCode)
  {
    // The panel has already switched the language; this only records it.
    if (settingsManager == nullptr)
      return;
    settingsManager->setLanguage(languageCode);
    settingsManager->saveConfig();
  };
  parameterPanel.setSynthesisEngine(settingsManager->getSynthesisEngineType());
  parameterPanel.onSynthesisEngineChanged = [this](SynthesisEngineType type)
  {
    const auto previous = preferredSynthesisEngine();
    settingsManager->setSynthesisEngineType(type);
    settingsManager->saveConfig();
    if (editorController)
      editorController->setSynthesisEngineType(type);
    else
      setPreferredSynthesisEngine(type);
    if (previous == type)
      return;
    // What is already edited was rendered by the other engine: render it
    // again, or one track would mix both and the others keep the old sound.
    if (onSynthesisEngineSwitched)
      onSynthesisEngineSwitched();
    else if (auto *project = getProject(); project != nullptr && project->markEditedNotesForResynthesis())
      notifyProjectEditedExternally(true);
  };
  parameterPanel.setAiResynthesisAvailable(GpuDeviceList::hasGpuInference());
  refreshRenderDeviceOptions();
  parameterPanel.onRenderDeviceChanged = [this](int deviceId)
  {
    if (settingsManager == nullptr)
      return;

    // Same rule the Settings dialog enforces: swapping the device out from
    // under a running inference is what the guard is there to prevent. Put the
    // button back on the device still in use.
    if (isInferenceBusy())
    {
      refreshRenderDeviceOptions();
      return;
    }

    settingsManager->setGPUDeviceId(deviceId);
    settingsManager->saveConfig();
    settingsManager->applySettings();
    reloadInferenceModels(true);

    // The Settings dialog, if it has been opened, is showing the old device.
    if (settingsOverlay != nullptr &&
        settingsOverlay->getSettingsComponent() != nullptr)
      settingsOverlay->getSettingsComponent()->loadSettings();
  };

  // Setup toolbar callbacks
  toolbar.onPlay = [this]()
  { play(); };
  toolbar.onPause = [this]()
  { pause(); };
  toolbar.onStop = [this]()
  { stop(); };
  toolbar.onZoomChanged = [this](float pps)
  { onZoomChanged(pps); };
  pianoRoll.onEditModeRequested = [this](EditMode mode)
  { setEditMode(mode); };
  toolbar.onEditModeChanged = [this](EditMode mode)
  { setEditMode(mode); };
  toolbar.onScaleRootChanged = [this](int)
  {
    pianoRoll.refreshScaleFromProject();
    parameterPanel.updateGlobalSliders();
    notifyProjectDataChanged();
  };
  toolbar.onScaleRootPreviewChanged = [this](std::optional<int> rootNote)
  {
    pianoRoll.setScaleRootPreview(rootNote);
  };
  toolbar.onScaleModeChanged = [this](ScaleMode)
  {
    pianoRoll.refreshScaleFromProject();
    parameterPanel.updateGlobalSliders();
    notifyProjectDataChanged();
  };
  toolbar.onScaleModePreviewChanged =
      [this](std::optional<ScaleMode> mode)
  {
    pianoRoll.setScaleModePreview(mode);
  };
  toolbar.onCreditsRequested = [this] { CreditsDialog::showPopup(this); };
  toolbar.onExportMidi = [this] { exportMidiFile(); };
  toolbar.isLoudnessShown = [this] { return settingsManager->getShowLoudness(); };
  toolbar.onShowLoudness = [this](bool show) {
    settingsManager->setShowLoudness(show);
    settingsManager->saveConfig();
    pianoRollView.setLoudnessShown(show);
  };
  toolbar.onEditCustomScale = [this]
  {
    auto anchor = toolbar.getScaleButtonBounds().translated(toolbar.getX(), toolbar.getY());
    const juce::Component::SafePointer<MainComponent> safe(this);
    CustomScaleDialog::showPopup(this, anchor, [safe] {
      if (!safe) return;
      safe->refreshSharedKey();
      safe->notifyProjectDataChanged();
    });
  };
  toolbar.onEditReferencePitch = [this]
  {
    auto *project = getProject();
    if (project == nullptr)
      return;
    MacroDialog::Field field;
    field.id = "hz";
    field.label = "A4";
    field.min = 400;
    field.max = 480;
    field.step = 1;
    field.value = project->getPitchReferenceHz();
    field.suffix = " Hz";
    const int before = project->getPitchReferenceHz();
    const juce::Component::SafePointer<MainComponent> safe(this);
    auto anchor = toolbar.getScaleButtonBounds().translated(toolbar.getX(), toolbar.getY());
    MacroDialog::showPopup(
        this, juce::Rectangle<int>(anchor.getRight(), anchor.getBottom() + 4, 0, 0),
        TR("scale.reference_pitch"), {field},
        [safe](const MacroDialog::Values &v, bool) {
          if (!safe) return;
          if (auto *p = safe->getProject())
            p->setPitchReferenceHz(static_cast<int>(v.at("hz")));
          safe->refreshKeyViews();
        },
        [safe, before](bool accepted, const MacroDialog::Values &) {
          if (!safe) return;
          if (auto *p = safe->getProject())
            if (!accepted)
              p->setPitchReferenceHz(before);
          safe->refreshKeyViews();
          safe->notifyProjectDataChanged();
        });
  };
  toolbar.onToggleLoop = [this](bool enabled)
  {
    if (auto *project = getProject())
    {
      project->setLoopEnabled(enabled);
      const auto &range = project->getLoopRange();
      const bool hasValidRange = range.endSeconds > range.startSeconds;
      toolbar.setLoopEnabled(enabled);
      pianoRoll.repaint();

      if (isPluginMode() && onRequestHostLoopRange)
        onRequestHostLoopRange(pianoRoll.projectToTimeline(range.startSeconds),
                               pianoRoll.projectToTimeline(range.endSeconds),
                               range.enabled, hasValidRange);

      if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr)
      {
        if (hasValidRange)
          audioEngine->setLoopRange(range.startSeconds, range.endSeconds);
        audioEngine->setLoopEnabled(range.enabled);
      }
    }
    else
    {
      toolbar.setLoopEnabled(false);
      pianoRoll.repaint();
    }
  };
  toolbar.onToggleParameters = [this](bool visible)
  {
    workspace.showPanel("parameters", visible);
  };
  toolbar.onToggleLeftPanel = [this](bool visible)
  {
    workspace.showLeftPanel(visible);
  };
  pianoRoll.onUndoRequested = [this]() { undo(); };
  pianoRoll.onRedoRequested = [this]() { redo(); };
  toolbar.onUndo = [this]() { undo(); };
  toolbar.onRedo = [this]() { redo(); };
  toolbar.onToggleRecord = [this](bool armed) {
    if (onRecordArmChanged)
      onRecordArmChanged(armed);
  };
  toolbar.onToggleAudition = [this](bool enabled)
  {
    dragAuditionEnabled = enabled;
    if (settingsManager)
    {
      settingsManager->setLiveAuditionEnabled(enabled);
      settingsManager->saveConfig();
    }
    if (!dragAuditionEnabled)
      finishDraggedNoteAudition();
  };
  toolbar.onCorrectPitchCenter = [this]
  {
    pianoRollView.showPitchCenterPopup();
  };
  toolbar.onLeveling = [this]
  {
    pianoRollView.showLevelingPopup();
  };
  toolbar.setUndoRedoEnabled(undoManager && undoManager->canUndo(),
                             undoManager && undoManager->canRedo());

  // Removed onRender callback - edits automatically trigger
  // real-time processing

  // Setup piano roll callbacks
  pianoRoll.onInactiveRegionClicked = [this](const juce::String &regionKey)
  {
    if (!onRegionActivationRequested)
      return;
    const bool wasFromCanvas = regionActivationFromCanvas;
    regionActivationFromCanvas = true;
    onRegionActivationRequested(regionKey);
    regionActivationFromCanvas = wasFromCanvas;
  };
  pianoRoll.onSeek = [this](double time)
  { seek(time); };
  pianoRoll.onCanvasEmptyDoubleClick = [this](double time)
  {
    seek(time);
    if (isPlaying)
      pause();
    else
      play();
  };
  pianoRoll.onPreviewRegionRequested = [this](int startFrame, int endFrame)
  { previewNoteRegion(startFrame, endFrame); };
  pianoRoll.onNoteSelected = [this](Note *note)
  { onNoteSelected(note); };
  pianoRoll.onPitchEdited = [this]()
  { onPitchEdited(); };
  pianoRoll.onAmplitudeEdited = [this]()
  {
    if (auto* project = getProject())
    {
      if (!isPluginMode() && editorController)
        if (auto* engine = editorController->getAudioEngine())
          engine->loadWaveform(project->getAudioData().waveform,
                               project->getAudioData().sampleRate, true);
      onPitchEdited();
      notifyProjectDataChanged();
      restartRunningRender();
    }
  };
  pianoRoll.onBeforeNotesChange = [this] { pianoRollView.dismissEditPopups(); };
  pianoRoll.onNotesRestructured = [this] { restartRunningRender(); };
  pianoRoll.onHistoryActionApplied = [this](bool requiresResynthesis)
  { afterHistoryChange(requiresResynthesis); };
  pianoRoll.onPitchEditFinished = [this]()
  {
    resynthesizeIncremental();
    // Trigger real-time processor update in plugin mode
    notifyProjectDataChanged();
    if (isPluginMode() && onPitchEditFinished)
      onPitchEditFinished();
  };
  pianoRoll.onPitchPreviewRenderRequested = [this]()
  {
    resynthesizeIncremental();
  };
  pianoRoll.onPitchEditCommitted = [this]()
  {
    notifyProjectDataChanged();
    if (isPluginMode() && onPitchEditFinished)
      onPitchEditFinished();
  };
  pianoRoll.onNoteDragAudition = [this](const Note &note)
  { auditionDraggedNote(note); };
  pianoRoll.onNoteDragAuditionFinished = [this]()
  { finishDraggedNoteAudition(); };
  pianoRoll.onPianoKeyAudition = [this](int midiNote)
  { auditionPianoKey(midiNote); };
  pianoRoll.onPianoKeyAuditionFinished = [this]()
  { finishPianoKeyAudition(); };
  pianoRoll.onZoomChanged = [this](float pps)
  {
    onZoomChanged(pps);
    pianoRollView.repaintOverviewViewport();
  };
  pianoRoll.onScrollChanged = [this](double x)
  {
    juce::ignoreUnused(x);
    pianoRollView.repaintOverviewViewport();
  };
  pianoRoll.onLoopRangeChanged = [this](const LoopRange &range)
  {
    toolbar.setLoopEnabled(range.enabled);
    pianoRoll.repaint();
    if (isPluginMode() && onRequestHostLoopRange)
      onRequestHostLoopRange(pianoRoll.projectToTimeline(range.startSeconds),
                             pianoRoll.projectToTimeline(range.endSeconds),
                             range.enabled,
                             range.endSeconds > range.startSeconds);

    if (auto *audioEngine = editorController
                                ? editorController->getAudioEngine()
                                : nullptr)
    {
      audioEngine->setLoopRange(range.startSeconds, range.endSeconds);
      audioEngine->setLoopEnabled(range.enabled);
    }
  };

  // Setup parameter panel callbacks
  parameterPanel.onParameterChanged = [this]()
  {
    onPitchEdited();
    notifyProjectDataChanged();
  };
  parameterPanel.onParameterEditFinished = [this]()
  {
    resynthesizeIncremental();
    // Trigger real-time processor update in plugin mode
    notifyProjectDataChanged();
    if (isPluginMode() && onPitchEditFinished)
      onPitchEditFinished();
  };
  parameterPanel.onScaleRootChanged = [this](int rootNote)
  {
    pianoRoll.setScaleRootNote(rootNote);
  };
  parameterPanel.onScaleModeChanged = [this](ScaleMode mode)
  {
    pianoRoll.setScaleMode(mode);
  };
  parameterPanel.onSnapToSemitonesChanged = [this](bool enabled)
  {
    pianoRoll.setSnapToSemitoneDrag(enabled);
  };
  parameterPanel.onDragSnapModeChanged = [this](DragSnapMode mode)
  {
    pianoRoll.setDragSnapMode(mode);
    notifyProjectDataChanged();
  };
  parameterPanel.onPitchReferenceChanged = [this](int hz)
  {
    pianoRoll.setPitchReferenceHz(hz);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineDisplayModeChanged =
      [this](TimelineDisplayMode mode)
  {
    pianoRoll.setTimelineDisplayMode(mode);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineBeatSignatureChanged =
      [this](int numerator, int denominator)
  {
    pianoRoll.setTimelineBeatSignature(numerator, denominator);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineTempoChanged = [this](double bpm)
  {
    pianoRoll.setTimelineTempoBpm(bpm);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineGridDivisionChanged =
      [this](TimelineGridDivision division)
  {
    pianoRoll.setTimelineGridDivision(division);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineSnapCycleChanged = [this](bool enabled)
  {
    pianoRoll.setTimelineSnapCycle(enabled);
    notifyProjectDataChanged();
  };
  parameterPanel.setProject(getProject());

  // Sync toolbar toggle with panel visibility
  toolbar.setParametersVisible(workspace.isPanelVisible("parameters"));
  workspace.onPanelVisibilityChanged = [this](const juce::String &id, bool visible)
  {
    if (id == "parameters")
      toolbar.setParametersVisible(visible);
  };
  toolbar.setLeftPanelVisible(workspace.isLeftPanelVisible());
  workspace.onLeftPanelVisibilityChanged = [this](bool visible)
  {
    toolbar.setLeftPanelVisible(visible);
  };
  workspace.onLayoutAnimationUpdated = [this]()
  {
    repaint(0, toolbar.getBottom(), getWidth(), 1);
  };

  // Setup audio engine callbacks
  if (auto *audioEngine = editorController
                              ? editorController->getAudioEngine()
                              : nullptr)
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);

    audioEngine->setPositionCallback([safeThis](double position)
                                     {
      if (safeThis == nullptr)
        return;
      // Throttle cursor updates - store position and let timer handle it
      safeThis->pendingCursorTime.store(position);
      safeThis->hasPendingCursorUpdate.store(true); });

    audioEngine->setFinishCallback([safeThis]()
                                   {
      if (safeThis == nullptr)
        return;
      safeThis->isPlaying = false;
      safeThis->toolbar.setPlaying(false);
      safeThis->pianoRoll.setPlaybackActive(false);
      // With Auto Scroll off, don't jump the view back to the start.
      safeThis->seek(0.0, safeThis->toolbar.isFollowPlayback()); });
  }

  // Set initial project
  pianoRoll.setProject(getProject());
  pianoRollView.setProject(getProject());

  // Register commands with the command manager
  commandManager->registerAllCommandsForTarget(this);
  commandManager->setFirstCommandTarget(this);

  if (menuHandler)
    menuHandler->setApplicationCommandManagerToWatch(commandManager.get());

#if JUCE_MAC
  if (!isPluginMode() && menuHandler)
  {
    macExtraAppleMenuItems = menuHandler->getMacExtraAppleMenu();
    juce::MenuBarModel::setMacMainMenu(menuHandler.get(), &macExtraAppleMenuItems);
    MacMenuIconHelper::applySettingsMenuIcon(TR("command.settings"));
  }
#endif

  // Add command manager key mappings as a KeyListener
  // This enables automatic keyboard shortcut dispatch
  addKeyListener(commandManager->getKeyMappings());
  setWantsKeyboardFocus(true);

  // Load config
  if (enableAudioDeviceFlag)
    settingsManager->loadConfig();

  LOG("MainComponent: starting timer...");
  // Start timer for UI updates
  startTimerHz(60);

  if (!isPluginMode())
    juce::Timer::callAfterDelay(800, [safeThis = juce::Component::SafePointer<MainComponent>(this)]
    {
      if (safeThis != nullptr)
        safeThis->checkForUpdatesOnLaunch();
    });

  LOG("MainComponent: constructor complete");
}

void MainComponent::checkForUpdatesOnLaunch()
{
  if (updateCheckThread.joinable())
    return;

  const auto skippedVersion = settingsManager
                                  ? settingsManager->getSkippedUpdateVersion()
                                  : juce::String();
  juce::Component::SafePointer<MainComponent> safeThis(this);

  updateRequest = std::make_unique<juce::WebInputStream>(
      juce::URL("https://api.github.com/repos/9519860664r-oss/pitchnet-stars-clique/releases/latest"), false);
  updateRequest->withConnectionTimeout(3000);
  updateRequest->withExtraHeaders("User-Agent: PitchNet-StarsClique\r\nAccept: application/vnd.github+json");

  updateCheckThread = std::thread([this, safeThis, skippedVersion]
  {
    auto updateInfo = fetchLatestUpdateInfo(*updateRequest);
    if (stoppingUpdateCheck.load() || !updateInfo.has_value())
      return;

    if (updateInfo->version == skippedVersion)
      return;

    juce::MessageManager::callAsync([safeThis,
                                     latestVersion = updateInfo->version,
                                     releaseNotes = updateInfo->releaseNotes]
    {
      if (safeThis != nullptr)
        safeThis->showUpdateAvailablePopup(latestVersion, releaseNotes);
    });
  });
}

void MainComponent::showUpdateAvailablePopup(const juce::String &latestVersion,
                                             const juce::String &releaseNotes)
{
  juce::Component::SafePointer<MainComponent> safeThis(this);
  auto *dialog = new UpdateAvailableDialog(
      this,
      latestVersion,
      releaseNotes,
      [safeThis, latestVersion]
      {
        if (safeThis != nullptr)
          safeThis->skipUpdateVersion(latestVersion);
      },
      []
      {
        juce::Process::openDocument("https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/latest", "");
      });

  dialog->setVisible(true);
  dialog->toFront(true);
  dialog->enterModalState(true, nullptr, true);
}

void MainComponent::showAboutPopup()
{
  auto *dialog = new AboutDialog(this);
  dialog->setVisible(true);
  dialog->toFront(true);
  dialog->enterModalState(true, nullptr, true);
}

void MainComponent::skipUpdateVersion(const juce::String &version)
{
  if (settingsManager == nullptr)
    return;

  settingsManager->setSkippedUpdateVersion(version);
  settingsManager->saveConfig();
}

void MainComponent::bindBackendController(EditorController *controller)
{
  if (!isPluginMode())
    return;

  editorController = controller;

  if (settingsManager)
  {
    settingsManager->setVocoder(editorController
                                    ? editorController->getVocoder()
                                    : nullptr);
    if (editorController)
    {
      editorController->setPitchDetectorType(
          settingsManager->getPitchDetectorType());
      editorController->setSynthesisEngineType(
          settingsManager->getSynthesisEngineType());
      editorController->setDeviceConfig(settingsManager->getDevice(),
                                        settingsManager->getGPUDeviceId());
      if (!editorController->isSelectedPitchDetectorLoaded())
        editorController->reloadInferenceModels(true);
      settingsManager->applySettings();
      refreshRenderDeviceOptions();
    }
  }

  auto *project = getProject();
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  if (project)
  {
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
  }
}

void MainComponent::bindUndoManager(PitchUndoManager *manager)
{
  if (!isPluginMode())
    return;

  if (undoManager)
    undoManager->onHistoryChanged = nullptr;

  undoManager = manager;
  pianoRoll.setUndoManager(undoManager);
  parameterPanel.setUndoManager(undoManager);

  if (undoManager)
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    undoManager->onHistoryChanged = [safeThis]()
    {
      if (safeThis == nullptr)
        return;

      if (safeThis->commandManager)
        safeThis->commandManager->commandStatusChanged();
      safeThis->toolbar.setUndoRedoEnabled(
          safeThis->undoManager && safeThis->undoManager->canUndo(),
          safeThis->undoManager && safeThis->undoManager->canRedo());
    };
  }

  if (commandManager)
    commandManager->commandStatusChanged();
  toolbar.setUndoRedoEnabled(undoManager && undoManager->canUndo(),
                             undoManager && undoManager->canRedo());
}

std::unique_ptr<Project>
MainComponent::exchangeProject(std::unique_ptr<Project> newProject)
{
  if (!isPluginMode() || editorController == nullptr)
    return newProject;

  endTransientEdits();
  auto previousProject = editorController->takeProject();
  editorController->setProject(std::move(newProject));

  auto *project = getProject();
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  toolbar.setProject(project);
  if (project)
  {
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setTransportEnabled(true);
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
    applyCachedHostLoopRange();
    if (hasAnalyzedProject() && !regionActivationFromCanvas && !pianoRoll.isTrackViewMode())
      fitAnalyzedPitchRangeToView(*project);
  }
  repaint();
  return previousProject;
}

MainViewViewportState MainComponent::getViewportState() const
{
  MainViewViewportState state;
  state.scrollX = pianoRoll.getScrollX();
  state.scrollY = pianoRoll.getScrollY();
  state.pixelsPerSecond = pianoRoll.getPixelsPerSecond();
  state.pixelsPerSemitone = pianoRoll.getPixelsPerSemitone();
  state.valid = true;
  return state;
}

void MainComponent::restoreViewportState(
    const MainViewViewportState &state)
{
  if (!state.valid)
    return;

  pianoRoll.setPixelsPerSecond(state.pixelsPerSecond, false);
  pianoRoll.setPixelsPerSemitone(state.pixelsPerSemitone, 0.0f);
  pianoRoll.setScrollX(state.scrollX);
  pianoRoll.setScrollY(state.scrollY);
  toolbar.setZoom(pianoRoll.getPixelsPerSecond());
  pianoRollView.refreshOverview();
}

void MainComponent::reloadInferenceModels(bool async)
{
  if (!settingsManager || !editorController)
    return;

  editorController->setDeviceConfig(settingsManager->getDevice(),
                                    settingsManager->getGPUDeviceId());
  editorController->reloadInferenceModels(async);
}

void MainComponent::refreshRenderDeviceOptions()
{
  if (settingsManager == nullptr)
    return;

  const auto executionDevice = settingsManager->getDevice();
  parameterPanel.setRenderDeviceOptions(
      GpuDeviceList::getDeviceNames(executionDevice),
      settingsManager->getGPUDeviceId());
}

bool MainComponent::isInferenceBusy() const
{
  if (isLoadingAudio.load())
    return true;
  if (editorController && editorController->isLoading())
    return true;
  if (editorController && editorController->isInferenceBusy())
    return true;
  return false;
}

MainComponent::~MainComponent()
{
  endTransientEdits();
  // Finish the network worker before JUCE tears down its networking state.
  stoppingUpdateCheck.store(true);
  if (updateRequest != nullptr)
    updateRequest->cancel();
  if (updateCheckThread.joinable())
    updateCheckThread.join();
  updateRequest.reset();

  setComponentEffect(nullptr);
  noteDragAuditionActive = false;
  resampledLoopAudition.reset();
#if JUCE_MAC
  if (!isPluginMode() && menuHandler)
    juce::MenuBarModel::setMacMainMenu(nullptr);
#else
  if (!isPluginMode() && menuHandler)
  {
    menuBar.setModel(nullptr);
    menuBar.setLookAndFeel(nullptr);
  }
#endif
  removeKeyListener(commandManager->getKeyMappings());
  stopTimer();

  if (auto *audioEngine = editorController
                              ? editorController->getAudioEngine()
                              : nullptr)
  {
    audioEngine->clearCallbacks();
    audioEngine->shutdownAudio();
  }

  if (enableAudioDeviceFlag)
    settingsManager->saveConfig();
}

juce::Point<int> MainComponent::getSavedWindowSize() const
{
  if (settingsManager)
    return {settingsManager->getWindowWidth(),
            settingsManager->getWindowHeight()};
  return {WindowSizing::kDefaultWidth, WindowSizing::kDefaultHeight};
}

void MainComponent::paint(juce::Graphics &g)
{
  Skin::paintBackdrop(g, *this);
}

void MainComponent::applyUiBrightness(double brightnessPercent)
{
  const double normalized = juce::jlimit(75.0, 200.0, brightnessPercent);
  uiBrightnessEffect->setBrightnessPercent(normalized);
  setComponentEffect(std::abs(normalized - 100.0) < 0.01
                         ? nullptr
                         : uiBrightnessEffect.get());
  repaint();
}

void MainComponent::resized()
{
  if (auto *project = getProject(); project && getWidth() > 0 && getHeight() > 0)
  {
    project->uiWidth = getWidth();
    project->uiHeight = getHeight();
  }
  auto bounds = getLocalBounds();

#if !JUCE_MAC
  // Menu bar at top for non-mac platforms
  if (!isPluginMode() && menuHandler)
    menuBar.setBounds(bounds.removeFromTop(24));
#endif

  // Toolbar
  toolbar.setBounds(bounds.removeFromTop(72));

  // Workspace takes remaining space (includes piano roll, panels, and sidebar)
  workspace.setBounds(bounds);

  if (settingsOverlay)
    settingsOverlay->setBounds(getLocalBounds());

  analysisBackdrop.setBounds(getLocalBounds());
  analysisProgressPopup.setBounds(getLocalBounds().withSizeKeepingCentre(399, 98));

  if (enableAudioDeviceFlag && settingsManager)
    settingsManager->setWindowSize(getWidth(), getHeight());
}

void MainComponent::mouseDown(const juce::MouseEvent &e)
{
  juce::ignoreUnused(e);
}

void MainComponent::mouseDrag(const juce::MouseEvent &e)
{
  juce::ignoreUnused(e);
}

void MainComponent::mouseDoubleClick(const juce::MouseEvent &e)
{
  juce::ignoreUnused(e);
}

void MainComponent::timerCallback()
{
  PerfTrace::Scope perfScope("main timer", 30.0);
  dispatchPendingDragAudition();
  if (onPluginUiTick)
    onPluginUiTick();

  // Consume the latest position once per UI frame.
  if (hasPendingCursorUpdate.load())
  {
    double position = pendingCursorTime.load();
    hasPendingCursorUpdate.store(false);

    if (previewRegionActive)
    {
      if (isPluginMode())
      {
        // ARA editor preview is driven locally below; host stopped/position
        // updates should not interrupt or move that preview.
      }
      else if (position >= previewRegionEndTime)
      {
        finishPreviewRegion(true);
        return;
      }
      else
      {
        pianoRoll.setPreviewPlaybackPosition(position);
        return;
      }
    }

    if (!previewRegionActive || !isPluginMode())
    {
      pianoRoll.setCursorTime(position);
      toolbar.setCurrentTime(position);

      // Follow playback: scroll to keep cursor visible
      const bool suppressPlaybackFollow =
          juce::Time::getMillisecondCounterHiRes() <
          suppressPlaybackFollowUntilMs;
      if (isPlaying && toolbar.isFollowPlayback() && !suppressPlaybackFollow)
      {
        float cursorX =
            static_cast<float>(position * pianoRoll.getPixelsPerSecond());
        float viewWidth =
            static_cast<float>(pianoRoll.getVisibleContentWidth());
        float scrollX = static_cast<float>(pianoRoll.getScrollX());
        const bool cursorVisible = cursorX >= scrollX && cursorX <= scrollX + viewWidth;

        // Auto-scroll rests while notes are selected (you are
        // editing them) and when you have scrolled away from the cursor
        // yourself; the next start of playback brings it back.
        if (!autoScrollPaused)
        {
          if (!pianoRoll.getSelectedNotes().empty())
            autoScrollPaused = true;
          else if (!cursorVisible && autoScrollLastX >= 0.0 &&
                   std::abs(pianoRoll.getScrollX() - autoScrollLastX) > 1.0)
            autoScrollPaused = true;
        }

        // If cursor is outside visible area, scroll to center it
        if (!autoScrollPaused && !cursorVisible)
        {
          double newScrollX =
              std::max(0.0, static_cast<double>(cursorX - viewWidth * 0.3f));
          pianoRoll.setScrollX(newScrollX);
        }
        autoScrollLastX = pianoRoll.getScrollX();
      }
      else if (!isPlaying)
      {
        autoScrollPaused = false;
        autoScrollLastX = -1.0;
      }
    }
  }

  if (previewRegionActive && isPluginMode())
  {
    const double elapsedSeconds =
        (juce::Time::getMillisecondCounterHiRes() -
         previewRegionWallClockStartMs) /
        1000.0;
    const double previewDuration =
        std::max(0.0, previewRegionEndTime - previewRegionStartTime);
    if (previewDuration > 0.0)
    {
      if (elapsedSeconds >= previewDuration)
      {
        pianoRoll.setPreviewPlaybackPosition(previewRegionEndTime);
        finishPreviewRegion(true);
      }
      else
      {
        pianoRoll.setPreviewPlaybackPosition(previewRegionStartTime +
                                            elapsedSeconds);
      }
    }
  }

  if (isLoadingAudio.load())
  {
    const auto progress = static_cast<float>(loadingProgress.load());

    juce::String msg;
    {
      const juce::ScopedLock sl(loadingMessageLock);
      msg = loadingMessage;
    }

    toolbar.hideProgress();
    showAnalysisProgress(progress);
    lastLoadingMessage = msg;

    return;
  }

  if (lastLoadingMessage.isNotEmpty())
  {
    toolbar.hideProgress();
    hideAnalysisProgress();
    lastLoadingMessage.clear();
  }
}

bool MainComponent::keyPressed(const juce::KeyPress &key,
                               juce::Component * /*originatingComponent*/)
{
  // All keyboard shortcuts are now handled by ApplicationCommandManager
  // This method is kept for potential future non-command keyboard handling
  juce::ignoreUnused(key);
  return false;
}

void MainComponent::whenEditsAreSafe(std::function<void()> proceed)
{
  const auto step = undoManager != nullptr ? undoManager->currentStep() : 0;
  if (isPluginMode() || getProject() == nullptr || step == savedStep)
  {
    proceed();
    return;
  }
  juce::Component::SafePointer<MainComponent> safeThis(this);
  juce::AlertWindow::showYesNoCancelBox(
      juce::AlertWindow::QuestionIcon, TR("dialog.unsaved_title"), TR("dialog.unsaved_text"),
      TR("dialog.save"), TR("dialog.dont_save"), TR("dialog.cancel"), this,
      juce::ModalCallbackFunction::create([safeThis, proceed = std::move(proceed)](int answer)
                                          {
        if (safeThis == nullptr || answer == 0)
          return;
        if (answer == 1)
          safeThis->saveProject(false, proceed);
        else
          proceed(); }));
}

void MainComponent::saveProject(bool saveAs, std::function<void()> then)
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, saveAs, then]()
                                    {
      if (safeThis != nullptr)
        safeThis->saveProject(saveAs, then); });
    return;
  }

  auto *project = getProject();
  if (!project)
    return;

  project->uiWidth = getWidth();
  project->uiHeight = getHeight();

  // The project is looked up again after the file dialog: an analysis or a new
  // take can replace it while the dialog is open.
  const auto save = [this, then](Project &toSave, const juce::File &file)
  {
    auto audioFile = toSave.getFilePath();
    if (audioFile.existsAsFile())
      toSave.setAudioSha256(SHA256Utils::fileSHA256(audioFile));
    const bool ok = ProjectSerializer::saveToFile(toSave, file);
    if (ok)
    {
      toSave.setProjectFilePath(file);
      savedStep = undoManager != nullptr ? undoManager->currentStep() : 0;
      if (then)
        juce::MessageManager::callAsync(then);
    }
    return ok;
  };
  juce::Component::SafePointer<MainComponent> safeThis(this);
  const auto reportFailure = [safeThis](const juce::File &file)
  {
    if (safeThis != nullptr)
      StyledMessageBox::show(safeThis.getComponent(), TR("dialog.save_failed"),
                             TR("dialog.failed_write_project") + "\n" + file.getFullPathName(),
                             StyledMessageBox::WarningIcon);
  };

  auto target = saveAs ? juce::File{} : project->getProjectFilePath();
  if (target == juce::File{})
  {
    // Prevent re-triggering while dialog is open
    if (fileChooser != nullptr)
      return;

    // Default next to audio if possible
    auto audio = project->getFilePath();
    if (audio.existsAsFile())
      target = audio.withFileExtension("pitchnet");
    else
      target =
          juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
              .getChildFile("Untitled.pitchnet");

#if JUCE_WINDOWS && JUCE_MODAL_LOOPS_PERMITTED
    juce::FileChooser chooser(TR("dialog.save_project"), target, "*.pitchnet",
                              true, false, this);
    if (!chooser.browseForFileToSave(true) || safeThis == nullptr)
      return;

    auto file = chooser.getResult();
    project = getProject();
    if (file == juce::File{} || project == nullptr)
      return;

    if (file.getFileExtension().isEmpty())
      file = file.withFileExtension("pitchnet");

    toolbar.showProgress(TR("progress.saving"));
    toolbar.setProgress(-1.0f);
    const bool ok = save(*project, file);
    toolbar.hideProgress();
    if (!ok)
      reportFailure(file);
    return;
#else
    fileChooser = std::make_unique<juce::FileChooser>(
        TR("dialog.save_project"), target, "*.pitchnet");

    auto chooserFlags = juce::FileBrowserComponent::saveMode |
                        juce::FileBrowserComponent::canSelectFiles |
                        juce::FileBrowserComponent::warnAboutOverwriting;

    fileChooser->launchAsync(chooserFlags, [safeThis, save, reportFailure](
                                               const juce::FileChooser &fc)
                             {
      if (safeThis == nullptr)
        return;

      auto file = fc.getResult();
      safeThis->fileChooser
          .reset(); // Allow next dialog to open (must be after getResult)

      if (file == juce::File{})
        return;

      if (file.getFileExtension().isEmpty())
        file = file.withFileExtension("pitchnet");

      safeThis->toolbar.showProgress(TR("progress.saving"));
      safeThis->toolbar.setProgress(-1.0f);

      auto *project = safeThis ? safeThis->getProject() : nullptr;
      if (!project) {
        safeThis->toolbar.hideProgress();
        return;
      }
      const bool ok = save(*project, file);
      safeThis->toolbar.hideProgress();
      if (!ok)
        reportFailure(file); });

    return;
#endif
  }

  toolbar.showProgress(TR("progress.saving"));
  toolbar.setProgress(-1.0f);

  const bool ok = save(*project, target);
  toolbar.hideProgress();
  if (!ok)
    reportFailure(target);
}

void MainComponent::openFile()
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
                                    {
      if (safeThis != nullptr)
        safeThis->openFile(); });
    return;
  }

  // Prevent re-triggering while dialog is open
  if (fileChooser != nullptr)
    return;

  fileChooser = std::make_unique<juce::FileChooser>(
      TR("dialog.select_audio"), juce::File{},
      "*.pitchnet;*.wav;*.mp3;*.flac;*.aiff");

  auto chooserFlags = juce::FileBrowserComponent::openMode |
                      juce::FileBrowserComponent::canSelectFiles;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  fileChooser->launchAsync(
      chooserFlags, [safeThis](const juce::FileChooser &fc)
      {
        if (safeThis == nullptr)
          return;

        auto file = fc.getResult();
        safeThis->fileChooser.reset(); // Allow next dialog to open
        if (file.existsAsFile()) {
          safeThis->whenEditsAreSafe([safeThis, file] {
            if (safeThis == nullptr)
              return;
            if (file.hasFileExtension("pitchnet"))
              safeThis->openProjectFile(file);
            else
              safeThis->loadAudioFile(file);
          });
        } });
}

void MainComponent::refreshRecentFilesMenu()
{
  if (menuHandler)
    menuHandler->setRecentFiles(recentFiles);
  if (menuHandler)
    menuHandler->menuItemsChanged();
}

void MainComponent::addRecentFile(const juce::File &file)
{
  if (!file.existsAsFile())
    return;

  const auto fullPath = file.getFullPathName();
  recentFiles.removeString(fullPath);
  recentFiles.insert(0, fullPath);

  constexpr int kMaxRecentFiles = 10;
  while (recentFiles.size() > kMaxRecentFiles)
    recentFiles.remove(recentFiles.size() - 1);

  if (settingsManager)
  {
    settingsManager->setLastFilePath(file);
    settingsManager->setRecentFiles(recentFiles);
    settingsManager->saveConfig();
  }
  refreshRecentFilesMenu();
}

void MainComponent::refreshLocalisedText()
{
  // Command names and categories are read back from the string table every
  // time JUCE asks for them, so the menus only need to be told to reread.
  if (commandManager)
    commandManager->commandStatusChanged();

  if (menuHandler)
  {
    menuHandler->menuItemsChanged();

#if JUCE_MAC
    if (!isPluginMode())
    {
      macExtraAppleMenuItems = menuHandler->getMacExtraAppleMenu();
      juce::MenuBarModel::setMacMainMenu(menuHandler.get(),
                                         &macExtraAppleMenuItems);
    }
#endif
  }

  resized();
  repaint();
}

void MainComponent::openRecentFile(const juce::File &file)
{
  if (!file.existsAsFile())
  {
    StyledMessageBox::show(this, TR("dialog.recent_missing"),
                           TR("dialog.file_not_found") + "\n" +
                               file.getFullPathName(),
                           StyledMessageBox::WarningIcon);
    recentFiles.removeString(file.getFullPathName());
    if (settingsManager)
    {
      settingsManager->setRecentFiles(recentFiles);
      settingsManager->saveConfig();
    }
    refreshRecentFilesMenu();
    return;
  }

  juce::Component::SafePointer<MainComponent> safeThis(this);
  whenEditsAreSafe([safeThis, file] {
    if (safeThis == nullptr)
      return;
    if (file.hasFileExtension("pitchnet"))
      safeThis->openProjectFile(file);
    else
      safeThis->loadAudioFile(file);
  });
}

// openProjectFile and loadAudioFile implementations are in Main/MainComponent_ProjectIO.cpp

void MainComponent::analyzeAudio()
{
  auto *project = getProject();
  if (!project || !editorController)
    return;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->analyzeAudioAsync(
      [safeThis](Project &projectRef)
      {
        if (safeThis == nullptr)
          return;
        safeThis->pianoRoll.setProject(&projectRef);
        safeThis->pianoRollView.setProject(&projectRef);
        safeThis->fitAnalyzedPitchRangeToView(projectRef);
        safeThis->pianoRoll.repaint();

        // Analysis may have fallen back to CPU inference and taken the
        // synthesis engine with it. Keep the Synthesis card showing whatever
        // is actually rendering.
        if (safeThis->editorController != nullptr)
          safeThis->parameterPanel.setSynthesisEngine(
              safeThis->editorController->getSynthesisEngineType());
      },
      [safeThis]()
      {
        if (safeThis == nullptr)
          return;
        safeThis->notifyProjectDataChanged();
      });
}

void MainComponent::analyzeAudio(
    Project &targetProject,
    const std::function<void(double, const juce::String &)> &onProgress,
    std::function<void()> onComplete)
{
  if (editorController)
  {
    editorController->analyzeAudio(targetProject, onProgress, onComplete);
  }
}

void MainComponent::fitAnalyzedPitchRangeToView(Project &project)
{
  float minMidi = std::numeric_limits<float>::max();
  float maxMidi = std::numeric_limits<float>::lowest();

  for (const auto &note : project.getNotes())
  {
    if (note.isRest())
      continue;

    const float midi = note.getAdjustedMidiNote();
    if (!std::isfinite(midi))
      continue;

    minMidi = std::min(minMidi, midi);
    maxMidi = std::max(maxMidi, midi);
  }

  if (minMidi == std::numeric_limits<float>::max())
  {
    const auto &f0 = project.getAudioData().f0;
    for (float freq : f0)
    {
      if (freq <= 50.0f || !std::isfinite(freq))
        continue;

      const float midi = freqToMidi(freq);
      if (!std::isfinite(midi))
        continue;

      minMidi = std::min(minMidi, midi);
      maxMidi = std::max(maxMidi, midi);
    }
  }

  if (minMidi != std::numeric_limits<float>::max() && maxMidi >= minMidi)
  {
    maxMidi = std::min(maxMidi + 1.0f, static_cast<float>(MAX_MIDI_NOTE));
    pianoRoll.fitPitchRangeToView(minMidi, maxMidi);
  }
}

void MainComponent::exportFile()
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
                                    {
      if (safeThis != nullptr)
        safeThis->exportFile(); });
    return;
  }

  auto *project = getProject();
  if (!project)
    return;

  // Prevent re-triggering while dialog is open
  if (fileChooser != nullptr)
    return;

  const int inputSampleRate = project->getAudioData().sampleRate;
  juce::Component::SafePointer<MainComponent> safeThis(this);
  ExportHelper::showExportSettingsDialogAsync(
      this, inputSampleRate, settingsManager->getExportSettings(),
      [safeThis](std::optional<ExportHelper::ExportSettings> exportSettings)
      {
        if (safeThis == nullptr || !exportSettings.has_value())
          return;

        safeThis->settingsManager->setExportSettings(*exportSettings);
        safeThis->settingsManager->saveConfig();

        auto performExport = [safeThis, exportSettings](const juce::File &targetFile)
        {
          if (safeThis == nullptr)
            return;

          auto *activeProject = safeThis->getProject();
          if (!activeProject)
            return;

          auto file = targetFile;
          const auto extension = ExportHelper::getFormatExtension(exportSettings->format);
          if (file.getFileExtension().isEmpty())
            file = file.withFileExtension(extension);

          auto &audioData = activeProject->getAudioData();
          juce::AudioBuffer<float> sourceBuffer;
          sourceBuffer.makeCopyOf(audioData.waveform);
          const int sourceRate = audioData.sampleRate;

          safeThis->toolbar.showProgress(TR("progress.exporting_audio"));
          safeThis->toolbar.setProgress(-1.0f);
          safeThis->toolbar.setEnabled(false);

          std::thread([safeThis, settings = *exportSettings, file = std::move(file),
                       sourceBuffer = std::move(sourceBuffer), sourceRate]() mutable
                      {
            juce::String error;
            bool success = false;

            do {
              juce::AudioBuffer<float> exportBuffer =
                  ExportHelper::convertChannels(sourceBuffer, settings.channels);
              exportBuffer = ExportHelper::resampleAudio(exportBuffer, sourceRate, settings.sampleRate);

              // The file that is there stays until the new one is complete.
              juce::TemporaryFile unfinished(file);
              auto fileStream = std::make_unique<juce::FileOutputStream>(unfinished.getFile());
              if (!fileStream || !fileStream->openedOk()) {
                error = TR("dialog.failed_open") + "\n" + file.getFullPathName();
                break;
              }
              std::unique_ptr<juce::OutputStream> outputStream = std::move(fileStream);

              juce::AudioFormatManager formatManager;
              formatManager.registerBasicFormats();
              auto *format = ExportHelper::findFormatForExtension(
                  formatManager, ExportHelper::getFormatExtension(settings.format));
              if (!format) {
                error = TR("error.no_exporter") + " " +
                        ExportHelper::getFormatDisplayName(settings.format);
                break;
              }

              auto writerOptions = juce::AudioFormatWriterOptions{}
                                       .withSampleRate(settings.sampleRate)
                                       .withNumChannels(exportBuffer.getNumChannels())
                                       .withBitsPerSample(settings.bitsPerSample);
              constexpr int ogg192KbpsQualityOption = 6;
              if (settings.format == ExportHelper::ExportFormat::ogg)
                writerOptions = writerOptions.withQualityOptionIndex(
                    ogg192KbpsQualityOption);

              auto writer = format->createWriterFor(outputStream, writerOptions);
              if (!writer) {
                error = TR("dialog.failed_create_writer") + "\n" +
                        file.getFullPathName();
                break;
              }

              success = writer->writeFromAudioSampleBuffer(
                  exportBuffer, 0, exportBuffer.getNumSamples());
              writer->flush();
              writer.reset();
              if (!success) {
                error = TR("dialog.failed_write") + "\n" + file.getFullPathName();
                break;
              }
              success = unfinished.overwriteTargetFileWithTemporary();
              if (!success)
                error = TR("dialog.failed_delete") + "\n" + file.getFullPathName();
            } while (false);

            juce::MessageManager::callAsync([safeThis, success, error]() {
              if (safeThis == nullptr)
                return;
              safeThis->toolbar.setEnabled(true);
              safeThis->toolbar.hideProgress();
              if (!success) {
                StyledMessageBox::show(
                    safeThis.getComponent(), TR("dialog.export_failed"), error,
                    StyledMessageBox::WarningIcon);
              }
            }); })
              .detach();
        };

        if (safeThis->fileChooser != nullptr)
          return;

        juce::File defaultFile;
        if (!safeThis->isPluginMode())
        {
          if (auto *activeProject = safeThis->getProject())
          {
            if (activeProject->getFilePath().existsAsFile())
              defaultFile = activeProject->getFilePath();
            else if (activeProject->getProjectFilePath().existsAsFile())
              defaultFile = activeProject->getProjectFilePath();

            // Save dialogs need a full file path to initialise both the folder
            // and filename consistently across native platform backends.
            if (defaultFile != juce::File{})
              defaultFile = defaultFile.withFileExtension(
                  ExportHelper::getFormatExtension(exportSettings->format));
          }
        }

        safeThis->fileChooser = std::make_unique<juce::FileChooser>(
            TR("dialog.save_audio"), defaultFile,
            ExportHelper::getFormatWildcard(exportSettings->format));

        auto chooserFlags = juce::FileBrowserComponent::saveMode |
                            juce::FileBrowserComponent::canSelectFiles |
                            juce::FileBrowserComponent::warnAboutOverwriting;

        safeThis->fileChooser->launchAsync(
            chooserFlags, [safeThis, performExport](const juce::FileChooser &fc)
            {
              if (safeThis == nullptr)
                return;
              const auto file = fc.getResult();
              safeThis->fileChooser.reset();
              if (file == juce::File{})
                return;
              performExport(file); });
      });
}

bool MainComponent::writeMidiExport(const juce::File &file, const Project &project,
                                    const MidiExportOptions &options)
{
  // All tracks shown in the editor, each on its own MIDI channel.
  if (midiExportTracksProvider)
  {
    auto tracks = midiExportTracksProvider();
    if (tracks.size() > 1)
      return MidiExporter::exportTracksToFile(tracks, file, options);
  }
  return MidiExporter::exportToFile(project.getNotes(), file, options);
}

void MainComponent::exportMidiFile()
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
                                    {
      if (safeThis != nullptr)
        safeThis->exportMidiFile(); });
    return;
  }

  auto *project = getProject();
  if (!project)
    return;

  // Prevent re-triggering while dialog is open
  if (fileChooser != nullptr)
    return;

  const auto &notes = project->getNotes();
  if (notes.empty())
  {
    StyledMessageBox::show(this, TR("dialog.export_failed"),
                           TR("dialog.no_notes_to_export"),
                           StyledMessageBox::WarningIcon);
    return;
  }

  // Suggest filename based on project or audio file
  juce::File defaultFile;
  if (project->getFilePath().existsAsFile())
  {
    defaultFile = project->getFilePath().withFileExtension("mid");
  }
  else if (project->getProjectFilePath().existsAsFile())
  {
    defaultFile = project->getProjectFilePath().withFileExtension("mid");
  }

#if JUCE_WINDOWS && JUCE_MODAL_LOOPS_PERMITTED
  juce::FileChooser chooser(TR("dialog.export_midi"), defaultFile,
                            "*.mid;*.midi", true, false, this);
  juce::Component::SafePointer<MainComponent> safeThis(this);
  if (!chooser.browseForFileToSave(true) || safeThis == nullptr)
    return;

  auto file = chooser.getResult();
  // Another take may have arrived while the dialog was open.
  project = getProject();
  if (file == juce::File{} || project == nullptr || project->getNotes().empty())
    return;

  // Ensure .mid extension
  if (file.getFileExtension().isEmpty())
    file = file.withFileExtension("mid");

  // Show progress
  toolbar.showProgress(TR("progress.exporting_midi"));
  toolbar.setProgress(0.3f);

  // Configure export options
  MidiExporter::ExportOptions options;
  options.tempo = static_cast<float>(project->getTimelineTempoBpm());
  options.ticksPerQuarterNote = 480;
  options.velocity = 100;
  options.quantizePitch = true; // Round to nearest semitone

  toolbar.setProgress(0.6f);

  // Export using adjusted pitch data (includes user edits)
  bool success = writeMidiExport(file, *project, options);

  toolbar.setProgress(1.0f);
  toolbar.hideProgress();

  if (!success)
  {
    StyledMessageBox::show(
        this, TR("dialog.export_failed"),
        TR("dialog.failed_write_midi") + "\n" + file.getFullPathName(),
        StyledMessageBox::WarningIcon);
  }
#else
  fileChooser = std::make_unique<juce::FileChooser>(
      TR("dialog.export_midi"), defaultFile, "*.mid;*.midi");

  auto chooserFlags = juce::FileBrowserComponent::saveMode |
                      juce::FileBrowserComponent::canSelectFiles |
                      juce::FileBrowserComponent::warnAboutOverwriting;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  fileChooser->launchAsync(
      chooserFlags, [safeThis](const juce::FileChooser &fc)
      {
        if (safeThis == nullptr)
          return;

        auto file = fc.getResult();
        safeThis->fileChooser
            .reset(); // Allow next dialog to open (must be after getResult)

        if (file == juce::File{})
          return;

        // Ensure .mid extension
        if (file.getFileExtension().isEmpty())
          file = file.withFileExtension("mid");

        // Show progress
        safeThis->toolbar.showProgress(TR("progress.exporting_midi"));
        safeThis->toolbar.setProgress(0.3f);

        auto *project = safeThis ? safeThis->getProject() : nullptr;
        if (!project)
          return;

        // Configure export options
        MidiExporter::ExportOptions options;
        options.tempo = static_cast<float>(project->getTimelineTempoBpm());
        options.ticksPerQuarterNote = 480;
        options.velocity = 100;
        options.quantizePitch = true; // Round to nearest semitone

        safeThis->toolbar.setProgress(0.6f);

        // Export using adjusted pitch data (includes user edits)
        bool success = safeThis->writeMidiExport(file, *project, options);

        safeThis->toolbar.setProgress(1.0f);
        safeThis->toolbar.hideProgress();

        if (!success) {
          StyledMessageBox::show(
              safeThis.getComponent(), TR("dialog.export_failed"),
              TR("dialog.failed_write_midi") + "\n" + file.getFullPathName(),
              StyledMessageBox::WarningIcon);
        } });
#endif
}

void MainComponent::play()
{
  auto *project = getProject();

  // In plugin mode, playback is controlled by the host. Update immediately for
  // responsiveness; host/ARA callbacks will keep the state in sync.
  if (isPluginMode())
  {
    if (onRequestHostPlayState)
      onRequestHostPlayState(true);
    isPlaying = true;
    toolbar.setPlaying(true);
    pianoRoll.setPlaybackActive(true);
    return;
  }

  if (!project || project->getAudioData().waveform.getNumSamples() == 0)
  {
    isPlaying = false;
    toolbar.setPlaying(false);
    pianoRoll.setPlaybackActive(false);
    return;
  }

  // Standalone mode: use AudioEngine for playback
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;

  const auto &loopRange = project->getLoopRange();
  if (loopRange.isValid())
  {
    double position = audioEngine->getPosition();
    if (position < loopRange.startSeconds || position >= loopRange.endSeconds)
    {
      audioEngine->seek(loopRange.startSeconds);
      pianoRoll.setCursorTime(loopRange.startSeconds);
      toolbar.setCurrentTime(loopRange.startSeconds);
    }
  }

  isPlaying = true;
  toolbar.setPlaying(true);
  pianoRoll.setPlaybackActive(true);
  audioEngine->play();
}

void MainComponent::pause()
{
  if (previewRegionActive)
  {
    finishPreviewRegion(true);
    return;
  }

  // In plugin mode, playback is controlled by the host
  if (isPluginMode())
  {
    if (onRequestHostPlayState)
      onRequestHostPlayState(false);
    isPlaying = false;
    toolbar.setPlaying(false);
    pianoRoll.setPlaybackActive(false);
    return;
  }

  // Standalone mode: use AudioEngine for playback
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;
  isPlaying = false;
  toolbar.setPlaying(false);
  pianoRoll.setPlaybackActive(false);
  audioEngine->pause();
}

void MainComponent::stop()
{
  if (previewRegionActive)
  {
    finishPreviewRegion(false);
  }

  // In plugin mode, playback is controlled by the host
  if (isPluginMode())
  {
    if (onRequestHostStop)
      onRequestHostStop();
    isPlaying = false;
    toolbar.setPlaying(false);
    pianoRoll.setPlaybackActive(false);
    seek(0.0);
    return;
  }

  // Standalone mode: use AudioEngine for playback
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;
  isPlaying = false;
  toolbar.setPlaying(false);
  pianoRoll.setPlaybackActive(false);
  audioEngine->stop();
  // With Auto Scroll off, don't jump the view back to the start.
  seek(0.0, toolbar.isFollowPlayback());
}

void MainComponent::seek(double time, bool scrollToCursor)
{
  // In plugin mode, request a host seek when the host supports it and update
  // the UI cursor immediately for responsiveness.
  if (isPluginMode())
  {
    // 'time' is project time; the host expects its own timeline.
    if (onRequestHostSeek)
      onRequestHostSeek(pianoRoll.projectToTimeline(time));
    pendingCursorTime.store(time);
    pianoRoll.setCursorTime(time);
    toolbar.setCurrentTime(time);
    return;
  }

  // Standalone mode: use AudioEngine for seeking
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;
  audioEngine->seek(time);
  pendingCursorTime.store(time);
  pianoRoll.setCursorTime(time);
  toolbar.setCurrentTime(time);

  if (!scrollToCursor)
    return;

  // Scroll view to make cursor visible
  float cursorX = static_cast<float>(time * pianoRoll.getPixelsPerSecond());
  float viewWidth = static_cast<float>(pianoRoll.getVisibleContentWidth());
  float scrollX = static_cast<float>(pianoRoll.getScrollX());

  // If cursor is outside visible area, scroll to show it
  if (cursorX < scrollX || cursorX > scrollX + viewWidth)
  {
    // Center cursor in view, or scroll to start if time is 0
    double newScrollX;
    if (time < 0.001)
    {
      newScrollX = 0.0; // Go to start
    }
    else
    {
      newScrollX =
          std::max(0.0, static_cast<double>(cursorX - viewWidth * 0.3));
    }
    pianoRoll.setScrollX(newScrollX);
  }
}

void MainComponent::previewNoteRegion(int startFrame, int endFrame)
{
  if (endFrame <= startFrame)
    return;

  const double startTime = framesToSeconds(startFrame);
  const double endTime = framesToSeconds(endFrame);
  if (endTime <= startTime)
    return;

  if (isPluginMode())
  {
    previewRegionActive = true;
    previewRegionStartTime = startTime;
    previewRegionEndTime = endTime;
    previewRegionReturnTime = pianoRoll.getCursorTime();
    previewRegionWallClockStartMs = juce::Time::getMillisecondCounterHiRes();
    previewRegionWasProjectPlaying = isPlaying;
    pianoRoll.setPreviewPlaybackState(true, startFrame, endFrame);
    pianoRoll.setPreviewPlaybackPosition(startTime);

    if (auto *project = getProject(); project && onRequestBackendPreview)
      onRequestBackendPreview(*project, startFrame, endFrame);

    return;
  }

  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;

  previewRegionActive = true;
  previewRegionStartTime = startTime;
  previewRegionEndTime = endTime;
  previewRegionReturnTime = pianoRoll.getCursorTime();
  previewRegionWallClockStartMs = juce::Time::getMillisecondCounterHiRes();
  previewRegionWasProjectPlaying = isPlaying;
  pianoRoll.setPreviewPlaybackState(true, startFrame, endFrame);
  pianoRoll.setPreviewPlaybackPosition(startTime);

  audioEngine->seek(startTime);
  audioEngine->play();
}

void MainComponent::finishPreviewRegion(bool restorePosition)
{
  if (!previewRegionActive)
    return;

  const double returnTime = previewRegionReturnTime;
  const bool shouldResumeProjectPlayback =
      previewRegionWasProjectPlaying && restorePosition;
  previewRegionActive = false;
  previewRegionStartTime = 0.0;
  previewRegionWallClockStartMs = 0.0;
  previewRegionWasProjectPlaying = false;
  pianoRoll.setPreviewPlaybackState(false, 0, 0);

  if (isPluginMode())
  {
    if (onStopBackendPreview)
      onStopBackendPreview();

    juce::ignoreUnused(shouldResumeProjectPlayback);
    hasPendingCursorUpdate.store(false);
    return;
  }

  if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr)
  {
    audioEngine->pause();
    if (restorePosition)
      audioEngine->seek(returnTime);
    if (shouldResumeProjectPlayback)
      audioEngine->play();
  }

  pendingCursorTime.store(returnTime);
  hasPendingCursorUpdate.store(false);
}

void MainComponent::auditionDraggedNote(const Note &note)
{
  if (!dragAuditionEnabled || !resampledLoopAudition || note.isRest())
    return;

  std::vector<float> source;
  if (auto *project = getProject())
  {
    // Use the same timeline audio that the normal note-preview signal path
    // reads, rather than depending on optional/stale per-note clip caches.
    const auto &audioData = project->getAudioData();
    const auto &waveform = audioData.originalWaveform.getNumSamples() > 0
                               ? audioData.originalWaveform
                               : audioData.waveform;
    const int startFrame = note.getSrcStartFrame() >= 0
                               ? note.getSrcStartFrame()
                               : note.getStartFrame();
    const int endFrame = note.getSrcEndFrame() > startFrame
                             ? note.getSrcEndFrame()
                             : note.getEndFrame();
    const int startSample = juce::jlimit(0, waveform.getNumSamples(),
                                         startFrame * HOP_SIZE);
    const int endSample = juce::jlimit(startSample, waveform.getNumSamples(),
                                       endFrame * HOP_SIZE);
    if (endSample > startSample)
    {
      const auto *samples = waveform.getReadPointer(0);
      source.assign(samples + startSample, samples + endSample);
    }
  }

  if (source.empty())
    return;

  if (!noteDragAuditionActive)
  {
    noteDragAuditionActive = true;
    noteDragAuditionBackendPreviewStarted = false;
    if (!isPluginMode())
    {
      auto *engine = editorController ? editorController->getAudioEngine() : nullptr;
      if (!engine)
      {
        noteDragAuditionActive = false;
        return;
      }
      noteDragAuditionWasPlaying = engine->isPlaying();
      noteDragAuditionReturnTime = engine->getPosition();
    }
  }

  const float shift = note.getAdjustedMidiNote() - note.getOriginalMidiNote();
  noteDragAuditionStartFrame = note.getStartFrame();
  noteDragAuditionEndFrame = note.getEndFrame();
  pendingNoteDragAuditionSource = std::move(source);
  pendingNoteDragAuditionShift = shift;
  pendingNoteDragAuditionMidiNote = note.getAdjustedMidiNote();
  noteDragAuditionLastInputMs = juce::Time::currentTimeMillis();
  noteDragAuditionPending = true;
}

void MainComponent::dispatchPendingDragAudition()
{
  if (!noteDragAuditionActive || !noteDragAuditionPending ||
      !resampledLoopAudition)
    return;

  const auto now = juce::Time::currentTimeMillis();
  if (now - noteDragAuditionLastInputMs < noteDragAuditionDebounceMs)
    return;

  noteDragAuditionPending = false;
  resampledLoopAudition->request(std::move(pendingNoteDragAuditionSource),
                                 pendingNoteDragAuditionShift,
                                 pendingNoteDragAuditionMidiNote);
}

void MainComponent::finishDraggedNoteAudition()
{
  if (!noteDragAuditionActive)
    return;

  if (resampledLoopAudition)
    resampledLoopAudition->cancel();
  noteDragAuditionPending = false;
  pendingNoteDragAuditionSource.clear();

  if (isPluginMode())
  {
    if (onStopDragAudition)
      onStopDragAudition();
    noteDragAuditionActive = false;
    noteDragAuditionBackendPreviewStarted = false;
    return;
  }

  if (auto *engine = editorController ? editorController->getAudioEngine() : nullptr)
  {
    engine->endAuditionLoop();
    if (noteDragAuditionWasPlaying)
      engine->play();
    else
      engine->pause();
  }

  noteDragAuditionActive = false;
  noteDragAuditionBackendPreviewStarted = false;
  noteDragAuditionWasPlaying = false;
}

void MainComponent::auditionPianoKey(int midiNote)
{
  constexpr double bufferDurationSeconds = 1.0;
  constexpr double fallbackSampleRate = 44100.0;
  constexpr float amplitude = 0.18f;
  constexpr int fadeSamples = 256;

  const double sampleRate =
      getProject() && getProject()->getAudioData().sampleRate > 0
          ? static_cast<double>(getProject()->getAudioData().sampleRate)
          : fallbackSampleRate;
  const int samples =
      juce::jmax(2, juce::roundToInt(bufferDurationSeconds * sampleRate));
  juce::AudioBuffer<float> tone(1, samples);
  const double frequency = 440.0 * std::pow(2.0, (midiNote - 69) / 12.0);

  for (int sample = 0; sample < samples; ++sample)
  {
    const float fadeIn =
        juce::jmin(1.0f, static_cast<float>(sample) / fadeSamples);
    const float fadeOut = juce::jmin(
        1.0f, static_cast<float>(samples - 1 - sample) / fadeSamples);
    const float value = amplitude * fadeIn * fadeOut *
                        std::sin(juce::MathConstants<double>::twoPi * frequency *
                                 static_cast<double>(sample) / sampleRate);
    tone.setSample(0, sample, value);
  }

  if (isPluginMode())
  {
    // ARA starts the host preview signal flow for a range; the temporary tone
    // buffer then replaces that source in the established audition path.
    if (auto *project = getProject(); project && onRequestBackendPreview)
      onRequestBackendPreview(*project, 0, 1);
    if (onRequestDragAudition)
      onRequestDragAudition(tone, sampleRate);
  }
  else if (auto *engine = editorController ? editorController->getAudioEngine()
                                            : nullptr)
  {
    pianoKeyAuditionWasPlaying = engine->isPlaying();
    pianoKeyAuditionReturnTime = engine->getPosition();
    engine->beginAuditionLoop(tone, sampleRate);
  }
  else
  {
    return;
  }

  pianoKeyAuditionActive = true;
}

void MainComponent::finishPianoKeyAudition()
{
  if (!pianoKeyAuditionActive)
    return;

  if (isPluginMode())
  {
    if (onStopDragAudition)
      onStopDragAudition();
  }
  else if (auto *engine = editorController ? editorController->getAudioEngine()
                                            : nullptr)
  {
    engine->endAuditionLoop();
    if (pianoKeyAuditionWasPlaying)
      engine->play();
    else
    {
      engine->pause();
      engine->seek(pianoKeyAuditionReturnTime);
    }
  }

  pianoKeyAuditionActive = false;
  pianoKeyAuditionWasPlaying = false;
}

void MainComponent::jumpTransport(bool forward)
{
  auto *project = getProject();
  if (!project)
    return;

  double currentTime = pendingCursorTime.load();
  if (!isPluginMode())
  {
    if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr)
      currentTime = audioEngine->getPosition();
  }

  const double duration = project->getAudioData().getDuration();
  double targetTime = currentTime;

  if (project->getTimelineDisplayMode() == TimelineDisplayMode::Beats)
  {
    const double bpm = juce::jlimit(20.0, 300.0, project->getTimelineTempoBpm());
    const int numerator = juce::jmax(1, project->getTimelineBeatNumerator());
    const int denominator = juce::jmax(1, project->getTimelineBeatDenominator());
    const double beatSeconds = (60.0 / bpm) * (4.0 / static_cast<double>(denominator));
    const double barSeconds = beatSeconds * static_cast<double>(numerator);

    if (barSeconds > 1.0e-6)
    {
      constexpr double epsilon = 1.0e-6;
      const double barPosition = currentTime / barSeconds;
      targetTime = forward
                       ? (std::floor(barPosition + epsilon) + 1.0) * barSeconds
                       : (std::ceil(barPosition - epsilon) - 1.0) * barSeconds;
    }
  }
  else
  {
    constexpr double epsilon = 1.0e-6;
    targetTime = forward
                     ? (std::floor(currentTime / 2.0 + epsilon) + 1.0) * 2.0
                     : (std::ceil(currentTime / 2.0 - epsilon) - 1.0) * 2.0;
  }

  seek(juce::jlimit(0.0, duration, targetTime));
}

void MainComponent::resynthesizeIncremental()
{

  auto *project = getProject();
  if (!project || !editorController)
  {
    return;
  }

  toolbar.showProgress(TR("progress.synthesizing"));
  toolbar.setProgress(-1.0f);
  setToolGroupEnabled(false);

  if (isPluginMode() && onRequestBackendRender)
  {
    onRequestBackendRender(*project);
    return;
  }

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->resynthesizeIncrementalAsync(
      *project,
      [safeThis](const juce::String &message)
      {
        if (safeThis == nullptr)
          return;
        safeThis->toolbar.showProgress(message);
      },
      [safeThis](bool success)
      {
        if (safeThis == nullptr)
          return;

        safeThis->setToolGroupEnabled(true);
        safeThis->toolbar.hideProgress();

        if (!success)
        {
          return;
        }

        safeThis->pianoRoll.invalidateWaveformCache();
        safeThis->pianoRoll.repaint();
        if (safeThis->isPluginMode())
          safeThis->notifyProjectDataChanged();
      },
      pendingIncrementalResynth,
      isPluginMode());
}

void MainComponent::onNoteSelected(Note *note)
{
  parameterPanel.setSelectedNote(note);
}

void MainComponent::onPitchEdited()
{
  pianoRoll.repaint();
  pianoRollView.refreshOverview();
  parameterPanel.updateFromNote();
}

void MainComponent::onZoomChanged(float pixelsPerSecond)
{
  if (isSyncingZoom)
    return;

  isSyncingZoom = true;

  // Update all components with zoom centered on cursor
  pianoRoll.setPixelsPerSecond(pixelsPerSecond, true);
  toolbar.setZoom(pixelsPerSecond);
  pianoRollView.repaintOverviewViewport();

  isSyncingZoom = false;
}

void MainComponent::notifyProjectDataChanged()
{
  if (onProjectDataChanged)
    onProjectDataChanged();
}

void MainComponent::restartRunningRender()
{
  if (!toolGroupEnabled)
    resynthesizeIncremental();
}

void MainComponent::endTransientEdits()
{
  QuantizePitchDialog::dismissPopup(this);
  MacroDialog::dismissPopup(this);
  pianoRoll.cancelTransientEdits();
}

void MainComponent::undo()
{
  if (pianoRoll.isGestureActive())
    return;
  // While a pitch drawing is open, undo takes back its last point.
  if (pianoRoll.removeLastPitchDrawingPoint())
    return;
  // Restore any transient preview before changing history.
  endTransientEdits();

  if (undoManager && undoManager->canUndo())
  {
    LOG("history: undo " + undoManager->getUndoName());
    afterHistoryChange(undoManager->undo());
  }
}

void MainComponent::redo()
{
  if (pianoRoll.isGestureActive())
    return;
  // Restore any transient preview before changing history.
  endTransientEdits();

  if (undoManager && undoManager->canRedo())
  {
    LOG("history: redo " + undoManager->getRedoName());
    afterHistoryChange(undoManager->redo());
  }
}

void MainComponent::afterHistoryChange(bool requiresResynthesis)
{
  pianoRoll.notesReplaced();
  parameterPanel.updateFromNote();
  pianoRoll.invalidateBasePitchCache(); // Refresh cache after note split etc.
  pianoRoll.repaint();
  pianoRollView.refreshOverview();

  if (requiresResynthesis && getProject())
  {
    // Don't mark all notes as dirty - the action marked the notes it changed
    // and set any F0 dirty range. This avoids synthesizing the entire project.
    resynthesizeIncremental();
  }
  else if (getProject())
  {
    // Gain edits changed the audio in place; the step may come from a window
    // that is closed by now, so nobody else tells the host.
    pianoRoll.invalidateWaveformCache();
    notifyProjectDataChanged();
    restartRunningRender();
  }

  // Update command states (undo/redo availability changed)
  if (commandManager)
    commandManager->commandStatusChanged();
}

void MainComponent::setEditMode(EditMode mode)
{
  pianoRoll.setEditMode(mode);
  toolbar.setEditMode(pianoRoll.getEditMode());

  // Update command states (draw mode toggle state changed)
  if (commandManager)
    commandManager->commandStatusChanged();
}

void MainComponent::setToolGroupEnabled(bool enabled)
{
  toolGroupEnabled = enabled;
  toolbar.setToolGroupEnabled(enabled);

  if (commandManager)
    commandManager->commandStatusChanged();
}

void MainComponent::segmentIntoNotes()
{
  auto *project = getProject();
  if (!project || !editorController)
    return;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->segmentIntoNotesAsync(
      [safeThis](Project &projectRef)
      {
        if (safeThis == nullptr)
          return;
        safeThis->pianoRoll.setProject(&projectRef);
        safeThis->pianoRollView.setProject(&projectRef);
      },
      [safeThis]()
      {
        if (safeThis == nullptr)
          return;
        safeThis->pianoRoll.invalidateBasePitchCache();
        safeThis->pianoRoll.repaint();
      });
}

void MainComponent::segmentIntoNotes(Project &targetProject)
{
  if (editorController)
  {
    editorController->segmentIntoNotes(targetProject, [this]()
                                       {
      pianoRoll.invalidateBasePitchCache();
      pianoRoll.repaint(); },
                                       [this](double progress)
                                       { showAnalysisProgress(progress); });
    hideAnalysisProgress();
  }
}

void MainComponent::showAnalysisProgress(double progress)
{
  endTransientEdits();
  analysisProgressPopup.setProgress(progress);
  if (!analysisBackdrop.isVisible())
    analysisBackdrop.setVisible(true);
  analysisBackdrop.toFront(false);

  if (!analysisProgressPopup.isVisible())
    analysisProgressPopup.setVisible(true);
  analysisProgressPopup.toFront(false);
}

void MainComponent::hideAnalysisProgress()
{
  if (analysisProgressPopup.isVisible())
    analysisProgressPopup.setVisible(false);
  if (analysisBackdrop.isVisible())
    analysisBackdrop.setVisible(false);
  if (liveRecordingActive)
  {
    liveRecordingActive = false;
    pianoRoll.beginLiveRecordingWaveform(0.0, 0.0);
  }
}

void MainComponent::finishBackendRender(bool success)
{
  setToolGroupEnabled(true);
  toolbar.hideProgress();

  if (!success)
    return;

  pianoRoll.invalidateWaveformCache();
  pianoRoll.repaint();
}

void MainComponent::showSettings()
{
  if (!settingsOverlay)
  {
    // Pass AudioDeviceManager only in standalone mode
    juce::AudioDeviceManager *deviceMgr = nullptr;
    if (!isPluginMode() && editorController &&
        editorController->getAudioEngine())
      deviceMgr = &editorController->getAudioEngine()->getDeviceManager();

    settingsOverlay =
        std::make_unique<SettingsOverlay>(settingsManager.get(), deviceMgr);
    addAndMakeVisible(settingsOverlay.get());
    settingsOverlay->setVisible(false);
    settingsOverlay->onClose = [this]()
    {
      if (settingsOverlay)
        settingsOverlay->setVisible(false);
    };

    settingsOverlay->getSettingsComponent()->onSettingsChanged = [this]()
    {
      settingsManager->applySettings();
      reloadInferenceModels(true);
      // Execution provider or device may have changed; both decide what the
      // Rendering card's device row offers.
      refreshRenderDeviceOptions();
    };
    settingsOverlay->getSettingsComponent()->canChangeDevice = [this]()
    {
      return !isInferenceBusy();
    };
    settingsOverlay->getSettingsComponent()->onPitchDetectorChanged =
        [this](PitchDetectorType type)
    {
      if (editorController)
        editorController->setPitchDetectorType(type);
    };
    settingsOverlay->getSettingsComponent()->onShowSegmentsDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowSegmentsDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowSegmentsDebug(show);
      pianoRollView.setShowSegmentsDebug(show);
      pianoRollView.refreshOverview();
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowGameValuesDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowGameValuesDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowGameValuesDebug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowNoteFramesDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowNoteFramesDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowNoteFramesDebug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowUvInterpolationDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowUvInterpolationDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowUvInterpolationDebug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowActualF0DebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowActualF0Debug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowActualF0Debug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowCleanedF0DebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowCleanedF0Debug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowCleanedF0Debug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowVocoderF0DebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowVocoderF0Debug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowVocoderF0Debug(show);
      pianoRoll.repaint();
    };
  }

  settingsOverlay->setBounds(getLocalBounds());
  settingsOverlay->setVisible(true);
  settingsOverlay->toFront(true);
  settingsOverlay->grabKeyboardFocus();
}

bool MainComponent::isInterestedInFileDrag(const juce::StringArray &files)
{
  if (isPluginMode())
    return false;

  for (const auto &file : files)
  {
    if (file.endsWithIgnoreCase(".pitchnet") || file.endsWithIgnoreCase(".wav") ||
        file.endsWithIgnoreCase(".mp3") ||
        file.endsWithIgnoreCase(".flac") || file.endsWithIgnoreCase(".aiff") ||
        file.endsWithIgnoreCase(".ogg"))
      return true;
  }
  return false;
}

void MainComponent::filesDropped(const juce::StringArray &files, int /*x*/,
                                 int /*y*/)
{
  if (files.isEmpty())
    return;

  openFileFromPath(juce::File(files[0]));
}

void MainComponent::openFileFromPath(const juce::File &file)
{
  if (isPluginMode())
    return;

  if (!file.existsAsFile())
    return;

  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, file]()
                                    {
      if (safeThis != nullptr)
        safeThis->openFileFromPath(file); });
    return;
  }

  juce::Component::SafePointer<MainComponent> safeThis(this);
  whenEditsAreSafe([safeThis, file] {
    if (safeThis == nullptr)
      return;
    if (file.hasFileExtension("pitchnet"))
      safeThis->openProjectFile(file);
    else
      safeThis->loadAudioFile(file);
  });
}

void MainComponent::prepareVocoderForEngine()
{
  if (editorController == nullptr ||
      preferredSynthesisEngine() != SynthesisEngineType::Vocoder)
    return;
  auto *vocoder = editorController->getVocoder();
  if (vocoder == nullptr || vocoder->isLoaded())
    return;
  const auto modelPath = PlatformPaths::getVocoderModelFile();
  if (!modelPath.exists())
  {
    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::WarningIcon, TR("error.missing_model"),
        TR("error.vocoder_not_found") + "\n" + modelPath.getFullPathName() + "\n\n" +
            TR("error.install_models"));
    return;
  }
  // In the background: the first render waits for it, the window does not.
  editorController->preloadVocoderAsync();
}

void MainComponent::setHostAudio(const juce::AudioBuffer<float> &buffer,
                                 double sampleRate,
                                 double timelineOffsetSeconds)
{
  if (!isPluginMode())
    return;

  if (!editorController)
    return;

  showAnalysisProgress(0.0);

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->setHostAudioAsync(
      buffer, sampleRate,
      [safeThis](double p, const juce::String &msg)
      {
        if (safeThis == nullptr)
          return;
        juce::MessageManager::callAsync([safeThis, p, msg]()
                                        {
          if (safeThis == nullptr)
            return;

          safeThis->toolbar.hideProgress();
          safeThis->showAnalysisProgress(p); });
      },
      [safeThis, timelineOffsetSeconds]()
      {
        if (safeThis == nullptr)
          return;

        if (safeThis->undoManager)
          safeThis->undoManager->clear();

        auto *project = safeThis->getProject();
        if (!project)
          return;

        project->getAudioData().timelineOffsetSeconds =
            std::max(0.0, timelineOffsetSeconds);

        safeThis->pianoRoll.setProject(project);
        safeThis->pianoRollView.setProject(project);
        safeThis->parameterPanel.setProject(project);
        safeThis->toolbar.setTotalTime(project->getAudioData().getDuration());
        safeThis->toolbar.setTransportEnabled(true);
        safeThis->applyCachedHostLoopRange();

        safeThis->fitAnalyzedPitchRangeToView(*project);

        // AI needs its model; Classic does not. Either way the track is
        // ready now: nothing below waits for (or is skipped by) the model.
        safeThis->prepareVocoderForEngine();

        safeThis->repaint();

        safeThis->notifyProjectDataChanged();

        safeThis->hideAnalysisProgress();
        safeThis->toolbar.hideProgress();
      });
}

void MainComponent::beginLiveRecording(double sampleRate,
                                       double timelineOffsetSeconds)
{
  if (!isPluginMode())
    return;
  liveRecordingActive = true;
  pianoRoll.beginLiveRecordingWaveform(sampleRate, timelineOffsetSeconds);
}

void MainComponent::appendLiveRecordingAudio(
    const juce::AudioBuffer<float> &buffer)
{
  if (!isPluginMode())
    return;
  pianoRoll.appendLiveRecordingWaveform(buffer);
}

void MainComponent::setTimelineDisplayOffset(double seconds)
{
  // Switching active modifications changes project-time coordinates, not the
  // host transport. Preserve both the drawn cursor and any queued host update
  // in host time so the next timer tick cannot restore the old coordinates.
  const bool preserveTrackCursor = pianoRoll.isTrackViewMode();
  const double cursorHostTime =
      pianoRoll.projectToTimeline(pianoRoll.getCursorTime());
  const double pendingHostTime =
      pianoRoll.projectToTimeline(pendingCursorTime.load());

  pianoRoll.setTimelineDisplayOffset(seconds);

  if (preserveTrackCursor)
  {
    const double cursorTime = pianoRoll.timelineToProject(cursorHostTime);
    pianoRoll.setCursorTime(cursorTime);
    pendingCursorTime.store(pianoRoll.timelineToProject(pendingHostTime));
    toolbar.setCurrentTime(cursorTime);
  }

  // pianoRoll's own setter skips repainting when the offset is unchanged,
  // which a right-edge-only resize never changes (the offset is purely
  // start-derived). This is the only signal PluginProcessor sends on ANY
  // active-region property update though, so the highlighted region's
  // extent - which does change on a right-edge resize - would otherwise
  // stay stale until the region is deselected and reselected.
  pianoRoll.repaint();

  // The cached loop range is host timeline seconds, mapped to project time
  // through this same offset - a moved region invalidates that mapping until
  // it is recomputed here.
  applyCachedHostLoopRange();
  // Track mode places every other region through this offset.
  if (pianoRoll.isTrackViewMode())
    pianoRollView.refreshOverview();
}

void MainComponent::updateHostAudioTimelineOffset(double timelineOffsetSeconds)
{
  if (!isPluginMode())
    return;

  auto *project = getProject();
  if (!project)
    return;

  if (!ProjectTimelineOffset::apply(*project, timelineOffsetSeconds))
    return;
  auto &audioData = project->getAudioData();
  toolbar.setTotalTime(audioData.getDuration());
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  repaint();
  notifyProjectDataChanged();
}

void MainComponent::clearHostAudio()
{
  if (!isPluginMode())
    return;

  clearProjectForNewLoad();
  hideAnalysisProgress();
  toolbar.hideProgress();
  notifyProjectDataChanged();
}

void MainComponent::focusTimelineRange(double startSeconds, double endSeconds)
{
  const double start = std::max(pianoRoll.getTimelineStart(), startSeconds);
  const double end = std::max(start, endSeconds);
  const double pixelsPerSecond = pianoRoll.getPixelsPerSecond();
  const int visibleWidth = pianoRoll.getVisibleContentWidth();
  if (pixelsPerSecond <= 0.0 || visibleWidth <= 0)
    return;

  const double rangeWidth = (end - start) * pixelsPerSecond;
  double newScrollX = start * pixelsPerSecond;

  if (rangeWidth > 0.0 && rangeWidth < static_cast<double>(visibleWidth) * 0.75)
    newScrollX += rangeWidth * 0.5 - static_cast<double>(visibleWidth) * 0.5;
  else
    newScrollX -= static_cast<double>(visibleWidth) * 0.12;

  pianoRoll.setScrollX(newScrollX); // clamps to the timeline start/end
  pianoRollView.repaintOverviewViewport();

  // Let a host selection visually win over the playback follow cursor for a
  // short moment, even if the transport is running elsewhere.
  suppressPlaybackFollowUntilMs =
      juce::Time::getMillisecondCounterHiRes() + 1200.0;
}

void MainComponent::updatePlaybackPosition(double timeSeconds)
{
  if (!isPluginMode())
    return;

  // The host reports transport position on ITS timeline; everything below is
  // in project time. Convert here, at the boundary. Do not clamp before the
  // conversion - with a negative display offset a valid host position maps to
  // a valid project position that a zero clamp would destroy.
  // Track mode may show host time before the active take's own zero, i.e. a
  // negative project time; the canvas's timeline start is the true floor.
  double displayTime = std::max(pianoRoll.getTimelineStart(),
                                pianoRoll.timelineToProject(timeSeconds));

  // The host playhead can continue past the active ARA region. Retain that
  // furthest position as part of the timeline so follow-playback can scroll
  // there instead of stopping at the region's audio end.
  if (PerfTrace::file() && std::floor(displayTime) != std::floor(pianoRoll.getCursorTime()))
    PerfTrace::mark("cursor host=" + juce::String(timeSeconds, 4) +
                    " display=" + juce::String(displayTime, 4));
  if (pianoRoll.extendTimelineTo(displayTime))
    pianoRollView.refreshOverview();

  // Update cursor position using the same mechanism as AudioEngine
  pendingCursorTime.store(displayTime);
  hasPendingCursorUpdate.store(true);
}

void MainComponent::updateHostPlaybackState(bool hostIsPlaying)
{
  if (!isPluginMode())
    return;

  isPlaying = hostIsPlaying;
  toolbar.setPlaying(hostIsPlaying);
  pianoRoll.setPlaybackActive(hostIsPlaying);
}

void MainComponent::updateHostTimelineState(double bpm, int numerator,
                                            int denominator)
{
  if (!isPluginMode())
    return;

  hasCachedHostTimelineState = true;
  cachedHostTempoBpm = bpm;
  cachedHostBeatNumerator = numerator;
  cachedHostBeatDenominator = denominator;

  // Analysis and project restoration can replace timeline settings without a
  // host tempo change. Reapply the host values whenever a project is bound.
  if (auto *project = getProject())
  {
    project->setTimelineTempoBpm(bpm);
    project->setTimelineBeatSignature(numerator, denominator);
  }
  parameterPanel.setHostTimelineState(bpm, numerator, denominator);
  pianoRoll.setTimelineTempoBpm(bpm);
  pianoRoll.setTimelineBeatSignature(numerator, denominator);
}

void MainComponent::updateHostLoopRange(double startSeconds, double endSeconds,
                                        bool enabled, bool hasRange)
{
  hasCachedHostLoopRange = true;
  cachedHostLoopStartSeconds = startSeconds;
  cachedHostLoopEndSeconds = endSeconds;
  cachedHostLoopEnabled = enabled;
  cachedHostLoopHasRange = hasRange;

  applyCachedHostLoopRange();
}

void MainComponent::applyCachedHostLoopRange()
{
  if (!hasCachedHostLoopRange)
    return;

  auto *project = getProject();
  if (!project)
    return;

  if (cachedHostLoopHasRange &&
      cachedHostLoopEndSeconds > cachedHostLoopStartSeconds)
  {
    // Cached values are host timeline seconds; the project's loop range is
    // stored in project (modification) time, same as everything else drawn.
    project->setLoopRange(
        pianoRoll.timelineToProject(cachedHostLoopStartSeconds),
        pianoRoll.timelineToProject(cachedHostLoopEndSeconds));
    project->setLoopEnabled(cachedHostLoopEnabled);
  }
  else
  {
    if (cachedHostLoopHasRange)
      project->clearLoopRange();
    else
      project->setLoopEnabled(false);
  }

  toolbar.setLoopEnabled(cachedHostLoopEnabled);
  pianoRoll.repaint();
}

bool MainComponent::hasAnalyzedProject() const
{
  if (auto *project = getProject())
  {
    auto &audioData = project->getAudioData();
    return audioData.waveform.getNumSamples() > 0 && !audioData.f0.empty();
  }
  return false;
}

void MainComponent::bindRealtimeProcessor(RealtimePitchProcessor &processor)
{
  processor.setProject(getProject());
}

juce::String MainComponent::serializeProjectJson() const
{
  if (auto *project = getProject())
  {
    auto json = ProjectSerializer::toJson(*project);
    return juce::JSON::toString(json, false);
  }
  return {};
}

bool MainComponent::restoreProjectJson(const juce::String &jsonString)
{
  if (jsonString.isEmpty())
    return false;
  if (auto *project = getProject())
  {
    auto json = juce::JSON::parse(jsonString);
    if (json.isObject())
    {
      endTransientEdits();
      if (!ProjectSerializer::fromJson(*project, json))
        return false;

      pianoRoll.setProject(project);
      pianoRollView.setProject(project);
      restoreProjectPresentation();
      parameterPanel.setProject(project);
      toolbar.setTotalTime(project->getAudioData().getDuration());
      toolbar.setTransportEnabled(true);
      toolbar.setLoopEnabled(project->getLoopRange().enabled);
      applyCachedHostLoopRange();
      if (hasAnalyzedProject())
        fitAnalyzedPitchRangeToView(*project);
      repaint();
      notifyProjectDataChanged();
      return true;
    }
  }
  return false;
}

bool MainComponent::restoreProjectSnapshot(const Project &snapshot)
{
  liveRecordingActive = false;
  if (auto *project = getProject())
  {
    const auto macroParameters =
        isPluginMode() ? project->getMacroParameters() : nullptr;
    endTransientEdits();
    *project = snapshot;
    if (project->getAudioData().deferredMel)
        ProjectSerializer::restoreMel(project->getAudioData());
    if (macroParameters)
      project->setMacroParameters(macroParameters);
    pianoRoll.setProject(project);
    pianoRollView.setProject(project);
    restoreProjectPresentation();
    parameterPanel.setProject(project);
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setTransportEnabled(true);
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
    applyCachedHostLoopRange();
    if (hasAnalyzedProject())
      fitAnalyzedPitchRangeToView(*project);
    repaint();
    notifyProjectDataChanged();
    return true;
  }
  return false;
}

void MainComponent::notifyHostStopped()
{
  if (!isPluginMode())
    return;

  if (previewRegionActive)
    return;

  updateHostPlaybackState(false);
}

void MainComponent::triggerResynthesis()
{
  if (!isPluginMode())
    return;

  // Triggered by DAW parameter automation (pitch offset, formant shift).
  // These parameters affect the complete render and do not dirty a particular
  // note, so explicitly request a full-range incremental pass.
  if (auto *project = getProject())
  {
    const int totalFrames = static_cast<int>(
        project->getAudioData().melSpectrogram.size());
    if (totalFrames > 0)
      project->setF0DirtyRange(0, totalFrames);
  }
  resynthesizeIncremental();
  notifyProjectDataChanged();
  if (onPitchEditFinished)
    onPitchEditFinished();
}

void MainComponent::setTrackViewModeAvailable(bool available) {
  toolbar.setTrackViewAvailable(available);
  // The left side panel is ARA only, like the Clip / Track toggle.
  toolbar.setLeftPanelAvailable(available);
  if (!available)
    workspace.showLeftPanel(false);
  pianoRollView.setTrackViewModeAvailable(available);
  const bool track = available && settingsManager != nullptr &&
                     settingsManager->getTrackViewMode();
  pianoRollView.setTrackViewMode(track);
  toolbar.setTrackViewMode(track);
}

void MainComponent::updateRegionPreviews(MainViewRegionPreviewList previews) {
  pianoRoll.setRegionPreviews(previews);
  pianoRollView.setRegionPreviews(std::move(previews));
}

void MainComponent::refreshSharedKey() {
  // Key, A4, custom scale and key changes are shared by every track.
  if (auto *project = getProject()) {
    if (!project->getUseProjectKey())
      project->setUseProjectKey(true);
  }
  refreshKeyViews();
}

void MainComponent::refreshKeyViews() {
  if (auto *project = getProject())
    pianoRoll.setPitchReferenceHz(project->getPitchReferenceHz());
  pianoRoll.refreshScaleFromProject();
  parameterPanel.updateGlobalSliders();
  toolbar.refreshScaleLabel();
  pianoRoll.repaint();
}

void MainComponent::sharedKeyArrived() {
  // In Clip view a clip may have been given a key of its own. It keeps it, as
  // the clips that are not on screen do.
  if (auto *project = getProject();
      project != nullptr && !project->getUseProjectKey() && !pianoRoll.isTrackViewMode())
    refreshKeyViews();
  else
    refreshSharedKey();
  if (auto *project = getProject())
    project->setModified(true);
  notifyProjectDataChanged();
}

void MainComponent::setTrackListAvailable(bool available) {
  toolbar.setLeftPanelAvailable(available);
  // Without ARA every track shares one key: no per-track override.
  toolbar.setSharedKeyScope(available);
  if (!available)
    workspace.showLeftPanel(false);
  pianoRoll.setPinnedNotesInClipMode(available);
  // Open by default the first time; afterwards the user's choice stays.
  if (available && !trackListShownByDefault) {
    trackListShownByDefault = true;
    showTrackList(true);
  }
}

void MainComponent::showTrackList(bool show) {
  workspace.showLeftPanel(show);
  toolbar.setLeftPanelVisible(workspace.isLeftPanelVisible());
}

void MainComponent::updateTrackList(
    const std::vector<MainViewTrackEntry> &tracks,
    const juce::String &activeKey) {
  trackListPanel.setTracks(tracks, activeKey);
  pianoRoll.setActiveDouble(std::any_of(tracks.begin(), tracks.end(), [&](const auto& track) {
    return track.key == activeKey && track.role == 2 && track.groupId.isNotEmpty();
  }));
}

void MainComponent::setHostTransportControlAvailable(bool available)
{
  hostTransportControlAvailable = available;

  // Play / stop / cycle only make sense when the host transport is reachable
  // (ARA). In non-ARA plugin mode the plugin cannot move the host playhead, so
  // those controls - and cycle-range editing on the timeline - stay inert.
  toolbar.setHostTransportAvailable(available);
  pianoRoll.setCycleEditEnabled(available);

  if (!available)
  {
    isPlaying = false;
    toolbar.setPlaying(false);
  }

  if (commandManager)
    commandManager->commandStatusChanged();
}

bool MainComponent::isARAModeActive() const
{
  // Check if we're in plugin mode and have project data from ARA
  // ARA mode is indicated by having project data but no manual capture
  // In ARA mode, audio comes from ARA document controller, not from
  // processBlock
  if (!isPluginMode())
    return false;

  // If we have project data and it wasn't captured manually, it's likely from
  // ARA This is a heuristic - in a real implementation, we'd track this
  // explicitly
  if (auto *project = getProject();
      project && project->getAudioData().waveform.getNumSamples() > 0)
  {
    // Check if we're not currently capturing (which would indicate non-ARA
    // mode) Note: This requires access to PluginProcessor, which we don't have
    // here A better approach would be to set a flag when ARA audio is received
    return true; // Assume ARA if we have project data in plugin mode
  }

  return false;
}

// ApplicationCommandTarget interface implementations
juce::ApplicationCommandTarget *MainComponent::getNextCommandTarget()
{
  return nullptr;
}

void MainComponent::getAllCommands(juce::Array<juce::CommandID> &commands)
{
  // Register all application commands that MainComponent handles
  const juce::CommandID commandArray[] = {
      // File commands
      CommandIDs::openFile,
      CommandIDs::saveProject,
      CommandIDs::saveProjectAs,
      CommandIDs::exportAudio,
      CommandIDs::exportMidi,
      CommandIDs::quit,

      // Edit commands
      CommandIDs::undo,
      CommandIDs::redo,
      CommandIDs::selectAll,
      CommandIDs::copyNotes,
      CommandIDs::cutNotes,
      CommandIDs::pasteNotes,

      // View commands
      CommandIDs::showSettings,
      CommandIDs::showAbout,
      CommandIDs::showDeltaPitch,
      CommandIDs::showBasePitch,

      // Transport commands
      CommandIDs::playPause,
      CommandIDs::stop,
      CommandIDs::goToStart,
      CommandIDs::goToEnd,

      // Edit mode commands
      CommandIDs::activateMainTool,
      CommandIDs::activateSplitTool,
      CommandIDs::activatePitchDrawingTool,
      CommandIDs::activateTimingTool};

  commands.addArray(commandArray, sizeof(commandArray) / sizeof(commandArray[0]));
}

void MainComponent::getCommandInfo(juce::CommandID commandID,
                                   juce::ApplicationCommandInfo &result)
{
  const auto primaryModifier =
#if JUCE_MAC
      juce::ModifierKeys::commandModifier;
#else
      juce::ModifierKeys::ctrlModifier;
#endif
  auto *project = getProject();
  switch (commandID)
  {
  // File commands
  case CommandIDs::openFile:
    result.setInfo(TR("command.open_audio"), TR("command.open_audio.desp"), TR("menu.file"), 0);
    // In a DAW these keys are the song's: Ctrl+S there must save the song.
    if (!isPluginMode())
      result.addDefaultKeypress('o', primaryModifier);
    break;

  case CommandIDs::saveProject:
    result.setInfo(TR("command.save_project"), TR("command.save_project.desp"), TR("menu.file"), 0);
    if (!isPluginMode())
      result.addDefaultKeypress('s', primaryModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::saveProjectAs:
    result.setInfo(TR("command.save_project_as"), TR("command.save_project_as.desp"),
                   TR("menu.file"), 0);
    if (!isPluginMode())
      result.addDefaultKeypress('s', primaryModifier | juce::ModifierKeys::shiftModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::exportAudio:
    result.setInfo(TR("command.export_audio"), TR("command.export_audio.desp"), TR("menu.file"), 0);
    result.addDefaultKeypress('e', primaryModifier);
    result.setActive(project != nullptr &&
                     project->getAudioData().waveform.getNumSamples() > 0);
    break;

  case CommandIDs::exportMidi:
    result.setInfo(TR("command.export_midi"), TR("command.export_midi.desp"), TR("menu.file"), 0);
    result.setActive(project != nullptr && !project->getNotes().empty());
    break;

  case CommandIDs::quit:
    result.setInfo(TR("command.quit"), TR("command.quit.desp"), TR("menu.file"), 0);
    result.addDefaultKeypress('q', primaryModifier);
    result.setActive(!isPluginMode());
    break;

  // Edit commands
  case CommandIDs::undo:
    result.setInfo(TR("command.undo"), TR("command.undo.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('z', primaryModifier);
    result.setActive(isPluginMode() ||
                     (undoManager != nullptr && undoManager->canUndo()));
    break;

  case CommandIDs::redo:
    result.setInfo(TR("command.redo"), TR("command.redo.desp"), TR("menu.edit"), 0);
#if JUCE_MAC
    result.addDefaultKeypress('z', primaryModifier | juce::ModifierKeys::shiftModifier);
#else
    result.addDefaultKeypress('y', primaryModifier);
#endif
    result.setActive(isPluginMode() ||
                     (undoManager != nullptr && undoManager->canRedo()));
    break;

  case CommandIDs::selectAll:
    result.setInfo(TR("command.select_all"), TR("command.select_all.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('a', primaryModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::copyNotes:
    result.setInfo("Copy", "Copy the selected notes with their audio", TR("menu.edit"), 0);
    result.addDefaultKeypress('c', primaryModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::cutNotes:
    result.setInfo("Cut", "Copy the selected notes, then delete them", TR("menu.edit"), 0);
    result.addDefaultKeypress('x', primaryModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::pasteNotes:
    result.setInfo("Paste", "Paste notes at the cursor, or over the selected notes", TR("menu.edit"), 0);
    result.addDefaultKeypress('v', primaryModifier);
    result.setActive(project != nullptr);
    break;

  // View commands
  case CommandIDs::showSettings:
    result.setInfo(TR("command.settings"), TR("command.settings.desp"), TR("menu.view"), 0);
    result.addDefaultKeypress(',', primaryModifier);
    break;

  case CommandIDs::showAbout:
    result.setInfo(TR("command.about"), TR("command.about.desp"), TR("menu.view"), 0);
    break;

  case CommandIDs::showDeltaPitch:
    result.setInfo(TR("command.show_delta_pitch"), TR("command.show_delta_pitch.desp"), TR("menu.view"), 0);
    result.addDefaultKeypress('d', primaryModifier | juce::ModifierKeys::shiftModifier);
    result.setTicked(settingsManager->getShowDeltaPitch());
    break;

  case CommandIDs::showBasePitch:
    result.setInfo(TR("command.show_base_pitch"), TR("command.show_base_pitch.desp"), TR("menu.view"), 0);
    result.addDefaultKeypress('b', primaryModifier | juce::ModifierKeys::shiftModifier);
    result.setTicked(settingsManager->getShowBasePitch());
    break;

  // Transport commands
  case CommandIDs::playPause:
    result.setInfo(TR("command.play_pause"), TR("command.play_pause.desp"), TR("category.transport"), 0);
    // In plugin mode space is normally left to the host. JUCE's Windows peer
    // forwards unhandled keys to the host window, but the Linux X11 peer does
    // not, so a focused editor would swallow space. Bind it on Linux; the
    // setActive() guard below keeps it inert without ARA transport control.
   #if JUCE_LINUX || JUCE_BSD
    result.addDefaultKeypress(juce::KeyPress::spaceKey, juce::ModifierKeys::noModifiers);
   #else
    if (!isPluginMode())
      result.addDefaultKeypress(juce::KeyPress::spaceKey, juce::ModifierKeys::noModifiers);
   #endif
    // Non-ARA plugin mode has no host transport to drive.
    result.setActive(project != nullptr && hostTransportControlAvailable);
    break;

  case CommandIDs::stop:
    result.setInfo(TR("command.stop"), TR("command.stop.desp"), TR("category.transport"), 0);
    result.addDefaultKeypress(juce::KeyPress::escapeKey, juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && isPlaying &&
                     hostTransportControlAvailable);
    break;

  case CommandIDs::goToStart:
    result.setInfo(TR("command.go_to_start"), TR("command.go_to_start.desp"), TR("category.transport"), 0);
    result.addDefaultKeypress(juce::KeyPress::homeKey, juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::goToEnd:
    result.setInfo(TR("command.go_to_end"), TR("command.go_to_end.desp"), TR("category.transport"), 0);
    result.addDefaultKeypress(juce::KeyPress::endKey, juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr);
    break;

  // Edit mode commands
  case CommandIDs::activateMainTool:
    result.setInfo(TR("command.main_tool"), TR("command.main_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('1', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::Select);
    break;

  case CommandIDs::activateSplitTool:
    result.setInfo(TR("command.split_tool"), TR("command.split_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('2', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::Split);
    break;

  case CommandIDs::activatePitchDrawingTool:
    result.setInfo(TR("command.pitch_drawing_tool"), TR("command.pitch_drawing_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('3', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::PitchDrawing);
    break;

  case CommandIDs::activateTimingTool:
    result.setInfo(TR("command.timing_tool"), TR("command.timing_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('4', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::Timing);
    break;

  default:
    break;
  }
}

void MainComponent::setCoEditPreparing(bool preparing)
{
  if (preparing == coEditPreparing)
    return;
  coEditPreparing = preparing;
  pianoRoll.setEnabled(!preparing);
  parameterPanel.setEnabled(!preparing);
  toolbar.setStatusMessage(preparing ? TR("tracks.preparing_coedit") : juce::String{});
}

bool MainComponent::perform(const ApplicationCommandTarget::InvocationInfo &info)
{
  switch (info.commandID)
  {
  // File commands
  case CommandIDs::openFile:
    this->openFile();
    return true;

  case CommandIDs::saveProject:
    this->saveProject();
    return true;

  case CommandIDs::saveProjectAs:
    this->saveProject(true);
    return true;

  case CommandIDs::exportAudio:
    exportFile();
    return true;

  case CommandIDs::exportMidi:
    exportMidiFile();
    return true;

  case CommandIDs::quit:
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
    return true;

  // Edit commands
  case CommandIDs::undo:
    if (isPluginMode())
    {
      if (undoManager != nullptr && undoManager->canUndo())
        this->undo();
      return true; // Consume in plugin mode to avoid host-level undo conflicts
    }
    this->undo();
    return true;

  case CommandIDs::redo:
    if (isPluginMode())
    {
      if (undoManager != nullptr && undoManager->canRedo())
        this->redo();
      return true; // Consume in plugin mode to avoid host-level redo conflicts
    }
    this->redo();
    return true;

  case CommandIDs::selectAll:
    // Every note of the tracks being edited (several when more are open).
    pianoRoll.selectAllNotes();
    return true;

  case CommandIDs::copyNotes:
    pianoRoll.copySelectedNotes(false);
    return true;

  case CommandIDs::cutNotes:
    pianoRoll.copySelectedNotes(true);
    return true;

  case CommandIDs::pasteNotes:
    pianoRoll.pasteNotes();
    return true;

  // View commands
  case CommandIDs::showSettings:
    showSettings();
    return true;

  case CommandIDs::showAbout:
    showAboutPopup();
    return true;

  case CommandIDs::showDeltaPitch:
  {
    bool newState = !settingsManager->getShowDeltaPitch();
    pianoRoll.setShowDeltaPitch(newState);
    settingsManager->setShowDeltaPitch(newState);
    settingsManager->saveConfig();
    commandManager->commandStatusChanged();
    return true;
  }

  case CommandIDs::showBasePitch:
  {
    bool newState = !settingsManager->getShowBasePitch();
    pianoRoll.setShowBasePitch(newState);
    settingsManager->setShowBasePitch(newState);
    settingsManager->saveConfig();
    commandManager->commandStatusChanged();
    return true;
  }

  // Transport commands
  case CommandIDs::playPause:
    if (isPlaying)
      pause();
    else
      play();
    return true;

  case CommandIDs::stop:
    this->stop();
    return true;

  case CommandIDs::goToStart:
    if (auto *project = getProject())
      seek(std::max(0.0, project->getAudioData().timelineOffsetSeconds));
    return true;

  case CommandIDs::goToEnd:
    if (auto *project = getProject())
    {
      seek(project->getAudioData().getDuration());
    }
    return true;

  // Edit mode commands
  case CommandIDs::activateMainTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::Select);
    return true;

  case CommandIDs::activateSplitTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::Split);
    return true;

  case CommandIDs::activatePitchDrawingTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::PitchDrawing);
    return true;

  case CommandIDs::activateTimingTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::Timing);
    return true;

  default:
    return false;
  }
}

void MainComponent::restoreProjectPresentation()
{
  auto *project = getProject();
  if (project == nullptr)
    return;
  const int width = project->uiWidth;
  const int height = project->uiHeight;
  pianoRollView.setOverviewVisible(project->thumbnailVisible);
  if (width <= 0 || height <= 0)
    return;
  auto size = juce::Point<int>(width, height);
  if (auto *display = WindowSizing::getDisplayForComponent(this))
    size = WindowSizing::getClampedSize(width, height, *display,
                                       WindowSizing::Constraints());
  if (auto *editor = findParentComponentOfClass<juce::AudioProcessorEditor>())
    editor->setSize(size.x, size.y);
  else if (auto *window = findParentComponentOfClass<juce::DocumentWindow>())
    window->setContentComponentSize(size.x, size.y);
  else
    setSize(size.x, size.y);
}
