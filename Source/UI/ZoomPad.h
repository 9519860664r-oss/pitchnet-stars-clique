#pragma once

#include "../JuceHeader.h"
#include "../Utils/UI/Skin.h"
#include "../Utils/UI/Theme.h"
#include <cmath>
#include <functional>

/**
 * One square for the whole view, after the zoom box of FL Studio. Drag up or
 * down for the height of the notes, left or right for time, across for both;
 * a nearly straight drag leaves the other direction alone. Shift is finer.
 * The right button moves the view, a double-click shows everything and the
 * next one goes back. The shape inside is the zoom: wider and taller as the
 * notes are.
 */
class ZoomPad final : public juce::Component, public juce::SettableTooltipClient
{
public:
    ZoomPad() { setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor); }

    static constexpr int size = 40;

    std::function<void(float, float)> onZoom; // factors for time and pitch
    std::function<void(float, float)> onPan;  // pixels
    std::function<void()> onShowAll;

    /** The zoom now, 0 to 1 each way. Called on a timer: glides there. */
    void follow(juce::Point<float> zoom)
    {
        const float light = isMouseOverOrDragging() ? 1.0f : 0.0f;
        const auto step = (zoom - shown) * (isMouseButtonDown() ? 0.6f : 0.35f);
        const float lightStep = (light - lit) * 0.35f;
        if (std::abs(step.x) + std::abs(step.y) + std::abs(lightStep) < 0.001f)
            return;
        shown += step;
        lit += lightStep;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour(APP_COLOR_SURFACE_ALT.withAlpha(0.88f));
        g.fillRoundedRectangle(area, 11.0f);
        g.setColour(juce::Colours::white.withAlpha(0.03f + 0.07f * lit));
        g.fillRoundedRectangle(area, 11.0f);
        const auto length = [](float zoom) { return juce::jmap(juce::jlimit(0.0f, 1.0f, zoom), 4.0f, size - 12.0f); };
        const auto shape = juce::Rectangle<float>(length(shown.x), length(shown.y)).withCentre(area.getCentre());
        g.setColour(Skin::blue.withAlpha(0.80f + 0.20f * lit));
        g.fillRoundedRectangle(shape, juce::jmin(5.0f, shape.getWidth() * 0.5f, shape.getHeight() * 0.5f));
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        last = e.position;
        travel = {};
        e.source.enableUnboundedMouseMovement(true); // the edge of the screen is no limit
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        const auto move = e.position - last;
        last = e.position;
        if (!e.mods.isLeftButtonDown())
        {
            if (onPan)
                onPan(move.x, move.y);
            return;
        }
        const auto factors = zoomFor(move, travel, e.mods.isShiftDown());
        if (onZoom && (factors.x != 1.0f || factors.y != 1.0f))
            onZoom(factors.x, factors.y);
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        if (onShowAll && e.mods.isLeftButtonDown())
            onShowAll();
    }
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        const float factor = 1.0f + wheel.deltaY * 0.3f;
        if (onZoom)
            onZoom(factor, factor);
    }

    /** `travel` is the recent way of the mouse, kept between moves. */
    static juce::Point<float> zoomFor(juce::Point<float> move, juce::Point<float>& travel, bool fine)
    {
        travel = travel * 0.8f + juce::Point<float>(std::abs(move.x), std::abs(move.y));
        const float sum = travel.x + travel.y;
        if (sum <= 0.0f)
            return {1.0f, 1.0f};
        const auto share = [sum](float along) { return juce::jlimit(0.0f, 1.0f, (along / sum - 0.25f) / 0.2f); };
        const float speed = fine ? 0.003f : 0.012f;
        return {std::exp(move.x * speed * share(travel.x)), std::exp(-move.y * speed * share(travel.y))};
    }

private:
    juce::Point<float> shown{0.5f, 0.5f}, last, travel;
    float lit = 0.0f;
};
