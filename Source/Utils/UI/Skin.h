#pragma once

#include "../../JuceHeader.h"

/**
 * The look of PitchNet: dark violet over a soft glow, after PitchNet Key.
 * Panels of controls are a lighter tone than the window, the editor a darker
 * one, with even gaps between and no outlines. Colours of the interface are
 * written as neutral greys and orange; Skin::colour() turns the greys into
 * violets and the orange accent into lavender, and leaves other colours, such
 * as the notes' own, as they are.
 */
namespace Skin
{
/** Glass panels (fill, edge, top highlight): every alpha is
    scaled by this, so the glass can be made lighter or darker in one place. */
inline constexpr float glassLevel = 0.65f;
inline juce::Colour glass(float alpha) { return juce::Colours::white.withAlpha(alpha * glassLevel); }
/** The blue of a track's Edit switch, the zoom square and quiet notes; the
    red of a note out of tune, a little towards pink, for loud ones. */
inline const juce::Colour blue{0xFF67D4FFu}, red{0xFFFF3355u};
/** Soft glows around active controls, scaled the same way. */
inline constexpr float glowLevel = 0.5f;

/** The window's glowing backdrop, as seen by `component` (the
    same picture behind every panel). Drawn from a cached image, so it is
    cheap to repaint. */
void paintBackdrop(juce::Graphics& g, const juce::Component& component);
/** A panel of controls. */
inline constexpr float zoneRadius = 16.0f;
inline void paintZone(juce::Graphics& g, juce::Rectangle<int> area)
{
    g.setColour(juce::Colour(0xFFCDB4FFu).withAlpha(0.085f));
    g.fillRoundedRectangle(area.toFloat(), zoneRadius);
}

/** A colour written in neutral greys and orange, as it is shown. */
juce::Colour colour(juce::uint32 neutralArgb);
} // namespace Skin
