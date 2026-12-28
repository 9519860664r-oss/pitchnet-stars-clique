#pragma once

#include "../../JuceHeader.h"

/** Credits: the people and projects PitchNet (Stars Clique ver) is built on. */
namespace CreditsDialog
{
juce::String aboutText();
void showPopup(juce::Component* parent);
void dismissPopup();
} // namespace CreditsDialog
