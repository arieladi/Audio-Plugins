#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "ScopeImages.h"
#include "ClassicState.h"
#include "CustomKnob.h"
#include "CustomSlider.h"
#include "MultiStateButton.h"
#include "TextElement.h"
#include "WaveDisplay.h"

class ClassicFace : public juce::Component
{
public:
    ClassicFace();
    void load(const ClassicValues&);
    ClassicValues collect();
    void present(const ClassicPicture&);

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void updateParameters();

    Smexoscope effect;

    juce::Image backgroundImage { juce::ImageCache::getFromMemory(ScopeImages::body_png, ScopeImages::body_pngSize) };
    juce::Image headsImage { juce::ImageCache::getFromMemory(ScopeImages::heads_png, ScopeImages::heads_pngSize) };
    juce::Image readoutImage { juce::ImageCache::getFromMemory(ScopeImages::readout_png, ScopeImages::readout_pngSize) };
    juce::Image knobImage { juce::ImageCache::getFromMemory(ScopeImages::blue_knob1_4_png, ScopeImages::blue_knob1_4_pngSize) };
    juce::Image retrigModeImage { juce::ImageCache::getFromMemory(ScopeImages::free_etc_png, ScopeImages::free_etc_pngSize) };
    juce::Image leftRightImage { juce::ImageCache::getFromMemory(ScopeImages::lefr_right_png, ScopeImages::lefr_right_pngSize) };
    juce::Image onOffImage { juce::ImageCache::getFromMemory(ScopeImages::off_on_png, ScopeImages::off_on_pngSize) };
    juce::Image sliderImage { juce::ImageCache::getFromMemory(ScopeImages::slider_new_png, ScopeImages::slider_new_pngSize) };

    CustomKnob timeKnob { knobImage, true, 0.75 };
    CustomKnob ampKnob { knobImage, true, 0.5 };
    CustomKnob intTrigSpeedKnob { knobImage, true, 0.5 };
    CustomKnob retrigThreshKnob { knobImage, true, 0.5 };

    CustomSlider retrigLevelSlider { sliderImage };

    MultiStateButton retriggerModeButton { retrigModeImage, true, 5 };
    MultiStateButton syncRedrawButton { onOffImage, true, 2 };
    MultiStateButton freezeButton { onOffImage, true, 2 };
    MultiStateButton dcKillButton { onOffImage, true, 2 };
    MultiStateButton channelSelectionButton { leftRightImage, true, 2 };

    TextElement timeText;
    TextElement ampText;
    TextElement speedText;
    TextElement threshText;

    WaveDisplay waveDisplay;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ClassicFace)
};
