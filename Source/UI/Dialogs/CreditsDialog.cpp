#include "CreditsDialog.h"
#include "BinaryData.h"

#include "../Components/AppFont.h"
#include "../Components/LinkedTextView.h"
#include "../Components/DarkLookAndFeel.h"
#include "../../Utils/UI/Theme.h"

#if defined(JUCE_APPLICATION_VERSION_STRING)
#define PITCHNET_CREDITS_VERSION JUCE_APPLICATION_VERSION_STRING
#elif defined(JucePlugin_VersionString)
#define PITCHNET_CREDITS_VERSION JucePlugin_VersionString
#else
#define PITCHNET_CREDITS_VERSION "1.0.0"
#endif

namespace CreditsDialog
{
namespace
{
// From the repository: its authors (git history), README and
// THIRD_PARTY_NOTICES.txt.
juce::String creditsText()
{
    return juce::String("Stars Clique edition - PitchNet " PITCHNET_CREDITS_VERSION "\n"
                        "  Modified and extended by Goth Angel (Mikhail Mikhalchenko), Stars Clique\n"
                        "  Multitrack editing, recording, tuning tools and the Stars Clique skin.\n"
                        "  ") + StarsClique::telegram + juce::String::fromUTF8("   \xc2\xb7   ") + StarsClique::project + "\n\n"
        + juce::String::fromUTF8(
           "Original authors\n"
           "  PitchNet was created by Session Loops and contributors:\n"
           "  Jie Chen, \xe4\xb8\x80\xe6\x94\xaf\xe7\xb2\x89\xe7\xac\x94, KRKT, hrukalive, Steven Cooper,\n"
           "  hyperrealist, \xe6\x9a\x97\xe9\x9b\xa8\xe5\x86\xa5\n"
           "  github.com/SessionLoops/PitchNet\n"
           "  PitchNet is based on HachiTune by the HachiTune contributors\n"
           "  github.com/KCKT0112/HachiTune\n"
           "\n"
           "Models\n"
           "  PC-NSF-HiFiGAN vocoder and GAME note segmentation - Team OpenVPI\n"
           "  FCPE pitch detection - CN_ChiTu\n"
           "  RMVPE pitch detection - yxlllc\n"
           "\n"
           "Libraries\n"
           "  JUCE - Raw Material Software\n"
           "  ONNX Runtime - Microsoft\n"
           "  r8brain-free-src - Aleksey Vaneev\n"
           "  ARA SDK - Celemony Software GmbH and contributors\n"
           "  AAX SDK - Avid Technology\n"
           "\n"
           "License: GNU Affero General Public License v3 (AGPLv3).\n"
           "Full notices: THIRD_PARTY_NOTICES.txt.");
}

class Content final : public juce::Component, private juce::ComponentListener
{
public:
    explicit Content(juce::Component& owner)
    {
        owner.addComponentListener(this);
        title.setText("Credits", juce::dontSendNotification);
        title.setFont(AppFont::getFont(17.0f));
        title.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
        addAndMakeVisible(title);

        addAndMakeVisible(text);

        releases.setButtonText("GitHub Releases");
        releases.setName(releases.getButtonText());
        releases.setURL(juce::URL(juce::String(StarsClique::project) + "/releases"));
        releases.setFont(AppFont::getFont(13.0f), false, juce::Justification::centredLeft);
        releases.setColour(juce::HyperlinkButton::textColourId, StarsClique::linkColour);
        addAndMakeVisible(releases);

        close.setButtonText("Close");
        close.setLookAndFeel(&DarkLookAndFeel::getInstance());
        close.onClick = [this] { dismiss(); };
        addAndMakeVisible(close);
    }

    ~Content() override
    {
        if (auto* parent = getParentComponent())
            parent->removeComponentListener(this);
        close.setLookAndFeel(nullptr);
    }

    // JUCE does not own child components. The editor may close before the
    // asynchronous Close callback fires.
    void componentBeingDeleted(juce::Component&) override { delete this; }

    void componentMovedOrResized(juce::Component& owner, bool, bool wasResized) override
    {
        if (wasResized)
            centreInOwner(owner);
    }

    void centreInOwner(const juce::Component& owner)
    {
        const auto space = owner.getLocalBounds().reduced(12);
        setBounds(space.withSizeKeepingCentre(juce::jmin(520, space.getWidth()),
                                              juce::jmin(540, space.getHeight())));
    }

    void dismiss()
    {
        auto safe = juce::Component::SafePointer<Content>(this);
        juce::MessageManager::callAsync([safe] {
            delete safe.getComponent();
        });
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(APP_COLOR_SURFACE_RAISED);
        g.fillRoundedRectangle(getLocalBounds().toFloat(), 10.0f);
        g.setColour(APP_COLOR_BORDER_HIGHLIGHT.withAlpha(0.7f));
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 10.0f, 1.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced(18, 14);
        title.setBounds(area.removeFromTop(26));
        auto bottom = area.removeFromBottom(28);
        close.setBounds(bottom.removeFromRight(80));
        releases.setBounds(bottom.withTrimmedRight(8));
        area.removeFromBottom(8);
        text.setBounds(area);
    }

private:
    juce::Label title;
    LinkedTextView text{creditsText(), 13.0f};
    juce::HyperlinkButton releases;
    juce::TextButton close;
};

juce::Component::SafePointer<Content> active;
} // namespace

juce::String aboutText()
{
    return juce::String("Stars Clique edition - PitchNet " PITCHNET_CREDITS_VERSION "\n"
                        "Modified by Goth Angel (Mikhail Mikhalchenko), Stars Clique\n")
         + StarsClique::telegram + juce::String::fromUTF8("   \xc2\xb7   ") + StarsClique::project
         + "\n\nOriginal project and third-party notices\n"
         + juce::String::fromUTF8(BinaryData::THIRD_PARTY_NOTICES_txt,
                                  BinaryData::THIRD_PARTY_NOTICES_txtSize);
}

void dismissPopup()
{
    if (auto* content = active.getComponent())
        content->dismiss();
}

void showPopup(juce::Component* parent)
{
    if (parent == nullptr)
        return;
    dismissPopup();
    auto* content = new Content(*parent);
    parent->addAndMakeVisible(content);
    content->centreInOwner(*parent);
    content->toFront(true);
    active = content;
}
} // namespace CreditsDialog
