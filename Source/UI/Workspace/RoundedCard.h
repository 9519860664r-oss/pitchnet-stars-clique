#pragma once

#include "../../JuceHeader.h"
#include "../../Utils/Constants.h"
#include "../../Utils/UI/Theme.h"

/**
 * Holds one component, as a panel or bare.
 * Used for piano roll, panels, and other content areas.
 */
class RoundedCard : public juce::Component
{
public:
    RoundedCard();
    ~RoundedCard() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void setContentComponent(juce::Component* content);
    juce::Component* getContentComponent() const { return contentComponent; }

    void setPadding(int p) { padding = p; resized(); }
    /** A panel of its own; otherwise it only holds its content. */
    void setZone() { zone = true; }

private:
    juce::Component* contentComponent = nullptr;
    int padding = 0;
    bool zone = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RoundedCard)
};
