#pragma once

#include "MacroDialog.h"
#include "../Components/AppFont.h"
#include "../../Utils/Loudness.h"
#include "../../Utils/NoteMacros.h"
#include "../../Utils/UI/Theme.h"
#include <cmath>

/**
 * The Leveling control: every note as a dash at its loudness, between two
 * lines. The upper line presses loud notes down, the lower one lifts quiet
 * notes up; where the lines meet, all notes are equally loud. A line pushed
 * past the other takes it along. A double-click puts both back.
 *
 * Values: "ceiling" and "floor", in dB.
 */
class LevelRange final : public MacroDialog::CustomRow
{
public:
    LevelRange(std::vector<float> levelsDb, std::vector<int> lengthsFrames, Loudness meterToUse)
        : levels(std::move(levelsDb)), lengths(std::move(lengthsFrames)), meter(std::move(meterToUse))
    {
        const auto range = NoteMacros::levelRange(levels, lengths);
        quietest = range.first;
        loudest = range.second;
        const float spare = std::max(1.5f, (12.0f - (loudest - quietest)) * 0.5f);
        bottomDb = quietest - spare;
        topDb = loudest + spare;
        line[0] = loudest;
        line[1] = quietest;
        recalculate();
    }

    int idealHeight() const override { return 252; }
    void read(MacroDialog::Values& values) const override
    {
        values["ceiling"] = line[0];
        values["floor"] = line[1];
    }
    void set(const juce::String& id, double db) override
    {
        if (id == "ceiling" || id == "floor")
            move(id == "ceiling" ? 0 : 1, static_cast<float>(db), false);
    }

    void paint(juce::Graphics& g) override
    {
        const auto area = plot().toFloat();
        g.setColour(juce::Colours::black.withAlpha(0.28f));
        g.fillRoundedRectangle(area, 8.0f);
        {
            juce::Graphics::ScopedSaveState state(g);
            juce::Path clip;
            clip.addRoundedRectangle(area, 8.0f);
            g.reduceClipRegion(clip);
            g.setColour(colour(0).withAlpha(0.10f));
            g.fillRect(area.withBottom(yOf(line[0])));
            g.setColour(colour(1).withAlpha(0.10f));
            g.fillRect(area.withTop(yOf(line[1])));

            const auto notes = area.withTrimmedRight(kGrip + 12.0f).reduced(8.0f, 0.0f);
            const float step = notes.getWidth() / static_cast<float>(std::max<size_t>(1, levels.size()));
            const float width = juce::jlimit(1.5f, 18.0f, step * 0.7f);
            for (size_t i = 0; i < levels.size(); ++i)
            {
                const float x = notes.getX() + (static_cast<float>(i) + 0.5f) * step - width * 0.5f;
                const float from = yOf(levels[i]), to = yOf(levels[i] + gains[i]);
                const bool moved = std::abs(gains[i]) > 0.05f;
                const auto tone = !moved ? APP_COLOR_TEXT_PRIMARY : colour(gains[i] < 0.0f ? 0 : 1);
                if (moved)
                {
                    g.setColour(tone.withAlpha(0.28f));
                    g.fillRect(x, std::min(from, to), width, std::abs(to - from));
                }
                g.setColour(tone);
                g.fillRoundedRectangle(x, to - 1.5f, width, 3.0f, 1.5f);
            }
        }
        g.setFont(AppFont::getFont(13.0f));
        for (int i = 0; i < 2; ++i)
        {
            const float y = yOf(line[i]);
            g.setColour(colour(i));
            // Each on its own side of the level, so both show where they meet.
            const float thick = held == i ? 3.0f : 2.0f;
            g.fillRect(area.getX(), i == 0 ? y - thick : y, area.getWidth(), thick);
            const auto grip = gripOf(i);
            g.fillRoundedRectangle(grip, 7.0f);
            g.setColour(juce::Colour(0xFF17101Fu));
            g.drawText(number(line[i], false), grip, juce::Justification::centred);
        }

        // What it did, then how loud everything is now.
        auto text = getLocalBounds().withTop(plot().getBottom() + 6);
        auto row = text.removeFromTop(24);
        g.setFont(AppFont::getFont(14.0f));
        for (int i = 0; i < 2; ++i)
        {
            const float most = i == 0 ? *std::min_element(gains.begin(), gains.end())
                                      : *std::max_element(gains.begin(), gains.end());
            const bool on = std::abs(most) > 0.05f;
            g.setColour(on ? colour(i) : APP_COLOR_TEXT_MUTED);
            g.drawText(juce::String(i == 0 ? "Loud " : "Quiet ") + (on ? "up to " + number(most, true) : juce::String("0")) + " dB",
                       row, i == 0 ? juce::Justification::centredLeft : juce::Justification::centredRight);
        }
        g.setColour(APP_COLOR_TEXT_PRIMARY);
        g.drawText("Peak " + number(static_cast<float>(now.peak), false) + " dB", text.removeFromTop(24),
                   juce::Justification::centredRight);
        for (int i = 0; i < 2; ++i)
        {
            g.setColour(showRms == (i == 1) ? APP_COLOR_TEXT_PRIMARY : APP_COLOR_TEXT_MUTED.withAlpha(0.7f));
            g.drawText(i == 0 ? "LUFS" : "RMS", unit(i), juce::Justification::centredLeft);
        }
        g.setColour(APP_COLOR_TEXT_PRIMARY);
        g.drawText(number(static_cast<float>(showRms ? now.rms : now.lufs), false),
                   unit(1).translated(unit(1).getWidth(), 0).withWidth(60), juce::Justification::centredLeft);
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        const bool clickable = unit(0).getUnion(unit(1)).contains(e.getPosition());
        setMouseCursor(clickable                                 ? juce::MouseCursor::PointingHandCursor
                       : plot().expanded(0, 4).contains(e.getPosition()) ? juce::MouseCursor::UpDownResizeCursor
                                                                 : juce::MouseCursor::NormalCursor);
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        held = -1;
        for (int i = 0; i < 2; ++i)
            if (unit(i).contains(e.getPosition()))
            {
                showRms = i == 1;
                repaint();
                return;
            }
        if (!plot().expanded(0, 4).contains(e.getPosition()))
            return;
        // The grips never overlap; elsewhere the nearer line is taken.
        const float y = e.position.y;
        held = gripOf(0).contains(e.position)   ? 0
               : gripOf(1).contains(e.position) ? 1
               : std::abs(y - yOf(line[0])) < std::abs(y - yOf(line[1])) ||
                       (line[0] == line[1] && y < yOf(line[0]))
                   ? 0
                   : 1;
        grabbedDb = line[held];
        repaint();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (held >= 0)
            move(held, grabbedDb + dbAt(e.position.y) - dbAt(e.mouseDownPosition.y), true);
    }
    void mouseUp(const juce::MouseEvent&) override
    {
        if (held < 0)
            return;
        held = -1;
        repaint();
        if (onChange) onChange(false);
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        if (!plot().contains(e.getPosition()))
            return;
        line[0] = loudest;
        line[1] = quietest;
        recalculate();
        if (onChange) onChange(false);
    }

private:
    static constexpr float kGrip = 46.0f, kGripHeight = 19.0f;

    static juce::Colour colour(int i) { return i == 0 ? Skin::red : Skin::blue; }
    static juce::String number(float db, bool plus)
    {
        if (!std::isfinite(db)) return juce::String::charToString(0x2013);
        const juce::String digits(std::abs(db), 1);
        return (db <= -0.05f ? juce::String::charToString(0x2212) : plus ? juce::String("+") : juce::String()) + digits;
    }
    juce::Rectangle<int> plot() const { return getLocalBounds().withHeight(196); }
    juce::Rectangle<int> unit(int i) const { return {i * 46, plot().getBottom() + 30, 46, 24}; }
    // Room above and below for a grip on the outer side of its line.
    float yOf(float db) const
    {
        const auto p = plot().toFloat().reduced(0.0f, kGripHeight);
        return juce::jmap(db, bottomDb, topDb, p.getBottom(), p.getY());
    }
    float dbAt(float y) const
    {
        const auto p = plot().toFloat().reduced(0.0f, kGripHeight);
        return juce::jmap(y, p.getBottom(), p.getY(), bottomDb, topDb);
    }
    juce::Rectangle<float> gripOf(int i) const
    {
        const float y = yOf(line[i]);
        return {static_cast<float>(plot().getRight()) - kGrip - 6.0f, i == 0 ? y - kGripHeight : y, kGrip, kGripHeight};
    }
    void move(int i, float db, bool dragging)
    {
        line[i] = juce::jlimit(quietest, loudest, db);
        // Past the other line: take it along.
        if (line[0] < line[1]) line[1 - i] = line[i];
        recalculate();
        if (onChange) onChange(dragging);
    }
    void recalculate()
    {
        gains = NoteMacros::rangeGains(levels, lengths, line[1], line[0]);
        now = meter.measure(gains);
        repaint();
    }

    std::vector<float> levels, gains;
    std::vector<int> lengths;
    Loudness meter;
    Loudness::Result now;
    float quietest = 0.0f, loudest = 0.0f, bottomDb = 0.0f, topDb = 1.0f;
    float line[2] = {0.0f, 0.0f}; // 0 the ceiling, 1 the floor
    float grabbedDb = 0.0f;
    int held = -1;
    bool showRms = false;
};
