#include "KeyEditor.h"

#include <BinaryData.h>

namespace
{
constexpr int kWidth = 440, kHeight = 552;
const juce::Colour kText(0xFFF4EEFF), kQuiet(0xFFA99BC4), kAccent(0xFFC084FC), kAmber(0xFFFFB454),
    kGround(0xFF0D0719);

// Embedded, so the window looks the same without Montserrat installed. Freed
// by JUCE's shutdown, never at DLL unload.
struct Faces final : juce::DeletedAtShutdown
{
    ~Faces() override { clearSingletonInstance(); }
    juce::Typeface::Ptr medium = juce::Typeface::createSystemTypefaceFor(
        BinaryData::MontserratMedium_ttf, BinaryData::MontserratMedium_ttfSize);
    JUCE_DECLARE_SINGLETON_INLINE(Faces, false)
};

juce::Font font(float height)
{
    return juce::Font(juce::FontOptions(Faces::getInstance()->medium).withHeight(height));
}

juce::String nameOf(KeyProcessor::Key key)
{
    const auto* mode = KeyModes::find(key.mode);
    return juce::String(KeyModes::noteNames[static_cast<size_t>(key.root)]) + " " + (mode != nullptr ? mode->name : "");
}

juce::String clockTime(double seconds)
{
    const int s = juce::jmax(0, juce::roundToInt(seconds));
    return juce::String(s / 60) + ":" + juce::String(s % 60).paddedLeft('0', 2);
}

juce::String signedCents(float cents)
{
    return (cents > 0.0f ? "+" : juce::String::fromUTF8("\xe2\x88\x92")) + juce::String(juce::roundToInt(std::abs(cents)));
}
} // namespace

struct KeyEditor::Look final : juce::LookAndFeel_V4
{
    Look()
    {
        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xFF1E1530));
        setColour(juce::PopupMenu::textColourId, kText);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, kAccent.withAlpha(0.28f));
        setColour(juce::PopupMenu::highlightedTextColourId, kText);
        setColour(juce::TooltipWindow::backgroundColourId, juce::Colour(0xFF1E1530));
        setColour(juce::TooltipWindow::textColourId, kText);
        setColour(juce::TooltipWindow::outlineColourId, juce::Colours::transparentBlack);
    }
    juce::Font getPopupMenuFont() override { return font(15.0f); }
    juce::Rectangle<int> getTooltipBounds(const juce::String& text, juce::Point<int> at, juce::Rectangle<int> area) override
    {
        const int w = juce::roundToInt(juce::GlyphArrangement::getStringWidth(font(13.0f), text)) + 24;
        return juce::Rectangle<int>(at.x - w / 2, at.y + 18, w, 28).constrainedWithin(area);
    }
    void drawTooltip(juce::Graphics& g, const juce::String& text, int w, int h) override
    {
        g.fillAll(findColour(juce::TooltipWindow::backgroundColourId));
        g.setFont(font(13.0f));
        g.setColour(kText);
        g.drawText(text, 0, 0, w, h, juce::Justification::centred);
    }
    void drawPopupMenuBackground(juce::Graphics& g, int, int) override { g.fillAll(findColour(juce::PopupMenu::backgroundColourId)); }
};

namespace
{
/** Text that can be clicked: the key itself, or one of the other keys. */
struct TextButton final : juce::Button
{
    TextButton() : juce::Button({}) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    float size = 14.0f;
    bool menu = false; // a small arrow after the text
    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        const auto f = font(size);
        g.setFont(f);
        g.setColour(menu ? (over ? kText : kText.withAlpha(0.94f)) : (over || down ? kText : kQuiet));
        auto area = getLocalBounds().toFloat();
        g.drawFittedText(getButtonText(), area.toNearestInt(), juce::Justification::centred, 1, 0.7f);
        if (!menu) return;
        const float half = juce::jmin(area.getWidth(), juce::GlyphArrangement::getStringWidth(f, getButtonText())) * 0.5f;
        const float x = juce::jmin(area.getRight() - 12.0f, area.getCentreX() + half + 14.0f), y = area.getCentreY() + 2.0f;
        juce::Path arrow;
        arrow.startNewSubPath(x - 5.0f, y - 2.5f);
        arrow.lineTo(x, y + 2.5f);
        arrow.lineTo(x + 5.0f, y - 2.5f);
        g.setColour(over ? kText : kQuiet);
        g.strokePath(arrow, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
};

struct AgainButton final : juce::Button
{
    AgainButton() : juce::Button("Listen again") { setTooltip("Listen again from scratch"); }
    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        const auto area = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(juce::Colours::white.withAlpha(down ? 0.18f : over ? 0.13f : 0.07f));
        g.fillEllipse(area);
        const auto c = area.getCentre();
        const float r = 7.0f, end = 5.1f;
        juce::Path arc;
        arc.addCentredArc(c.x, c.y, r, r, 0.0f, -0.35f, end, true);
        g.setColour(over ? kText : kQuiet);
        g.strokePath(arc, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const juce::Point<float> tip(c.x + r * std::sin(-0.35f), c.y - r * std::cos(-0.35f));
        juce::Path head;
        head.addTriangle(tip.x - 1.5f, tip.y - 4.2f, tip.x - 1.5f, tip.y + 4.2f, tip.x - 6.5f, tip.y + 0.6f);
        g.fillPath(head);
    }
};

/** A choice with its value on the right: "A4 tuning        450.4 Hz [on]". */
struct SwitchRow final : juce::ToggleButton
{
    explicit SwitchRow(const juce::String& text) : juce::ToggleButton(text) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    juce::String value;
    bool amber = false;
    float slide = -1.0f;
    void paintButton(juce::Graphics& g, bool over, bool) override
    {
        auto area = getLocalBounds().toFloat();
        const bool on = getToggleState() && isEnabled();
        slide = slide < 0.0f ? (on ? 1.0f : 0.0f) : slide + ((on ? 1.0f : 0.0f) - slide) * 0.45f;
        const auto pill = area.removeFromRight(38.0f).withSizeKeepingCentre(38.0f, 22.0f);
        g.setColour(juce::Colours::white.withAlpha(over ? 0.16f : 0.11f).interpolatedWith(kAccent, slide));
        g.fillRoundedRectangle(pill, 11.0f);
        g.setColour(juce::Colours::white.withAlpha(isEnabled() ? 1.0f : 0.35f));
        g.fillEllipse(pill.getX() + 3.0f + 16.0f * slide, pill.getY() + 3.0f, 16.0f, 16.0f);
        area.removeFromRight(14.0f);
        g.setFont(font(14.5f));
        g.setColour(isEnabled() ? kText : kQuiet.withAlpha(0.6f));
        g.drawText(getButtonText(), area, juce::Justification::centredLeft);
        g.setColour(amber ? kAmber : kQuiet.withAlpha(isEnabled() ? 1.0f : 0.6f));
        g.drawText(value, area, juce::Justification::centredRight);
    }
};

/** The track from left to right, a block for each key it is in. */
struct PartsBar final : juce::Component
{
    std::vector<KeyProcessor::Part> parts;
    size_t shown = 0;
    std::function<void(size_t)> onPick;
    PartsBar() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    juce::Rectangle<float> blockOf(size_t i) const
    {
        const double start = parts.front().seconds, end = parts.back().seconds + juce::jmax(1.0, parts.back().length);
        const auto at = [&](double s) { return static_cast<float>((s - start) / (end - start) * getWidth()); };
        const float left = at(parts[i].seconds), right = i + 1 < parts.size() ? at(parts[i + 1].seconds) : static_cast<float>(getWidth());
        return {left, 0.0f, juce::jmax(2.0f, right - left - (i + 1 < parts.size() ? 3.0f : 0.0f)), 26.0f};
    }
    void paint(juce::Graphics& g) override
    {
        float timesEnd = -8.0f;
        for (size_t i = 0; i < parts.size(); ++i)
        {
            const auto block = blockOf(i);
            const bool picked = i == shown;
            g.setColour(picked ? juce::Colour(0xFFD9B8FF) : juce::Colour(0xFF8E68D6).withAlpha(0.55f));
            g.fillRoundedRectangle(block, 7.0f);
            const auto* mode = KeyModes::find(parts[i].key.mode);
            const juce::String name = juce::String(KeyModes::noteNames[static_cast<size_t>(parts[i].key.root)]) +
                                      (mode != nullptr && mode->id == KeyModes::kMinor ? "m" : "");
            g.setFont(font(13.0f));
            g.setColour(picked ? juce::Colour(0xFF24103F) : juce::Colours::white);
            if (juce::GlyphArrangement::getStringWidth(font(13.0f), name) < block.getWidth() - 4.0f)
                g.drawText(name, block, juce::Justification::centred);
            // Times stay readable: one that would run into the last is left out.
            const auto time = clockTime(parts[i].seconds);
            const float width = juce::GlyphArrangement::getStringWidth(font(11.0f), time) + 2.0f;
            const float x = juce::jmin(block.getX(), static_cast<float>(getWidth()) - width);
            if (x < timesEnd + 6.0f) continue;
            g.setFont(font(11.0f));
            g.setColour(kQuiet);
            g.drawText(time, juce::Rectangle<float>(x, 27.0f, width, 14.0f), juce::Justification::centredLeft);
            timesEnd = x + width;
        }
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        for (size_t i = parts.size(); i-- > 0;)
            if (e.position.x >= blockOf(i).getX())
            {
                if (onPick) onPick(i);
                return;
            }
    }
};

struct SendButton final : juce::Button
{
    SendButton() : juce::Button("Send") {}
    bool done = false;
    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        const auto area = getLocalBounds().toFloat().reduced(down ? 1.5f : 0.0f);
        const float radius = area.getHeight() * 0.5f;
        if (isEnabled())
        {
            juce::ColourGradient fill(juce::Colour(0xFFCDA2FF).brighter(over ? 0.12f : 0.0f), area.getX(), area.getY(),
                                      juce::Colour(0xFF9479FF).brighter(over ? 0.12f : 0.0f), area.getRight(), area.getBottom(), false);
            g.setGradientFill(fill);
        }
        else g.setColour(done ? kAccent.withAlpha(0.20f) : juce::Colours::white.withAlpha(0.07f));
        g.fillRoundedRectangle(area, radius);
        g.setFont(font(16.0f));
        g.setColour(isEnabled() ? juce::Colour(0xFF1B0B33) : done ? kText : kQuiet);
        g.drawText(getButtonText(), area, juce::Justification::centred);
    }
};
} // namespace

struct KeyEditor::Content final : juce::Component
{
    explicit Content(KeyProcessor& p) : processor(p)
    {
        for (auto* c : std::initializer_list<juce::Component*>{&keyName, &again, &tuning, &notes, &several, &send, &others[0], &others[1]})
            addAndMakeVisible(c);
        addChildComponent(partsBar);
        partsBar.onPick = [this](size_t i) { partsBar.shown = i; refresh(); };
        keyName.menu = true;
        keyName.size = 50.0f;
        keyName.onClick = [this] { showKeys(); };
        again.onClick = [this] { processor.listenAgain(); processor.changedByHand(); refresh(); };
        tuning.setTooltip("Set PitchNet's A4 to the tuning of the beat");
        notes.setTooltip("Tune PitchNet's notes like the beat plays them");
        several.setTooltip("Give PitchNet every key of the track, each from where it begins");
        tuning.onClick = [this] { processor.sendTuning = tuning.getToggleState(); processor.changedByHand(); refresh(); };
        notes.onClick = [this] { processor.sendNotes = notes.getToggleState(); processor.changedByHand(); refresh(); };
        several.onClick = [this] { processor.severalKeys = several.getToggleState(); processor.changedByHand(); refresh(); };
        send.onClick = [this] { processor.send(); refresh(); };
        refresh();
    }

    void resized() override
    {
        again.setBounds(kWidth - 28 - 34, 20, 34, 34);
        keyName.setBounds(20, 88, kWidth - 40, 64);
        others[0].setBounds(60, 160, 156, 26);
        others[1].setBounds(224, 160, 156, 26);
        tuning.setBounds(28, 350, kWidth - 56, 32);
        notes.setBounds(28, 390, kWidth - 56, 32);
        several.setBounds(28, 430, kWidth - 56, 32);
        partsBar.setBounds(28, 156, kWidth - 56, 42);
        send.setBounds(28, 482, kWidth - 56, 46);
    }

    void refresh()
    {
        const auto v = processor.view();
        const auto pinned = processor.chosen();
        auto key = processor.key();
        partsBar.parts = processor.parts();
        const bool parted = partsBar.parts.size() > 1;
        partsBar.setVisible(parted);
        if (!parted) partsBar.shown = 0;
        else
        {
            partsBar.shown = juce::jmin(partsBar.shown, partsBar.parts.size() - 1);
            key = partsBar.parts[partsBar.shown].key;
        }
        const auto status = processor.linkStatus();
        juce::String title, line;
        if (key) title = nameOf(*key);
        else if (v.readingFile) title = "Listening";
        else if (v.fileFailed) { title = "Can't hear a key"; line = v.file; }
        else if (v.seconds > 0.0) { title = "Listening"; line = "A few more seconds"; }
        else { title = "Play the beat"; line = "or drop its file here"; }
        keyName.size = key ? 50.0f : 34.0f;
        keyName.setButtonText(title);
        keyName.setTooltip(key ? "Choose another key" : "Choose the key by hand");
        hint = line;

        // Other keys it could be, or the way back from a key chosen by hand.
        std::vector<std::pair<juce::String, std::optional<KeyProcessor::Key>>> offers;
        if (pinned && v.found) offers.push_back({"Heard " + nameOf(v.keys[0]), std::nullopt});
        else if (key && !parted)
            for (size_t i = 1; i < 3; ++i)
                if (v.probability[i] >= 0.08f) offers.push_back({"or " + nameOf(v.keys[i]), v.keys[i]});
        for (size_t i = 0; i < others.size(); ++i)
        {
            others[i].setVisible(i < offers.size());
            if (i >= offers.size()) continue;
            others[i].setButtonText(offers[i].first);
            others[i].onClick = [this, k = offers[i].second] { processor.choose(k); processor.changedByHand(); refresh(); };
        }
        if (offers.size() == 1) others[0].setBounds(120, 160, 200, 26);
        else others[0].setBounds(60, 160, 156, 26);

        inKey = key ? KeyModes::notes(key->root, key->mode) : 0;
        root = key ? key->root : -1;
        cents = v.cents;
        reference = v.referenceHz;
        int off = 0;
        float furthest = 0.0f;
        juce::StringArray named;
        for (size_t n = 0; n < 12; ++n)
        {
            if (cents[n] == 0.0f || (inKey >> n & 1) == 0) continue;
            ++off;
            furthest = juce::jmax(furthest, std::abs(cents[n]));
            named.add(juce::String(KeyModes::noteNames[n]) + " " + signedCents(cents[n]) + " ct");
        }

        tuning.setEnabled(v.found);
        tuning.setToggleState(processor.sendTuning, juce::dontSendNotification);
        tuning.value = v.found ? juce::String(v.referenceHz, 1) + " Hz" : juce::String();
        notes.setEnabled(v.found && off > 0 && !parted);
        notes.setToggleState(processor.sendNotes, juce::dontSendNotification);
        notes.value = !v.found || parted ? juce::String() : off == 0 ? "all in tune" : off <= 2 ? named.joinIntoString(",  ")
                      : juce::String(off) + " notes, up to " + juce::String(juce::roundToInt(furthest)) + " ct";
        notes.amber = off > 0;
        several.setEnabled(!pinned);
        several.setToggleState(processor.severalKeys, juce::dontSendNotification);
        several.value = pinned || !v.found ? juce::String()
                        : v.parts.empty()  ? "play the project"
                        : v.parts.size() == 1 ? "one key so far"
                                           : juce::String(static_cast<int>(v.parts.size()) - 1) + (v.parts.size() == 2 ? " change" : " changes");

        const bool sent = processor.justSent() && status.tracks > 0;
        send.done = sent && status.applied;
        send.setEnabled(key && status.tracks > 0 && !sent);
        send.setButtonText(status.tracks == 0 ? "PitchNet is not in this project"
                           : send.done        ? "PitchNet has this key"
                           : sent             ? "Sending"
                           : status.elsewhere ? "Send to PitchNet in another program"
                                              : "Send to PitchNet");
        const float wasGlow = glow;
        glow += (juce::jlimit(0.0f, 1.0f, std::sqrt(processor.level())) - glow) * 0.35f;
        // Draw only what is new: the window is open for hours, mostly still.
        juce::String now = title + hint + tuning.value + notes.value + several.value + send.getButtonText();
        for (const auto& offer : offers) now << offer.first;
        for (const auto& part : partsBar.parts) now << part.seconds << " " << part.length << " " << part.key.root << " " << part.key.mode << " ";
        for (const float c : cents) now << c << " ";
        now << static_cast<int>(inKey) << " " << root << " " << reference << " " << static_cast<int>(partsBar.shown);
        for (const juce::Button* b : {static_cast<juce::Button*>(&tuning), static_cast<juce::Button*>(&notes),
                                      static_cast<juce::Button*>(&several), static_cast<juce::Button*>(&send)})
            now << (b->isEnabled() ? "e" : "d") << (b->getToggleState() ? "1" : "0");
        if (now != drawn) { drawn = now; settling = 12; } // the switches slide for a while
        if (settling > 0 || std::abs(glow - wasGlow) > 0.002f)
        {
            settling = juce::jmax(0, settling - 1);
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        // The light behind the key follows the beat, so it is plain whether
        // the plug-in hears anything.
        const auto light = [&](float x, float y, float radius, juce::Colour colour) {
            juce::ColourGradient gradient(colour, x, y, colour.withAlpha(0.0f), x + radius, y, true);
            g.setGradientFill(gradient);
            g.fillRect(getLocalBounds());
        };
        g.fillAll(kGround);
        light(60.0f, 30.0f, 330.0f, juce::Colour(0x30A855F7));
        light(kWidth - 30.0f, 90.0f, 260.0f, juce::Colour(0x1AEC4899));
        light(kWidth * 0.5f, kHeight + 40.0f, 340.0f, juce::Colour(0x264F46E5));
        light(kWidth * 0.5f, 122.0f, 120.0f + 110.0f * glow, kAccent.withAlpha(0.05f + 0.22f * glow));

        g.setFont(font(17.0f));
        g.setColour(juce::Colour(0xFFCDA2FF));
        g.drawText("PitchNet Key", 28, 20, 200, 34, juce::Justification::centredLeft);
        if (hint.isNotEmpty())
        {
            g.setFont(font(14.0f));
            g.setColour(kQuiet);
            g.drawText(hint, 40, 160, kWidth - 80, 26, juce::Justification::centred);
        }
        paintKeyboard(g, {28.0f, 208.0f, kWidth - 56.0f, 122.0f});
    }

    void paintOverChildren(juce::Graphics& g) override
    {
        if (!dropping) return;
        g.fillAll(kGround.withAlpha(0.85f));
        g.setColour(kAccent);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(14.0f), 22.0f, 2.0f);
        g.setFont(font(22.0f));
        g.setColour(kText);
        g.drawText("Drop to find its key", getLocalBounds(), juce::Justification::centred);
    }

    /** One octave: lit notes belong to the key, amber ones are off pitch. */
    void paintKeyboard(juce::Graphics& g, juce::Rectangle<float> area)
    {
        static constexpr int whites[] = {0, 2, 4, 5, 7, 9, 11}, blacks[] = {1, 3, 6, 8, 10};
        static constexpr float blackAt[] = {1, 2, 4, 5, 6};
        const float w = area.getWidth() / 7.0f;
        const auto key = [&](int note, juce::Rectangle<float> r, bool black) {
            const auto n = static_cast<size_t>(note);
            const bool lit = (inKey >> note & 1) != 0, isRoot = note == root;
            const auto body = isRoot ? juce::Colour(0xFFD9B8FF) : lit ? juce::Colour(0xFF8E68D6) : juce::Colour(black ? 0xFF150D24 : 0xFF2A2140);
            if (black)
            {
                g.setColour(kGround); // the gap around a black key
                g.fillRoundedRectangle(r.expanded(2.5f, 2.5f).withTop(r.getY()), 8.0f);
            }
            g.setColour(body);
            g.fillRoundedRectangle(r, 7.0f);
            const auto ink = isRoot ? juce::Colour(0xFF24103F) : lit ? juce::Colours::white : kQuiet.withAlpha(0.75f);
            auto text = r.reduced(1.0f, 7.0f);
            g.setFont(font(black ? 11.5f : 13.5f));
            g.setColour(ink);
            g.drawText(KeyModes::noteNames[n], text.removeFromBottom(16.0f), juce::Justification::centred);
            if (cents[n] == 0.0f) return;
            // How far off, and the pitch it is really played at (octave 4).
            const double hz = reference * std::pow(2.0, (note - 9 + cents[n] / 100.0) / 12.0);
            const auto tag = text.removeFromBottom(black ? 30.0f : 32.0f).reduced(black ? 0.0f : 3.0f, 0.0f);
            g.setColour(kAmber);
            g.fillRoundedRectangle(tag, 6.0f);
            g.setColour(juce::Colour(0xFF2B1700));
            g.setFont(font(black ? 12.0f : 13.0f));
            g.drawText(signedCents(cents[n]), tag.withHeight(tag.getHeight() * 0.52f).translated(0.0f, 1.0f), juce::Justification::centred);
            g.setFont(font(black ? 9.5f : 10.5f));
            g.drawText(juce::String(hz, 1), tag.withTop(tag.getCentreY() - 1.0f), juce::Justification::centred);
        };
        for (int i = 0; i < 7; ++i)
            key(whites[i], {area.getX() + w * static_cast<float>(i) + 1.5f, area.getY(), w - 3.0f, area.getHeight()}, false);
        for (int i = 0; i < 5; ++i)
            key(blacks[i], {area.getX() + w * blackAt[i] - 17.0f, area.getY(), 34.0f, area.getHeight() * 0.53f}, true);
    }

    void showKeys()
    {
        const auto v = processor.view();
        const auto pinned = processor.chosen(), now = processor.key();
        juce::PopupMenu menu;
        menu.addItem(1, "Detect automatically", true, !pinned);
        menu.addSeparator();
        for (int r = 0; r < 12; ++r)
        {
            juce::PopupMenu modes;
            for (const auto& mode : KeyModes::all)
                modes.addItem(100 + r * 20 + mode.id, mode.name, true, now && *now == KeyProcessor::Key{r, mode.id});
            menu.addSubMenu(KeyModes::noteNames[static_cast<size_t>(r)], modes, true, nullptr, now && now->root == r);
        }
        menu.setLookAndFeel(&getLookAndFeel());
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(keyName).withMinimumWidth(220),
                           [safe = juce::Component::SafePointer<Content>(this)](int id) {
                               if (safe == nullptr || id == 0) return;
                               if (id == 1) safe->processor.choose(std::nullopt);
                               else safe->processor.choose(KeyProcessor::Key{(id - 100) / 20, (id - 100) % 20});
                               safe->processor.changedByHand();
                               safe->refresh();
                           });
    }

    KeyProcessor& processor;
    TextButton keyName;
    AgainButton again;
    std::array<TextButton, 2> others;
    SwitchRow tuning{"Send A4 tuning"}, notes{"Send off-pitch notes"}, several{"Several keys"};
    PartsBar partsBar;
    SendButton send;
    juce::String hint;
    std::uint16_t inKey = 0;
    int root = -1;
    std::array<float, 12> cents{};
    double reference = 440.0;
    float glow = 0.0f;
    juce::String drawn; // what the window shows
    int settling = 0;   // more frames to draw after a change
    bool dropping = false;
};

KeyEditor::KeyEditor(KeyProcessor& p)
    : AudioProcessorEditor(p), look(std::make_unique<Look>())
{
    setLookAndFeel(look.get());
    content = std::make_unique<Content>(p);
    addAndMakeVisible(*content);
    content->setBounds(0, 0, kWidth, kHeight);
    setResizable(true, false);
    setResizeLimits(kWidth * 3 / 4, kHeight * 3 / 4, kWidth * 2, kHeight * 2);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(kWidth) / kHeight);
    setSize(kWidth, kHeight);
    startTimerHz(20);
}

KeyEditor::~KeyEditor()
{
    stopTimer();
    content.reset();
    setLookAndFeel(nullptr);
}

void KeyEditor::timerCallback() { content->refresh(); }
void KeyEditor::paint(juce::Graphics& g) { g.fillAll(kGround); }

void KeyEditor::resized()
{
    if (content != nullptr)
        content->setTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / kWidth));
}

bool KeyEditor::isInterestedInFileDrag(const juce::StringArray& files)
{
    return files.size() == 1 && juce::File(files[0]).hasFileExtension("wav;mp3;flac;ogg;aif;aiff;wma");
}
void KeyEditor::fileDragEnter(const juce::StringArray&, int, int) { content->dropping = true; content->repaint(); }
void KeyEditor::fileDragExit(const juce::StringArray&) { content->dropping = false; content->repaint(); }
void KeyEditor::filesDropped(const juce::StringArray& files, int, int)
{
    content->dropping = false;
    static_cast<KeyProcessor&>(processor).analyseFile(juce::File(files[0]));
    static_cast<KeyProcessor&>(processor).changedByHand();
    content->refresh();
}
