#include "RoundedCard.h"
#include "../../Utils/UI/Skin.h"

RoundedCard::RoundedCard()
{
    setOpaque(false);
}

void RoundedCard::paint(juce::Graphics& g)
{
    if (zone)
        Skin::paintZone(g, getLocalBounds());
}

void RoundedCard::resized()
{
    if (contentComponent != nullptr)
    {
        contentComponent->setBounds(getLocalBounds().reduced(padding));
    }
}

void RoundedCard::setContentComponent(juce::Component* content)
{
    if (contentComponent != nullptr)
        removeChildComponent(contentComponent);

    contentComponent = content;

    if (contentComponent != nullptr)
    {
        addAndMakeVisible(contentComponent);
        resized();
    }
}
