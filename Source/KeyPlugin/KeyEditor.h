#pragma once

#include "KeyProcessor.h"

#include <juce_gui_extra/juce_gui_extra.h>

/** The window: the key, its notes, two choices and one button. */
class KeyEditor final : public juce::AudioProcessorEditor,
                        public juce::FileDragAndDropTarget,
                        private juce::Timer
{
public:
    explicit KeyEditor(KeyProcessor&);
    ~KeyEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray&, int, int) override;
    void fileDragExit(const juce::StringArray&) override;
    void filesDropped(const juce::StringArray& files, int, int) override;

private:
    struct Look;
    struct Content;
    void timerCallback() override;

    std::unique_ptr<Look> look;
    std::unique_ptr<Content> content;
    juce::TooltipWindow tooltips{this, 600};
};
