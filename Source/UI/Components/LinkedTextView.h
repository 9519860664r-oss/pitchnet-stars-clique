#pragma once

#include "../../JuceHeader.h"

namespace StarsClique
{
inline constexpr const char* telegram = "https://t.me/GothAngelsss";
inline constexpr const char* project = "https://github.com/9519860664r-oss/pitchnet-stars-clique";
inline const juce::Colour linkColour {0xff73c5ffu};
}

// A selectable document with keyboard-accessible links. The text and link
// targets scroll as a single component, including when a URL wraps.
class LinkedTextView final : public juce::Viewport
{
public:
    LinkedTextView(const juce::String& text, float fontHeight,
                   juce::Colour background = juce::Colours::transparentBlack);
    ~LinkedTextView() override;

    void resized() override;

private:
    class InlineLink;
    juce::TextEditor document;
    juce::OwnedArray<InlineLink> links;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LinkedTextView)
};
