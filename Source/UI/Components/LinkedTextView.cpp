#include "LinkedTextView.h"

#include "AppFont.h"
#include "../../Utils/UI/Theme.h"

namespace
{
juce::String webTarget(juce::String token)
{
    // Release notes come from outside the app. Never open file paths,
    // custom protocols or Markdown labels as executable destinations.
    if (token.startsWithIgnoreCase("www.") || token.startsWithIgnoreCase("github.com/")
        || token.startsWithIgnoreCase("t.me/"))
        token = "https://" + token;

    if (!(token.startsWithIgnoreCase("https://") || token.startsWithIgnoreCase("http://")))
        return {};

    const auto host = token.fromFirstOccurrenceOf("://", false, false)
                           .upToFirstOccurrenceOf("/", false, false)
                           .upToFirstOccurrenceOf("?", false, false)
                           .upToFirstOccurrenceOf("#", false, false);
    if (host.isEmpty() || host.startsWithChar(':') || host.containsAnyOf("@\\"))
        return {};

    return token;
}

juce::String resourceName(const juce::String& address)
{
    if (address == StarsClique::project)
        return "GitHub";
    if (address == "https://developer.avid.com/aax")
        return "Avid AAX";

    const juce::URL url(address);
    const auto host = url.getDomain().toLowerCase();
    if (host == "t.me")
        return "Telegram";
    if (host == "github.com")
    {
        const auto path = juce::StringArray::fromTokens(url.getSubPath(), "/", "");
        if (path[2] == "releases")
            return "GitHub Releases";
        if (path[1].isNotEmpty())
            return path[1] + " on GitHub";
        return "GitHub";
    }
    return host;
}
} // namespace

class LinkedTextView::InlineLink final : public juce::HyperlinkButton
{
public:
    InlineLink(const juce::String& label, const juce::String& address, juce::Range<int> range)
        : juce::HyperlinkButton(label, juce::URL(address)), characters(range)
    {
        setWantsKeyboardFocus(true);
        setTooltip(address);
    }

    void layout(const juce::TextEditor& editor)
    {
        lines = editor.getTextBounds(characters);
        const auto bounds = lines.getBounds();
        lines.offsetAll(-bounds.getX(), -bounds.getY());
        setBounds(bounds);
    }

    bool hitTest(int x, int y) override { return lines.containsPoint(x, y); }

    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        // The editor paints the coloured caption, including wrapped lines.
        for (const auto& r : lines)
        {
            if (over || down)
            {
                g.setColour(StarsClique::linkColour.withAlpha(down ? 0.24f : 0.12f));
                g.fillRoundedRectangle(r.toFloat(), 3.0f);
            }
            if (hasKeyboardFocus(false))
            {
                g.setColour(StarsClique::linkColour);
                g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 3.0f, 1.0f);
            }
        }
    }

    void focusGained(FocusChangeType cause) override
    {
        juce::HyperlinkButton::focusGained(cause);
        if (cause != focusChangedByMouseClick)
            if (auto* view = findParentComponentOfClass<LinkedTextView>())
            {
                const auto visible = view->getViewArea();
                if (!visible.contains(getBounds()))
                    view->setViewPosition(0, juce::jmax(0, getY() - 8));
            }
    }

private:
    juce::Range<int> characters;
    juce::RectangleList<int> lines;
};

LinkedTextView::LinkedTextView(const juce::String& text, float fontHeight, juce::Colour background)
{
    setScrollBarsShown(true, false);
    document.setMultiLine(true);
    document.setReadOnly(true);
    document.setCaretVisible(false);
    document.setScrollbarsShown(false);
    document.setScrollToShowCursor(false);
    document.setColour(juce::TextEditor::backgroundColourId, background);
    document.setColour(juce::TextEditor::textColourId, APP_COLOR_TEXT_PRIMARY);
    for (auto id : {juce::TextEditor::outlineColourId, juce::TextEditor::focusedOutlineColourId,
                    juce::TextEditor::shadowColourId})
        document.setColour(id, juce::Colours::transparentBlack);

    document.setFont(AppFont::getFont(fontHeight));
    // Insert each caption in the editor itself so wrapping, selection and
    // hit testing all use the visible characters, not the hidden URL.
    const auto plain = text.replace("\r\n", "\n");
    auto cursor = plain.getCharPointer();
    auto pending = cursor;
    const juce::String separators(" \n\r\t<>[](){}\"'\x60");
    while (!cursor.isEmpty())
    {
        if (separators.containsChar(*cursor))
        {
            ++cursor;
            continue;
        }

        const auto start = cursor;
        while (!cursor.isEmpty() && !separators.containsChar(*cursor))
            ++cursor;
        const auto token = juce::String(start, cursor).trimCharactersAtEnd(".,;:!?");
        const auto address = webTarget(token);
        if (address.isEmpty())
            continue;

        const auto label = resourceName(address);
        if (label.isEmpty())
            continue;

        auto before = juce::String(pending, start);
        // Keep release-note prose while removing Markdown's visible brackets.
        if (before.endsWith("](") && *cursor == ')')
        {
            const int open = before.lastIndexOfChar('[');
            if (open >= 0)
                before = before.substring(0, open) + before.substring(open + 1).dropLastCharacters(2) + " (";
        }
        if (before.isNotEmpty())
            document.insertTextAtCaret(before);
        const int first = document.getCaretPosition();
        document.setColour(juce::TextEditor::textColourId, StarsClique::linkColour);
        document.insertTextAtCaret(label);
        document.setColour(juce::TextEditor::textColourId, APP_COLOR_TEXT_PRIMARY);
        auto* button = links.add(new InlineLink(label, address, {first, document.getCaretPosition()}));
        document.addAndMakeVisible(button);
        pending = start + token.length();
    }
    if (!pending.isEmpty())
        document.insertTextAtCaret(juce::String(pending));
    document.setCaretPosition(0);
    setViewedComponent(&document, false);
}

LinkedTextView::~LinkedTextView()
{
    setViewedComponent(nullptr, false);
}

void LinkedTextView::resized()
{
    juce::Viewport::resized();
    // Reserve the gutter up front so adding the scrollbar cannot rewrap
    // the last line underneath the hit areas.
    const auto width = juce::jmax(1, getWidth() - getScrollBarThickness());
    document.setSize(width, 1);
    document.setSize(width, juce::jmax(getHeight(), document.getTextHeight() + document.getBorder().getTopAndBottom() + 2));
    for (auto* button : links)
        button->layout(document);
}
