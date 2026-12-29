#pragma once

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Utils/Loudness.h"
#include "../Utils/UI/Theme.h"
#include "Components/AppFont.h"
#include <cmath>
#include <functional>

/** The loudness of this track as it plays now: LUFS (a click shows RMS) and
    peak, in the corner of the editor. Only when asked for in the logo menu,
    and while there is something to hear. */
class LoudnessReadout final : public juce::Component, private juce::Timer
{
public:
    explicit LoudnessReadout(std::function<Project*()> projectToRead) : getProject(std::move(projectToRead))
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void setShown(bool shown)
    {
        if (shown)
        {
            setVisible(std::isfinite(now.peak));
            startTimer(250);
        }
        else
        {
            stopTimer();
            setVisible(false);
        }
    }

    static constexpr int width = 184, height = 26;

    void paint(juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour(APP_COLOR_SURFACE_ALT.withAlpha(0.88f));
        g.fillRoundedRectangle(area, area.getHeight() * 0.5f);
        const auto text = getLocalBounds().reduced(13, 0);
        write(g, text, showRms ? "RMS" : "LUFS", showRms ? now.rms : now.lufs, showRms ? 32 : 36);
        write(g, text.withTrimmedLeft(88), "Peak", now.peak, 34);
    }
    void mouseDown(const juce::MouseEvent&) override
    {
        showRms = !showRms;
        repaint();
    }

private:
    static void write(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& name, double db, int nameWidth)
    {
        g.setFont(AppFont::getFont(12.5f));
        g.setColour(APP_COLOR_TEXT_MUTED);
        g.drawText(name, area.removeFromLeft(nameWidth), juce::Justification::centredLeft);
        g.setColour(APP_COLOR_TEXT_PRIMARY);
        const auto minus = db <= -0.05 ? juce::String::charToString(0x2212) : juce::String();
        g.drawText(std::isfinite(db) ? minus + juce::String(std::abs(db), 1) : juce::String::charToString(0x2013),
                   area, juce::Justification::centredLeft);
    }
    void timerCallback() override
    {
        auto* project = getProject();
        const auto* wave = project != nullptr ? &project->getAudioData().waveform : nullptr;
        const int count = wave != nullptr && wave->getNumChannels() > 0 ? wave->getNumSamples() : 0;
        // 40 seconds of sound at a time: a few milliseconds.
        if (!meter.update(count > 0 ? wave->getReadPointer(0) : nullptr, count,
                          count > 0 ? project->getAudioData().sampleRate : 44100, 40))
            return;
        now = meter.measure({});
        setVisible(std::isfinite(now.peak));
        repaint();
    }

    std::function<Project*()> getProject;
    Loudness meter;
    Loudness::Result now;
    bool showRms = false;
};
