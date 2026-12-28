#include "../Source/UI/Components/LinkedTextView.h"
#include "../Source/UI/Dialogs/CreditsDialog.h"
#include "../Source/UI/SettingsComponent.h"
#include "BinaryData.h"
#include "TestAssert.h"

namespace
{
juce::TextEditor& document(LinkedTextView& view)
{
    auto* editor = dynamic_cast<juce::TextEditor*>(view.getViewedComponent());
    CHECK(editor != nullptr && editor->isReadOnly());
    return *editor;
}

// Hit-test the displayed glyphs rather than the button's bounding box. A caption
// can wrap across several lines, including lines outside the initial viewport.
void checkLink(LinkedTextView& view, const juce::String& label, const juce::String& target,
               const juce::String& prefix = {})
{
    auto& editor = document(view);
    const int match = editor.getText().indexOf(prefix + label);
    CHECK(match >= 0);
    const int start = match + prefix.length();
    const auto runs = editor.getTextBounds({start, start + label.length()});
    CHECK(!runs.isEmpty());
    for (const auto& run : runs)
    {
        view.setViewPosition(0, run.getCentreY() - view.getHeight() / 2);
        auto* hit = view.getComponentAt(view.getLocalPoint(&editor, run.getCentre()));
        auto* link = dynamic_cast<juce::HyperlinkButton*>(hit);
        if (link == nullptr)
            std::fprintf(stderr, "Missed '%s' at %s in %s (document %s)\n", label.toRawUTF8(),
                         run.toString().toRawUTF8(), view.getViewArea().toString().toRawUTF8(),
                         editor.getBounds().toString().toRawUTF8());
        CHECK(link != nullptr && link->isEnabled() && link->getWantsKeyboardFocus());
        CHECK(link->getName() == label);
        CHECK(link->getTooltip() == target);
        CHECK(link->getURL().toString(true) == target);
    }
}

void checkParsingAndResize()
{
    LinkedTextView view(juce::String::fromUTF8(
        "Links \xe2\x80\x94 notes\r\n(http://example.org/page), www.example.org.\r\n"
        "github.com/SessionLoops/PitchNet\r\n\r\n\r\n\r\n"
        "See [release](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases).\r\n"
        "t.me/GothAngelsss!"), 13.0f);
    view.setVisible(true);
    CHECK(document(view).getText().contains("See release (GitHub Releases)."));
    CHECK(document(view).getText().endsWith("Telegram!"));
    for (const int width : {104, 640})
    {
        view.setSize(width, 72);
        checkLink(view, "example.org", "http://example.org/page");
        checkLink(view, "www.example.org", "https://www.example.org");
        checkLink(view, "PitchNet on GitHub", "https://github.com/SessionLoops/PitchNet");
        const auto releases = "https://github.com/9519860664r-oss/pitchnet-stars-clique/releases";
        checkLink(view, "GitHub Releases", releases);
        checkLink(view, "Telegram", "https://t.me/GothAngelsss");
        CHECK(view.getViewPositionY() > 0);
    }

    LinkedTextView nonWeb("file:///tmp/file ftp://example.org/a mailto:test@example.org "
                          "javascript:alert(1) https://user@example.org", 13.0f);
    nonWeb.setSize(360, 120);
    for (auto* child : document(nonWeb).getChildren())
        CHECK(dynamic_cast<juce::HyperlinkButton*>(child) == nullptr);
}

void checkProjectLinks(LinkedTextView& view)
{
    const auto text = document(view).getText();
    CHECK(!text.contains("://") && !text.contains("github.com") && !text.contains("t.me/"));
    checkLink(view, "Telegram", "https://t.me/GothAngelsss");
    checkLink(view, "GitHub", "https://github.com/9519860664r-oss/pitchnet-stars-clique");
    checkLink(view, "PitchNet on GitHub", "https://github.com/SessionLoops/PitchNet");
}

void checkAboutNotices()
{
    const auto text = CreditsDialog::aboutText();
    CHECK(text.startsWith("Stars Clique"));
    CHECK(text.endsWith(juce::String::fromUTF8(BinaryData::THIRD_PARTY_NOTICES_txt,
                                               BinaryData::THIRD_PARTY_NOTICES_txtSize)));
    LinkedTextView view(text, 12.0f);
    view.setVisible(true);
    view.setSize(502, 311);
    checkProjectLinks(view);
    checkLink(view, "r8brain-free-src on GitHub", "https://github.com/avaneev/r8brain-free-src");
    checkLink(view, "GAME on GitHub", "https://github.com/openvpi/GAME");
    checkLink(view, "vocoders on GitHub", "https://github.com/openvpi/vocoders");
    checkLink(view, "FCPE on GitHub", "https://github.com/CNChTu/FCPE");
    checkLink(view, "RMVPE on GitHub", "https://github.com/yxlllc/RMVPE");
    // The previous sentence also mentions Avid AAX in plain text.
    checkLink(view, "Avid AAX", "https://developer.avid.com/aax", "See ");
    auto& editor = document(view);
    const int first = editor.getText().indexOf("Avid AAX SDK License Agreement");
    CHECK(first >= 0);
    const auto word = editor.getTextBounds({first, first + 4}).getBounds().getCentre();
    view.setViewPosition(0, word.y - view.getHeight() / 2);
    CHECK(dynamic_cast<juce::HyperlinkButton*>(view.getComponentAt(view.getLocalPoint(&editor, word))) == nullptr);
}

void checkSettings()
{
    SettingsComponent settings(nullptr);
    settings.setVisible(true);
    for (const int width : {520, 880})
    {
        settings.setSize(width, 500);
        bool found = false;
        for (auto* child : settings.getChildren())
            if (auto* link = dynamic_cast<juce::HyperlinkButton*>(child))
                if (link->getURL().toString(true) == "https://t.me/GothAngelsss")
                {
                    CHECK(settings.getComponentAt(link->getBounds().getCentre()) == link);
                    CHECK(link->isEnabled() && link->getWantsKeyboardFocus());
                    CHECK(link->getButtonText() == "Telegram");
                    CHECK(link->findColour(juce::HyperlinkButton::textColourId) == StarsClique::linkColour);
                    found = true;
                }
        CHECK(found);
    }
}

void checkCreditsPopup()
{
    juce::Component parent;
    parent.setSize(1600, 900);
    parent.setVisible(true);
    CreditsDialog::showPopup(&parent);
    auto* popup = parent.getChildComponent(0);
    CHECK(popup != nullptr);
    parent.setSize(960, 600);
    CHECK(popup->getBounds().getCentre() == parent.getLocalBounds().getCentre());
    LinkedTextView* view = nullptr;
    juce::HyperlinkButton* releases = nullptr;
    for (auto* child : popup->getChildren())
    {
        if (auto* text = dynamic_cast<LinkedTextView*>(child))
            view = text;
        if (auto* link = dynamic_cast<juce::HyperlinkButton*>(child))
            releases = link;
    }
    CHECK(view != nullptr);
    const auto text = document(*view).getText();
    const int author = text.indexOf("Goth Angel");
    CHECK(author >= 0 && text.substring(0, author).contains("Stars Clique"));
    CHECK(author < text.indexOf("Session Loops"));
    CHECK(author < text.indexOf("HachiTune"));
    checkProjectLinks(*view);
    checkLink(*view, "HachiTune on GitHub", "https://github.com/KCKT0112/HachiTune");

    CHECK(releases != nullptr && releases->isEnabled());
    CHECK(releases->getButtonText() == "GitHub Releases");
    CHECK(releases->findColour(juce::HyperlinkButton::textColourId) == StarsClique::linkColour);
    CHECK(popup->getComponentAt(releases->getBounds().getCentre()) == releases);
    CHECK(releases->getURL().toString(true) == "https://github.com/9519860664r-oss/pitchnet-stars-clique/releases");
    CreditsDialog::dismissPopup();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    CHECK(parent.getNumChildComponents() == 0);
    juce::Component::SafePointer<juce::Component> pending;
    {
        juce::Component temporary;
        temporary.setSize(960, 600);
        CreditsDialog::showPopup(&temporary);
        pending = temporary.getChildComponent(0);
        CHECK(pending != nullptr);
        CreditsDialog::dismissPopup();
    }
    CHECK(pending == nullptr);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    checkParsingAndResize();
    checkAboutNotices();
    checkSettings();
    checkCreditsPopup();
}
