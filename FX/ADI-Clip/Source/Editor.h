#pragma once
#include "DisplayHistory.h"
#include "Processor.h"
#include "../../../Shared/KnobReset.h"
class ClipChoicePopup;
class ClipChoice : public juce::ComboBox
{
  public:
    ClipChoice();
    ~ClipChoice() override;
    void showPopup() override;
    bool keyPressed(const juce::KeyPress &) override;
    bool editing() const;

  private:
    std::unique_ptr<ClipChoicePopup> popup;
};
class ClipSlider : public juce::Slider
{
  public:
    double coarsePerPixel = 1, finePerPixel = .01;
    bool wheelInProgress = false;
    bool pointerDragging = false;
    void mouseDown(const juce::MouseEvent &e) override
    {
        if (adi::isCommandResetClick(e))
        {
            pointerDragging = false;
            juce::Slider::mouseDown(e);
            return;
        }
        pointerDragging = true;
        juce::Slider::mouseDown(e);
        dragValue = getValue();
        lastPosition = e.position;
    }
    void mouseUp(const juce::MouseEvent &e) override
    {
        juce::Slider::mouseUp(e);
        pointerDragging = false;
    }
    void mouseDrag(const juce::MouseEvent &e) override
    {
        if (!isEnabled() || !pointerDragging)
            return;
        if (getSliderStyle() != RotaryHorizontalVerticalDrag)
        {
            juce::Slider::mouseDrag(e);
            return;
        }
        const auto delta = e.position - lastPosition;
        lastPosition = e.position;
        dragValue = juce::jlimit(getMinimum(), getMaximum(),
                                 dragValue + (delta.x - delta.y) *
                                                 ((e.mods.isShiftDown() || e.mods.isCtrlDown()) ? finePerPixel : coarsePerPixel));
        setValue(dragValue, juce::sendNotificationSync);
        if (getPeer() != nullptr)
            e.source.enableUnboundedMouseMovement(true, false);
    }
    void mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) override
    {
        juce::ScopedValueSetter<bool> inWheel(wheelInProgress, true);
        juce::Slider::mouseWheelMove(e, w);
    }

  private:
    double dragValue = 0;
    juce::Point<float> lastPosition;
};
class ClipLook : public juce::LookAndFeel_V4
{
  public:
    juce::Label *createSliderTextBox(juce::Slider &) override;
    void drawRotarySlider(juce::Graphics&, int, int, int, int, float, float, float, juce::Slider&) override;
    juce::Slider::SliderLayout getSliderLayout(juce::Slider&) override;
    void drawToggleButton(juce::Graphics&, juce::ToggleButton&, bool, bool) override;
    void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour&, bool, bool) override;
    void drawComboBox(juce::Graphics&, int, int, bool, int, int, int, int, juce::ComboBox&) override;
    void drawButtonText(juce::Graphics &g, juce::TextButton &b, bool over, bool down) override
    {
        if (b.getButtonText() != "+" && b.getButtonText() != "-")
        {
            juce::LookAndFeel_V4::drawButtonText(g, b, over, down);
            return;
        }
        g.setColour(
            b.findColour(juce::TextButton::textColourOffId).withMultipliedAlpha(b.isEnabled() ? 1.f : .35f));
        const float x = b.getWidth() * .5f, y = b.getHeight() * .5f;
        g.drawLine(x - 4, y, x + 4, y, 1.5f);
        if (b.getButtonText() == "+")
            g.drawLine(x, y - 4, x, y + 4, 1.5f);
    }
    juce::PopupMenu::Options getOptionsForComboBoxPopupMenu(juce::ComboBox &box, juce::Label &label) override
    {
        auto options = juce::LookAndFeel_V4::getOptionsForComboBoxPopupMenu(box, label);
        if (box.getProperties().getWithDefault("openAbove", false))
            options = options.withPreferredPopupDirection(juce::PopupMenu::Options::PopupDirection::upwards);
        return options;
    }
};
class ClipControl : public juce::Component
{
  public:
    ClipControl(ClipProcessor &, int);
    ~ClipControl() override;
    void paint(juce::Graphics &) override;
    void resized() override;
    void sync() { sync(processor.values()[index]); }
    void sync(float value);
    void finish();
    void compact(bool on)
    {
        small = on;
        resized();
    }

  private:
    friend class ClipCrossovers;
    ClipProcessor &processor;
    int index;
    ClipSlider slider;
    ClipChoice choice;
    juce::TextButton previousMode{"-"}, nextMode{"+"};
    juce::ToggleButton toggle;
    bool active = false, small = false;
    int companion = -1;
    int syncedChoiceId = 0;
    float previous = 0;
    double expires = 0;
    void begin();
    void changed(float);
    bool textEditing() const;
    bool inlineField() const
    {
        return small && index >= adiclip::bandInput && index < adiclip::bandMode && getHeight() < 60;
    }
};
class ClipCrossovers final : public juce::Component
{
  public:
    explicit ClipCrossovers(const std::array<std::unique_ptr<ClipControl>, adiclip::count>&);
    ~ClipCrossovers() override;
    void placeFields(juce::Rectangle<int> area);
    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override { finish(); }
    void visibilityChanged() override { if (!isVisible()) finish(); }
    void refresh();
  private:
    std::array<ClipControl*, 3> fields;
    std::array<double, 3> lastHz{};
    juce::Rectangle<int> stripArea;
    int activeHandle = -1, lastHandle = -1;
    float dragOffset = 0;
    float xFor(double hz) const;
    void finish();
};
class ClipEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
  public:
    explicit ClipEditor(ClipProcessor &);
    ~ClipEditor() override;
    void paint(juce::Graphics &) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress &) override;
    void mouseDown(const juce::MouseEvent &) override;

  private:
    ClipProcessor &processor;
    ClipLook look;
    adil::display::History waveform;
    std::vector<adil::DisplayFrame> waveformFrames;
    std::vector<adil::display::Column> waveformColumns;
    std::vector<adil::display::PeakLabel> waveformLabels;
    std::array<juce::Path,4> waveformPaths;
    unsigned lastTrace=0;
    double waveformTime=0,lastTick=0;
    bool waveformMoving=false;
    std::array<std::unique_ptr<ClipControl>, adiclip::count> controls;
    std::unique_ptr<ClipCrossovers> crossovers;
    float currentReduction = 0;
    std::array<float, 8> lastMeterValues{};
    int lastFactor = -1;
    int lastLatency = -1;
    bool lastExport = false;
    int lastScale = -1;
    std::vector<adil::display::Tick> ticks;
    juce::TextButton init{"Init"}, undo{"Undo"}, redo{"Redo"}, ab{"A / B"}, copy{"A > B"}, save{"Save"},
        load{"Load"}, settings{"Display"}, applyTarget{"Set ceiling"};
    std::unique_ptr<juce::TooltipWindow> tips;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> graph, master, bandArea;
    int meterTop = 78, meterRow = 28, footerTop = 664;
    bool four = false, initialising = true;
    void timerCallback() override;
    void choosePreset(bool writing);
    void displaySettings();
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ClipEditor)
};
