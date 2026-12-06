#include "PluginEditor.h"
#include "PresetStore.h"
#include "PopupPlacement.h"
#include "Parameters.h"
#include "FractionalSlope.h"
#include "ResponsePlot.h"
#include "SpectrumRate.h"
#include "GraphInteraction.h"
#include "FrequencyText.h"
#include "NumericValueLabel.h"
#include "DisplayRange.h"
#include "GraphGrid.h"
#include "GraphResponsePaths.h"
#include "PianoScale.h"
#include "BandUi.h"
#include "RendererSelection.h"
#include "EditorStartupPolicy.h"
#include "OutputInteraction.h"
#include "UiTiming.h"
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

float adiq::boundedDisplayGain(float base, float target, float gainScale, float current)
{
    const float scaledBase = juce::jlimit(-30.0f, 30.0f, base * gainScale / 100.0f);
    const float scaledTarget = juce::jlimit(-30.0f, 30.0f, target * gainScale / 100.0f);
    if (!std::isfinite(current)) return scaledBase;
    return juce::jlimit(std::min(scaledBase, scaledTarget), std::max(scaledBase, scaledTarget), current);
}

namespace
{
const juce::Colour background { 0xff141518 }, panel { 0xff242529 }, ink { 0xffeceef2 };
const juce::Colour muted { 0xff9a9da6 }, accent { 0xffffa93a }, grid { 0xff3c3d43 };
const juce::Colour secondResponse { 0xff4fc3ea }, darkInk { 0xff16171a };
constexpr int bandCount = 24;
constexpr int curvePoints = 512;
constexpr int fftSize = 4096;
constexpr float pi = juce::MathConstants<float>::pi;

juce::Colour bandColour(int index)
{
    return juce::Colour::fromHSV(std::fmod(0.09f + static_cast<float>(index) * 0.618034f, 1.0f), 0.59f, 0.93f, 1.0f);
}

bool command(const juce::ModifierKeys& modifiers)
{
    return modifiers.isCtrlDown() || modifiers.isCommandDown();
}

bool hasGainControl(int shape)
{
    return shape == 0 || shape == 1 || shape == 3 || shape == 7 || shape == 8 || shape == 10;
}

std::optional<double> parseNumber(juce::String text)
{
    text = text.trim().toLowerCase();
    if (text.isEmpty() || text.length() > 128) return {};
    const bool multiplier = text.endsWithChar('x');
    if (multiplier || text.endsWithChar('%')) text = text.dropLastCharacters(1);
    else if (text.endsWith("db") || text.endsWith("ms")) text = text.dropLastCharacters(2);
    const auto number = adiq::frequency_text_detail::decimal(text);
    if (!number || (multiplier && *number <= 0.0)) return {};
    if (multiplier) return 20.0 * std::log10(*number);
    return number;
}

class Look final : public juce::LookAndFeel_V4
{
public:
    Look()
    {
        setColour(juce::TextButton::buttonColourId, panel.brighter(0.05f));
        setColour(juce::TextButton::buttonOnColourId, accent);
        setColour(juce::TextButton::textColourOffId, ink);
        setColour(juce::TextButton::textColourOnId, darkInk);
        setColour(juce::Slider::rotarySliderFillColourId, accent);
        setColour(juce::ComboBox::backgroundColourId, panel);
        setColour(juce::ComboBox::textColourId, ink);
        setColour(juce::ComboBox::outlineColourId, grid);
        setColour(juce::PopupMenu::backgroundColourId, panel);
        setColour(juce::PopupMenu::textColourId, ink);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha(0.22f));
        setColour(juce::Slider::textBoxTextColourId, ink);
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxHighlightColourId, accent.withAlpha(0.25f));
        setColour(juce::Label::textColourId, ink);
        setColour(juce::TextEditor::backgroundColourId, panel);
        setColour(juce::TextEditor::textColourId, ink);
    }

    juce::Font getTextButtonFont(juce::TextButton& button, int height) override
    {
        return button.getTitle().startsWith("Info ") ? juce::Font(juce::FontOptions(11.5f))
            : juce::LookAndFeel_V4::getTextButtonFont(button, height);
    }

    void drawButtonBackground(juce::Graphics& graphics, juce::Button& button,
                              const juce::Colour& colour, bool highlighted, bool pressed) override
    {
        if (!button.getTitle().startsWith("Info "))
        {
            const auto b = button.getLocalBounds().toFloat().reduced(0.5f);
            const bool left = !button.isConnectedOnLeft(), right = !button.isConnectedOnRight();
            const bool preset = button.getTitle() == "Preset browser";
            const float r = preset ? 6.0f : 0.5f * b.getHeight();
            juce::Path outline;
            outline.addRoundedRectangle(b.getX(), b.getY(), b.getWidth(), b.getHeight(), r, r,
                                        left, right, left, right);
            const bool listening = pressed && button.getButtonText() == "Listen";
            graphics.setColour((listening ? secondResponse : button.getToggleState() ? colour : background)
                .brighter(pressed ? 0.12f : highlighted ? 0.06f : 0.0f));
            graphics.fillPath(outline);
            graphics.setColour(button.getToggleState() ? accent : grid);
            graphics.strokePath(outline, juce::PathStrokeType(1.0f));
            if (preset) {
                const auto y = b.getCentreY();
                juce::Path arrow;
                arrow.startNewSubPath(b.getRight() - 18.0f, y - 2.0f);
                arrow.lineTo(b.getRight() - 14.5f, y + 1.5f);
                arrow.lineTo(b.getRight() - 11.0f, y - 2.0f);
                graphics.setColour(muted);
                graphics.strokePath(arrow, juce::PathStrokeType(1.4f));
            }
            return;
        }
        if (highlighted || pressed)
        {
            graphics.setColour(accent.withAlpha(pressed ? 0.18f : 0.08f));
            graphics.fillRoundedRectangle(button.getLocalBounds().toFloat(), 3.0f);
        }
    }

    void drawButtonText(juce::Graphics& graphics, juce::TextButton& button, bool highlighted, bool pressed) override
    {
        const auto title = button.getTitle();
        if (title != "Info power" && title != "Info solo" && title != "Info shape")
        {
            juce::LookAndFeel_V4::drawButtonText(graphics, button, highlighted, pressed);
            return;
        }
        const auto centre = button.getLocalBounds().toFloat().getCentre();
        const float radius = std::min(5.0f, static_cast<float>(button.getHeight()) * 0.3f);
        const bool engaged = button.getToggleState() || pressed;
        graphics.setColour(engaged ? (title == "Info solo" ? secondResponse : accent) : ink);
        juce::Path path;
        if (title == "Info power")
        {
            path.addCentredArc(centre.x, centre.y, radius, radius, 0, 0.6f, 2.0f * pi - 0.6f, true);
            graphics.strokePath(path, juce::PathStrokeType(1.2f));
            graphics.drawLine(centre.x, centre.y - radius - 1, centre.x, centre.y, 1.2f);
        }
        else if (title == "Info solo")
        {
            if (engaged)
            {
                graphics.fillRoundedRectangle(button.getLocalBounds().toFloat().reduced(1.0f), 3.0f);
                graphics.setColour(ink);
            }
            path.addCentredArc(centre.x, centre.y + 1, radius, radius, 0, -pi * 0.5f, pi * 0.5f, true);
            graphics.strokePath(path, juce::PathStrokeType(1.2f));
            graphics.fillRect(centre.x - radius - 1, centre.y, 2.0f, radius);
            graphics.fillRect(centre.x + radius - 1, centre.y, 2.0f, radius);
        }
        else
        {
            path = adiq::filterShapeIcon(static_cast<int>(button.getProperties().getWithDefault("filterShape", 0)),
                                         { centre.x - 7, centre.y - 5, 14, 10 });
            graphics.strokePath(path, juce::PathStrokeType(1.2f));
        }
    }

    void drawComboBox(juce::Graphics& graphics, int width, int height, bool pressed,
                      int, int, int, int, juce::ComboBox& box) override
    {
        const auto bounds = box.getLocalBounds().toFloat().reduced(0.5f);
        graphics.setColour(pressed ? panel.brighter(0.10f) : background);
        graphics.fillRoundedRectangle(bounds, 4.0f);
        graphics.setColour(box.hasKeyboardFocus(true) ? accent : grid);
        graphics.drawRoundedRectangle(bounds, 4.0f, 1.0f);
        const float y = bounds.getCentreY() - 2.0f;
        const float x = static_cast<float>(width) - 14.0f;
        juce::Path arrow;
        arrow.startNewSubPath(x, y);
        arrow.lineTo(x + 3.5f, y + 3.5f);
        arrow.lineTo(x + 7.0f, y);
        graphics.setColour(muted.withMultipliedAlpha(box.isEnabled() ? 1.0f : 0.45f));
        graphics.strokePath(arrow, juce::PathStrokeType(1.5f));
        if (box.getTitle() == "Band shape" && box.getSelectedId() > 0)
        {
            graphics.setColour(ink.withMultipliedAlpha(box.isEnabled() ? 1.0f : 0.4f));
            graphics.strokePath(adiq::filterShapeIcon(box.getSelectedId() - 1,
                { 7, static_cast<float>(height) * 0.5f - 5, 16, 10 }), juce::PathStrokeType(1.3f));
        }
    }

    void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override
    {
        juce::LookAndFeel_V4::positionComboBoxText(box, label);
        if (box.getTitle() == "Band shape") label.setBounds(label.getBounds().withTrimmedLeft(22));
    }

    void getIdealPopupMenuItemSize(const juce::String& text, bool separator, int height, int& width, int& resultHeight) override
    {
        juce::LookAndFeel_V4::getIdealPopupMenuItemSize(text, separator, height, width, resultHeight);
        if (!separator) width += 20; // Keep a check column separate from shape icons.
    }

    void drawPopupMenuItem(juce::Graphics& graphics, const juce::Rectangle<int>& area, bool separator,
                          bool enabled, bool highlighted, bool ticked, bool submenu, const juce::String& text,
                          const juce::String& shortcut, const juce::Drawable* icon, const juce::Colour* colour) override
    {
        if (icon == nullptr)
        {
            juce::LookAndFeel_V4::drawPopupMenuItem(graphics, area, separator, enabled, highlighted,
                                                  ticked, submenu, text, shortcut, icon, colour);
            return;
        }
        graphics.setColour(findColour(highlighted && enabled ? juce::PopupMenu::highlightedBackgroundColourId
                                                             : juce::PopupMenu::backgroundColourId));
        graphics.fillRect(area.withWidth(21));
        juce::LookAndFeel_V4::drawPopupMenuItem(graphics, area.withTrimmedLeft(20), separator, enabled, highlighted,
                                              false, submenu, text, shortcut, icon, colour);
        if (ticked)
        {
            graphics.setColour(accent.withMultipliedAlpha(enabled ? 1.0f : 0.5f));
            const auto tick = getTickShape(1.0f);
            graphics.fillPath(tick, tick.getTransformToScaleToFit(area.withWidth(20).reduced(4).toFloat(), true));
        }
    }

    juce::Label* createSliderTextBox(juce::Slider& slider) override
    {
        auto* label = new adiq::NumericValueLabel();
        label->setJustificationType(juce::Justification::centred);
        label->setColour(juce::Label::textColourId, slider.findColour(juce::Slider::textBoxTextColourId));
        label->setColour(juce::Label::backgroundColourId, slider.findColour(juce::Slider::textBoxBackgroundColourId));
        label->setColour(juce::Label::outlineColourId, slider.findColour(juce::Slider::textBoxOutlineColourId));
        label->setColour(juce::TextEditor::textColourId, ink);
        label->setColour(juce::TextEditor::backgroundColourId, panel);
        label->setColour(juce::TextEditor::highlightColourId, accent.withAlpha(0.25f));
        label->setColour(juce::TextEditor::outlineColourId, grid);
        return label;
    }

    void drawRotarySlider(juce::Graphics& graphics, int x, int y, int width, int height,
                          float position, float start, float end, juce::Slider& slider) override
    {
        const auto bounds = juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y),
                                                   static_cast<float>(width), static_cast<float>(height)).reduced(5.0f);
        const float radius = std::min({bounds.getWidth() * 0.5f, bounds.getHeight() * 0.5f,
                                      slider.getTitle() == "Output" ? 17.0f : 22.0f});
        if (radius < 4.0f) return;
        const auto centre = bounds.getCentre();
        const float ring = std::max(3.2f, radius * 0.13f);
        const auto face = juce::Rectangle<float>(2.0f * (radius - ring - 2.0f),
                                                  2.0f * (radius - ring - 2.0f)).withCentre(centre);
        juce::ColourGradient metal(juce::Colour(0xff55565e), face.getX() + 0.36f * face.getWidth(),
            face.getY() + 0.26f * face.getHeight(), juce::Colour(0xff191a1d), face.getRight(), face.getBottom(), true);
        metal.addColour(0.55, juce::Colour(0xff2d2e33));
        graphics.setGradientFill(metal);
        graphics.fillEllipse(face);
        juce::Path track, value;
        const auto angle = start + position * (end - start);
        const auto origin = slider.getMinimum() < 0 && slider.getMaximum() > 0
            ? start + static_cast<float>(slider.valueToProportionOfLength(0.0)) * (end - start) : start;
        track.addCentredArc(centre.x, centre.y, radius, radius, 0, start, end, true);
        value.addCentredArc(centre.x, centre.y, radius, radius, 0, std::min(origin, angle), std::max(origin, angle), true);
        const juce::PathStrokeType stroke(ring, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        graphics.setColour(darkInk.darker());
        graphics.strokePath(track, juce::PathStrokeType(ring + 1.5f));
        graphics.setColour(grid);
        graphics.strokePath(track, stroke);
        const auto ringColour = slider.isEnabled() ? slider.findColour(juce::Slider::rotarySliderFillColourId) : muted.darker();
        graphics.setColour(ringColour.withAlpha(0.12f));
        graphics.strokePath(value, juce::PathStrokeType(ring + 3.0f));
        graphics.setColour(ringColour);
        graphics.strokePath(value, stroke);
        graphics.drawLine(centre.x + std::sin(angle) * radius * 0.42f, centre.y - std::cos(angle) * radius * 0.42f,
                          centre.x + std::sin(angle) * radius * 0.72f, centre.y - std::cos(angle) * radius * 0.72f, 1.8f);
    }

    void drawLinearSlider(juce::Graphics& graphics, int x, int y, int width, int height, float sliderPos,
                          float minSliderPos, float maxSliderPos, juce::Slider::SliderStyle style,
                          juce::Slider& slider) override
    {
        if (style != juce::Slider::LinearHorizontal)
        {
            juce::LookAndFeel_V4::drawLinearSlider(graphics, x, y, width, height, sliderPos,
                                                   minSliderPos, maxSliderPos, style, slider);
            return;
        }
        const auto box = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(0.5f);
        graphics.setColour(background);
        graphics.fillRoundedRectangle(box, 3.0f);
        graphics.saveState();
        graphics.reduceClipRegion(box.withRight(juce::jlimit(box.getX(), box.getRight(), sliderPos)).toNearestInt());
        graphics.setColour(accent.withAlpha(slider.isEnabled() ? 0.34f : 0.12f));
        graphics.fillRoundedRectangle(box, 3.0f);
        graphics.restoreState();
        graphics.setColour(grid);
        graphics.drawRoundedRectangle(box, 3.0f, 1.0f);
    }
};

class ChoiceRow final : public juce::Component
{
public:
    ChoiceRow(const juce::String& title, const juce::StringArray& names)
    {
        setTitle(title);
        for (int i = 0; i < names.size(); ++i) {
            auto& button = *buttons.add(new juce::TextButton(names[i]));
            button.setTitle(title + ": " + names[i]);
            button.setTooltip(button.getTitle());
            button.setWantsKeyboardFocus(false);
            button.setMouseClickGrabsKeyboardFocus(false);
            button.setConnectedEdges((i > 0 ? juce::Button::ConnectedOnLeft : 0)
                | (i + 1 < names.size() ? juce::Button::ConnectedOnRight : 0));
            button.setRadioGroupId(1, juce::dontSendNotification);
            button.onClick = [this, i] { if (onChoose) onChoose(i); };
            addAndMakeVisible(button);
        }
    }
    void select(int index)
    {
        if (juce::isPositiveAndBelow(index, buttons.size()))
            buttons[index]->setToggleState(true, juce::dontSendNotification);
    }
    void resized() override
    {
        for (int i = 0; i < buttons.size(); ++i) {
            const int left = i * getWidth() / buttons.size();
            buttons[i]->setBounds(left, 0, (i + 1) * getWidth() / buttons.size() - left, getHeight());
        }
    }
    std::function<void(int)> onChoose;
private:
    juce::OwnedArray<juce::TextButton> buttons;
};

class Card final : public juce::Component
{
public:
    void paint(juce::Graphics& graphics) override
    {
        graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xff2b2c31), 0, 0,
            juce::Colour(0xff1c1d21), 0, static_cast<float>(getHeight()), false));
        graphics.fillRoundedRectangle(getLocalBounds().toFloat(), 10.0f);
        graphics.setColour(grid.brighter(0.15f));
        graphics.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 10.0f, 1.0f);
    }
};

class ValueSlider final : public juce::Slider, private juce::Timer
{
public:
    double resetValue = 0.0;
    bool dragging = false;
    double dragExtent = 220.0;
    bool outputBehavior = false;
    double dragPosition = 0.0, dragDistance = 0.0, appliedDistance = 0.0;
    double dragValue = 0.0;
    double lastWheelTime = 0.0;
    juce::int64 lastDragTime = 0;
    bool wheeling = false;
    adiq::OutputWheelAcceleration wheelAcceleration;
    adiq::OutputDragAcceleration dragAcceleration;
    std::function<void()> prepareInteraction;
    std::function<double()> wheelClock = [] { return juce::Time::getMillisecondCounterHiRes(); };
    juce::Point<float> previous;
    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (prepareInteraction) prepareInteraction();
        endWheelGesture();
        showTextBox();
    }
    void mouseDown(const juce::MouseEvent& event) override
    {
        if (prepareInteraction) prepareInteraction();
        endWheelGesture();
        if (command(event.mods)) { setValue(resetValue, juce::sendNotificationSync); return; }
        if (!event.mods.isLeftButtonDown()) return;
        previous = event.position;
        dragPosition = valueToProportionOfLength(getValue());
        dragValue = getValue();
        dragAcceleration.reset();
        lastDragTime = event.eventTime.toMilliseconds();
        dragDistance = appliedDistance = 0.0;
        dragging = true;
        if (onDragStart) onDragStart();
    }
    void mouseDrag(const juce::MouseEvent& event) override
    {
        if (!dragging) return;
        const auto distance = isHorizontal() ? event.position.x - previous.x : previous.y - event.position.y;
        if (distance == 0.0f) return;
        const auto extent = isHorizontal() ? static_cast<double>(std::max(1, getWidth())) : dragExtent;
        dragDistance += distance;
        const auto movement = dragDistance - appliedDistance;
        const auto timestamp = event.eventTime.toMilliseconds();
        const auto elapsed = std::max<juce::int64>(1, timestamp - lastDragTime);
        lastDragTime = timestamp;
        appliedDistance = dragDistance;
        previous = event.position;
        if (outputBehavior)
        {
            dragValue = juce::jlimit(getMinimum(), getMaximum(), dragValue
                + dragAcceleration.change(dragValue, distance, static_cast<double>(elapsed), event.mods.isShiftDown()));
            setValue(dragValue, juce::sendNotificationSync);
        }
        else
        {
            const auto amount = movement / extent * (event.mods.isShiftDown() ? 0.1 : 1.0);
            dragPosition = juce::jlimit(0.0, 1.0, dragPosition + amount);
            setValue(proportionOfLengthToValue(dragPosition), juce::sendNotificationSync);
        }
    }
    void mouseUp(const juce::MouseEvent&) override
    {
        if (!dragging) return;
        dragging = false;
        lastWheelTime = 0;
        if (onDragEnd) onDragEnd();
    }
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    {
        if (prepareInteraction) prepareInteraction();
        if (!isEnabled() || !isScrollWheelEnabled()) return;
        if (outputBehavior)
        {
            if (dragging) return;
            const auto timestamp = wheelClock();
            if (!std::isfinite(timestamp)) return;
            if (wheeling && (timestamp < lastWheelTime || timestamp - lastWheelTime > wheelIdleMilliseconds))
                endWheelGesture();
            const double elapsed = !wheeling || timestamp < lastWheelTime ? 500.0 : timestamp - lastWheelTime;
            const float detents = (wheel.deltaY != 0 ? wheel.deltaY : wheel.deltaX) * (512.0f / 120.0f) * (wheel.isReversed ? -1.0f : 1.0f);
            if (detents == 0.0f) return;
            if (!wheeling && !dragging)
            {
                wheeling = true;
                if (onDragStart) onDragStart();
            }
            lastWheelTime = timestamp;
            if (wheeling) startTimer(wheelIdleMilliseconds);
            setValue(getValue() + wheelAcceleration.change(getValue(), detents, elapsed, event.mods.isShiftDown()), juce::sendNotificationSync);
            return;
        }
        const auto amount = static_cast<double>(wheel.deltaY != 0 ? wheel.deltaY : wheel.deltaX) * 0.12 *
                            (event.mods.isShiftDown() ? 0.1 : 1.0) * (wheel.isReversed ? -1.0 : 1.0);
        setValue(proportionOfLengthToValue(juce::jlimit(0.0, 1.0, valueToProportionOfLength(getValue()) + amount)), juce::sendNotificationSync);
    }

    void focusLost(FocusChangeType cause) override
    {
        endWheelGesture();
        juce::Slider::focusLost(cause);
    }

    void endWheelGesture()
    {
        stopTimer();
        lastWheelTime = 0;
        if (!wheeling) return;
        wheeling = false;
        if (onDragEnd) onDragEnd();
    }

    void continueFieldWheelGesture(double timestamp)
    {
        if (wheeling && (timestamp < lastWheelTime || timestamp - lastWheelTime >= adiq::cardWheelIdleMilliseconds))
            endWheelGesture();
        if (!wheeling)
        {
            wheeling = true;
            if (onDragStart) onDragStart();
        }
        lastWheelTime = timestamp;
        startTimer(adiq::cardWheelIdleMilliseconds);
    }

private:
    static constexpr int wheelIdleMilliseconds = 650;
    void timerCallback() override { endWheelGesture(); }
};
}

struct ADIQAudioProcessorEditor::Impl final : private juce::Timer
{
    struct Numeric final : juce::Component
    {
        Impl& owner;
        juce::Label label;
        ValueSlider slider;
        juce::String base;
        bool band = true, relative = false, rangeControl = false;
        std::unique_ptr<ParameterHistory::Gesture> gesture;
        std::vector<std::pair<juce::RangedAudioParameter*, float>> initial;
        float anchor = 0.0f;

        Numeric(Impl& ui, juce::String title, juce::String identifier, bool isBand = true, bool isRange = false)
            : owner(ui), base(std::move(identifier)), band(isBand), rangeControl(isRange)
        {
            setTitle(title);
            label.setText(title.toUpperCase(), juce::dontSendNotification);
            label.setJustificationType(juce::Justification::centred);
            label.setFont(juce::FontOptions(10.5f));
            label.setColour(juce::Label::textColourId, muted);
            addAndMakeVisible(label);
            slider.setLookAndFeel(&owner.look);
            slider.setTitle(title);
            slider.setBufferedToImage(true);
            slider.setSliderStyle(juce::Slider::RotaryVerticalDrag);
            slider.setRotaryParameters(2.0f * pi - 138.0f * pi / 180.0f,
                                       2.0f * pi + 138.0f * pi / 180.0f, true);
            slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 100, 19);
            slider.setMouseDragSensitivity(220);
            slider.setScrollWheelEnabled(true);
            if (base == "total_output_gain")
            {
                slider.dragExtent = 1320.0;
                slider.outputBehavior = true;
            }
            slider.textFromValueFunction = [this](double value)
            {
                if (base == "freq" || base == "side_freq")
                    return adiq::frequencyText(value);
                if (base == "total_gain_scale" || base == "dynamic_rms_mix" || base == "dynamic_smooth" || base == "spectral_density")
                    return juce::String(value, 1) + "%";
                if (base.contains("gain") || base == "threshold" || base == "knee_width")
                    return juce::String(value, 2) + " dB";
                if (base == "attack" || base == "release" || base.contains("length") || base.contains("lookahead"))
                    return juce::String(value, 1) + " ms";
                return juce::String(value, base.contains("q") ? 3 : 1);
            };
            slider.valueFromTextFunction = [this](const juce::String& text)
            {
                if (base == "freq" || base == "side_freq")
                    return adiq::parseFrequencyText(text).value_or(slider.getValue());
                const auto number = parseNumber(text);
                if (!number) return slider.getValue();
                if (text.trim().endsWithChar('%') && base != "total_gain_scale" && base != "dynamic_rms_mix"
                    && base != "dynamic_smooth" && base != "spectral_density")
                    return slider.getNormalisableRange().convertFrom0to1(juce::jlimit(0.0, 1.0, *number / 100.0));
                return *number;
            };
            slider.onDragStart = [this] { begin(); };
            slider.onDragEnd = [this] { gesture.reset(); initial.clear(); if (band) owner.automaticRange.resetHistory(); };
            slider.prepareInteraction = [this] { if (endInvalidWheelGesture()) refresh(); };
            slider.onValueChange = [this]
            {
                if (owner.syncing) return;
                endInvalidWheelGesture();
                const bool transient = gesture == nullptr;
                if (transient) begin();
                const float value = static_cast<float>(slider.getValue());
                for (auto [parameter, before] : initial)
                {
                    const auto target = relative && anchor > 0.0f ? before * value / anchor : before + value - anchor;
                    gesture->setValue(*parameter, juce::jlimit(parameter->getNormalisableRange().start,
                        base == "freq" ? 30000.0f : parameter->getNormalisableRange().end, target));
                }
                if (rangeControl)
                    for (int index : owner.selected)
                        gesture->setValue(*owner.parameter("dynamic_on", index), std::abs(value) > 0.0001f ? 1.0f : 0.0f);
                if (band) owner.adjustDisplayRange(true);
                if (transient) { gesture.reset(); initial.clear(); if (band) owner.automaticRange.resetHistory(); }
                owner.updateInfoCard(); owner.nodeOverlay.repaint();
                owner.graph.repaint();
            };
            addAndMakeVisible(slider);
            relative = base == "freq" || base == "q" || base == "side_freq" || base == "side_q";
            refresh();
        }

        ~Numeric() override { slider.endWheelGesture(); slider.setLookAndFeel(nullptr); }

        bool endInvalidWheelGesture()
        {
            if (!slider.wheeling || gesture == nullptr || gesture->isValid()) return false;
            slider.endWheelGesture();
            return true;
        }

        void begin()
        {
            if (band) owner.automaticRange.resetHistory();
            initial.clear();
            std::vector<juce::RangedAudioParameter*> parameters;
            if (band)
            {
                for (int index : owner.selected)
                {
                    auto* parameter = owner.parameter(base, index);
                    parameters.push_back(parameter);
                    initial.emplace_back(parameter, owner.value(base, index));
                    if (rangeControl) parameters.push_back(owner.parameter("dynamic_on", index));
                }
            }
            else
            {
                auto* parameter = owner.parameter(base);
                parameters.push_back(parameter);
                initial.emplace_back(parameter, owner.value(base));
            }
            anchor = band ? owner.value(base, owner.active()) : owner.value(base);
            if (rangeControl) anchor -= owner.value("gain", owner.active());
            gesture = owner.processor.history.begin(label.getText(), parameters);
            if (slider.wheeling)
                owner.processor.history.setPendingGesture(*gesture, [this] { slider.endWheelGesture(); });
        }

        void refresh()
        {
            endInvalidWheelGesture();
            const auto* parameter = owner.parameter(base, band ? std::max(0, owner.active()) : -1);
            auto range = parameter->getNormalisableRange();
            if (base == "freq") range = zlp::getLogMidRange(10.0f, 30000.0f, 1000.0f, 0.0f);
            slider.resetValue = rangeControl ? 0.0 : parameter->convertFrom0to1(parameter->getDefaultValue());
            if (rangeControl) range = juce::NormalisableRange<float>(-30.0f, 30.0f, 0.01f);
            slider.setNormalisableRange(juce::NormalisableRange<double>(range.start, range.end,
                [range](double, double, double normalised) { return static_cast<double>(range.convertFrom0to1(static_cast<float>(normalised))); },
                [range](double, double, double physical) { return static_cast<double>(range.convertTo0to1(static_cast<float>(physical))); },
                [range](double, double, double physical) { return static_cast<double>(range.snapToLegalValue(static_cast<float>(physical))); }));
            slider.setEnabled(!band || owner.active() >= 0);
            if (gesture != nullptr) return;
            auto current = band ? owner.value(base, std::max(0, owner.active())) : owner.value(base);
            if (rangeControl) current -= owner.value("gain", std::max(0, owner.active()));
            slider.setValue(current, juce::dontSendNotification);
        }

        void resized() override
        {
            label.setBounds(0, 0, getWidth(), 16);
            slider.setBounds(getLocalBounds().withTrimmedTop(16));
        }
    };

    struct Graph final : juce::Component
    {
        Impl& owner;
        juce::Point<float> down, hover, dragOrigin, lastDragPosition;
        juce::Point<float> maximumDragDistance;
        int dragModifiers = 0;
        bool dragging = false, marquee = false, createCandidate = false, hasHover = false, zooming = false;
        bool altClick = false, rangeDragging = false, toggleSelectionOnClick = false, collapseSelectionOnClick = false;
        int downBand = -1;
        juce::int64 lastWheelTime = 0;
        std::set<int> beforeSelection;
        std::array<std::array<float, 4>, bandCount> dragStart {};
        std::unique_ptr<ParameterHistory::Gesture> gesture;
        juce::Rectangle<float> rectangle;
        float logStart = std::log(10.0f), logEnd = std::log(30000.0f);
        float startLog = logStart, endLog = logEnd;
        float gestureDisplayRange = 12.0f;
        std::array<std::array<float, curvePoints>, bandCount> curves {};
        std::array<std::array<float, curvePoints>, bandCount> rangeCurves {};
        std::array<std::array<double, 13>, bandCount> curveKeys {};
        std::array<bool, bandCount> curveValid {};
        std::array<float, curvePoints> total {};
        std::array<float, curvePoints> previousTotal {};
        std::array<float, curvePoints> secondTotal {}, previousSecondTotal {};
        juce::Path secondTotalPath;
        int responseBasis = 0; // 0: stereo, 1: L/R, 2: M/S, 3: mixed bases (individual bands).
        bool hasRoutedSpectral = false;
        std::array<adiq::GraphResponsePaths, bandCount> responsePaths;
        juce::Path totalPath;
        std::array<double, 4> curveGridKey {};
        bool curveGridValid = false;
        bool totalPathValid = false;
        struct FrequencyAxisTick
        {
            float horizontal = 0.0f;
            bool decade = false;
            juce::GlyphArrangement label;
        };
        std::vector<FrequencyAxisTick> frequencyAxis;
        std::array<float, 3> frequencyAxisKey {};
        std::array<juce::GlyphArrangement, 61> gainLabels;
        adiq::ResponsePlotGrid<curvePoints> curveGrid;
        bool pendingCurves = false;
        juce::uint64 timingSequence = 0;

        explicit Graph(Impl& ui) : owner(ui)
        {
            setName("EQ graph");
            setWantsKeyboardFocus(true);
            setMouseCursor(juce::MouseCursor::CrosshairCursor);
            for (auto& paths : responsePaths) paths.reserve(curvePoints);
            totalPath.preallocateSpace(curvePoints * 3);
            secondTotalPath.preallocateSpace(curvePoints * 3);
            frequencyAxis.reserve(48);
            const juce::Font labelFont(juce::FontOptions(11.0f));
            for (int decibels = -30; decibels <= 30; ++decibels)
                gainLabels[static_cast<size_t>(decibels + 30)].addFittedText(labelFont,
                    (decibels > 0 ? "+" : "") + juce::String(decibels),
                    0, 0, 28, 14, juce::Justification::centredRight, 1);
        }

        juce::Rectangle<float> plot() const { return getLocalBounds().toFloat().reduced(30.0f, 14.0f).withTrimmedBottom(26.0f); }
        juce::Rectangle<float> curveArea() const { return plot().withRight(static_cast<float>(getWidth()) - 8.0f); }
        float xFor(float frequency) const { return plot().getX() + (std::log(juce::jmax(1.0f, frequency)) - logStart) / (logEnd - logStart) * plot().getWidth(); }
        float frequencyFor(float position) const { return std::exp(logStart + (position - plot().getX()) / plot().getWidth() * (logEnd - logStart)); }
        float halfPlotHeight() const { return std::max(1.0f, std::floor(plot().getHeight() * 0.4f)); }
        float yFor(float gain) const { return plot().getY() + halfPlotHeight() - gain / owner.displayRange * halfPlotHeight(); }
        float gainFor(float position) const { return (plot().getY() + halfPlotHeight() - position) / halfPlotHeight() * owner.displayRange; }
        juce::Point<float> node(int index) const
        {
            const auto bandShape = static_cast<int>(owner.value("filter_type", index));
            return { xFor(owner.value("freq", index)), yFor(adiq::nodeDisplayGain(bandShape,
                owner.value("gain", index), owner.value("q", index), owner.effectiveSlope(index))) };
        }

        void trace(const char* phase, double detail = 0, const juce::Point<float>* cursorPosition = nullptr) const
        {
           #if ADI_Q_UI_TIMING
            if (!owner.timing.enabled()) return;
            const auto index = dragging && downBand >= 0 ? downBand : owner.active();
            const auto position = cursorPosition != nullptr ? *cursorPosition : index >= 0 ? node(index) : juce::Point<float>();
            owner.timing.mark(phase, owner.editor, timingSequence, index, position,
                index >= 0 ? owner.value("freq", index) : 0.0f,
                index >= 0 ? owner.value("gain", index) : 0.0f,
                index >= 0 ? owner.value("q", index) : 0.0f, detail);
           #else
            juce::ignoreUnused(phase, detail, cursorPosition);
           #endif
        }
        int hit(juce::Point<float> point) const
        {
            int closest = -1;
            float distance = 18.0f;
            for (int index = 0; index < bandCount; ++index)
                if (owner.value("filter_status", index) > 0.5f)
                    if (const auto current = point.getDistanceFrom(node(index)); current < distance)
                    { distance = current; closest = index; }
            return closest;
        }

        int rangeHit(juce::Point<float> point) const
        {
            for (int index = 0; index < bandCount; ++index)
                if (owner.value("filter_status", index) > 0.5f && owner.value("dynamic_on", index) > 0.5f)
                {
                    const juce::Point<float> handle { xFor(owner.value("freq", index)), yFor(owner.value("target_gain", index)) };
                    if (handle.getDistanceFrom(node(index)) > 10.0f && point.getDistanceFrom(handle) < 10.0f) return index;
                }
            return -1;
        }

        void updateCurves()
        {
            trace("curves_update_begin", pendingCurves ? 1 : 0);
            const juce::ScopeGuard timingGuard { [this] { trace("curves_update_end"); } };
            pendingCurves = false;
            total.fill(0.0f);
            secondTotal.fill(0.0f);
            std::array<std::array<float, curvePoints>, 5> routed {};
            bool hasLR = false, hasMS = false;
            hasRoutedSpectral = false;
            const auto sampleRate = juce::jmax(8000.0, owner.processor.getAtomicSampleRate());
            const auto drawLogEnd = logEnd + (curveArea().getRight() - plot().getRight())
                / std::max(1.0f, plot().getWidth()) * (logEnd - logStart);
            const std::array<double, 4> nextGridKey { sampleRate, logStart, logEnd, drawLogEnd };
            if (!curveGridValid || curveGridKey != nextGridKey)
            {
                curveGrid.updateDesign(logStart, logEnd, sampleRate, drawLogEnd);
                curveGridKey = nextGridKey;
                curveGridValid = true;
                curveValid.fill(false);
                totalPathValid = false;
            }
            const auto structure = static_cast<int>(owner.value("total_filter_structure"));
            for (int index = 0; index < bandCount; ++index)
            {
                auto& curve = curves[static_cast<size_t>(index)];
                if (owner.value("filter_status", index) < 0.5f) continue;
                const auto type = static_cast<int>(owner.value("filter_type", index));
                const auto slopeValue = owner.value("slope", index);
                const bool isSpectral = owner.value("spectral_on", index) > 0.5f && (type == 0 || type == 1 || type == 3);
                const bool isDynamic = owner.value("dynamic_on", index) > 0.5f
                    && (type == 0 || type == 1 || type == 3 || type == 7 || type == 8 || type == 10);
                zldsp::filter::FilterParameters parameters {
                    static_cast<zldsp::filter::FilterType>(type),
                    zlp::POrder::kOrderArray[static_cast<size_t>(owner.value("order", index))],
                    owner.value("freq", index),
                    juce::jlimit(-30.0f, 30.0f, owner.value("gain", index) * owner.value("total_gain_scale") / 100.0f),
                    owner.value("q", index) * ((type == 2 || type == 4) ? 0.7071067811865475 : 1.0)
                };
                if (isSpectral)
                    parameters.order = static_cast<size_t>(adiq::spectralOrder(static_cast<int>(parameters.order),
                        static_cast<int>(owner.value("spectral_slope", index))));
                using Model = adiq::ResponsePlotFilter::Model;
                const auto model = Model::Design;
                const std::array<double, 13> key { sampleRate, logStart, drawLogEnd, static_cast<double>(structure),
                    static_cast<double>(type), slopeValue, parameters.freq, parameters.gain, parameters.q,
                    static_cast<double>(parameters.order), owner.value("target_gain", index) * owner.value("total_gain_scale") * 0.01f,
                    static_cast<double>(isSpectral), static_cast<double>(isDynamic) };
                if (!curveValid[static_cast<size_t>(index)] || curveKeys[static_cast<size_t>(index)] != key)
                {
                    auto endpoint = parameters;
                    endpoint.gain = juce::jlimit(-30.0f, 30.0f, owner.value("target_gain", index) * owner.value("total_gain_scale") * 0.01f);
                    auto& rangeCurve = rangeCurves[static_cast<size_t>(index)];
                    if (isSpectral)
                    {
                        SpectralDynamics::Band band;
                        band.shape = type == 1 ? SpectralDynamics::Shape::LowShelf
                            : type == 3 ? SpectralDynamics::Shape::HighShelf : SpectralDynamics::Shape::Bell;
                        band.order = static_cast<int>(parameters.order);
                        band.frequencyHz = static_cast<float>(parameters.freq);
                        band.q = static_cast<float>(parameters.q);
                        band.staticGainDb = static_cast<float>(parameters.gain);
                        band.rangeDb = static_cast<float>(endpoint.gain - parameters.gain);
                        SpectralDynamics::calculateDesignCurves(band, curveGrid.frequencies.data(),
                            curve.data(), rangeCurve.data(), static_cast<int>(curveGrid.count));
                    }
                    else
                    {
                        adiq::ResponsePlotFilter(parameters, sampleRate, model).calculate(curveGrid, curve);
                        if ((type == 2 || type == 4) && slopeValue >= 0.0f)
                        {
                            for (size_t point = 0; point < curveGrid.count; ++point)
                                curve[point] = static_cast<float>(std::clamp(20.0 * std::log10(std::max(1.0e-6,
                                    adiq::ResponsePlotFilter::fractionalDesignMagnitude(curveGrid.frequencies[point],
                                        parameters.freq, slopeValue, owner.value("q", index), type == 4))), -120.0, 120.0));
                        }
                        adiq::ResponsePlotFilter(endpoint, sampleRate, model).calculate(curveGrid, rangeCurve);
                    }
                    responsePaths[static_cast<size_t>(index)].update(
                        std::span(curveGrid.positions.data(), curveGrid.count),
                        std::span(curve.data(), curveGrid.count), std::span(rangeCurve.data(), curveGrid.count));
                    curveKeys[static_cast<size_t>(index)] = key;
                    curveValid[static_cast<size_t>(index)] = true;
                }
                if (owner.value("filter_status", index) > 1.5f)
                {
                    const auto route = juce::jlimit(0, 4, static_cast<int>(owner.value("lr_mode", index)));
                    hasLR = hasLR || route == 1 || route == 2;
                    hasMS = hasMS || route == 3 || route == 4;
                    hasRoutedSpectral = hasRoutedSpectral || isSpectral;
                    auto& destination = routed[static_cast<size_t>(route)];
                    if (isDynamic && owner.value("dynamic_bypass", index) < 0.5f
                        && !isSpectral && !((type == 2 || type == 4) && slopeValue >= 0.0f))
                    {
                        std::array<float, curvePoints> dynamicCurve {};
                        parameters.gain = adiq::boundedDisplayGain(owner.value("gain", index), owner.value("target_gain", index),
                            owner.value("total_gain_scale"), static_cast<float>(owner.processor.getController().getCurrentGain(static_cast<size_t>(index))));
                        adiq::ResponsePlotFilter(parameters, sampleRate, model).calculate(curveGrid, dynamicCurve);
                        for (size_t point = 0; point < curveGrid.count; ++point)
                            destination[point] += dynamicCurve[point];
                    }
                    else
                        for (size_t point = 0; point < curveGrid.count; ++point) destination[point] += curve[point];
                }
            }
            responseBasis = hasLR && hasMS ? 3 : hasMS ? 2 : hasLR ? 1 : 0;
            hasRoutedSpectral = hasRoutedSpectral && responseBasis != 0;
            const int firstRoute = responseBasis == 2 ? 3 : 1;
            for (size_t point = 0; point < curveGrid.count; ++point)
            {
                total[point] = routed[0][point];
                if (responseBasis == 1 || responseBasis == 2)
                {
                    secondTotal[point] = routed[0][point] + routed[static_cast<size_t>(firstRoute + 1)][point];
                    total[point] += routed[static_cast<size_t>(firstRoute)][point];
                }
            }
            std::array<float, SpectralDynamics::displayBinCount> spectralCurve;
            std::array<float, SpectralDynamics::bandCount> spectralPeaks;
            owner.processor.copySpectralDisplay(spectralCurve, spectralPeaks);
            const auto maximumFrequency = SpectralDynamics::displayFrequency(SpectralDynamics::displayBinCount - 1, sampleRate);
            for (size_t point = 0; point < curveGrid.count; ++point)
            {
                const auto binFrequency = static_cast<double>(curveGrid.frequencies[point]);
                // The spectral display feed is a single aggregate. It cannot be
                // assigned to individual L/R or M/S paths without inventing data.
                // Routed spectral bands retain their own static curve and range.
                if (responseBasis != 0 || binFrequency > maximumFrequency) continue;
                const auto position = juce::jlimit(0.0, static_cast<double>(SpectralDynamics::displayBinCount - 1),
                    std::log(std::max(10.0, binFrequency) / 10.0) / std::log(maximumFrequency / 10.0)
                        * static_cast<double>(SpectralDynamics::displayBinCount - 1));
                const auto first = static_cast<size_t>(position);
                const auto second = std::min(first + 1, SpectralDynamics::displayBinCount - 1);
                total[static_cast<size_t>(point)] += std::lerp(spectralCurve[first], spectralCurve[second],
                    static_cast<float>(position - static_cast<double>(first)));
            }
            if (!totalPathValid || previousTotal != total)
            {
                adiq::GraphResponsePaths::updateLine(totalPath,
                    std::span(curveGrid.positions.data(), curveGrid.count), std::span(total.data(), curveGrid.count));
                previousTotal = total;
            }
            if (!totalPathValid || previousSecondTotal != secondTotal)
            {
                adiq::GraphResponsePaths::updateLine(secondTotalPath,
                    std::span(curveGrid.positions.data(), curveGrid.count), std::span(secondTotal.data(), curveGrid.count));
                previousSecondTotal = secondTotal;
            }
            totalPathValid = true;
        }

        void updateFrequencyAxis()
        {
            const std::array<float, 3> nextKey { static_cast<float>(getWidth()), logStart, logEnd };
            if (!frequencyAxis.empty() && frequencyAxisKey == nextKey) return;
            frequencyAxisKey = nextKey;
            frequencyAxis.clear();
            const juce::Font labelFont(juce::FontOptions(11.0f));
            adiq::forEachLogFrequencyTick(std::exp(logStart), frequencyFor(curveArea().getRight()), [&](const auto& tick)
            {
                auto& entry = frequencyAxis.emplace_back();
                const auto frequency = static_cast<float>(tick.frequency);
                entry.horizontal = xFor(frequency);
                entry.decade = tick.decade;
                if (tick.labelled)
                    entry.label.addFittedText(labelFont,
                        frequency < 1000 ? juce::String(static_cast<int>(frequency)) : juce::String(frequency / 1000.0f, 0) + "k",
                        -18, 0, 36, 14, juce::Justification::centred, 1);
            });
        }

        void paint(juce::Graphics& graphics) override
        {
            trace("graph_paint_begin", pendingCurves ? 1 : 0);
            const juce::ScopeGuard timingGuard { [this] { trace("graph_paint_end"); } };
            if (pendingCurves) updateCurves();
            const auto area = plot();
            graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xff17181c), 0, 0, juce::Colour(0xff0d0e11), 0,
                                                         static_cast<float>(getHeight()), false));
            graphics.fillAll();
            trace("graph_axes_begin");
            updateFrequencyAxis();
            for (const auto& tick : frequencyAxis)
            {
                graphics.setColour(juce::Colours::white.withAlpha(tick.decade ? 0.14f : 0.05f));
                graphics.drawVerticalLine(static_cast<int>(tick.horizontal), area.getY(), area.getBottom());
                graphics.setColour(muted);
                tick.label.draw(graphics, juce::AffineTransform::translation(tick.horizontal, area.getBottom()));
            }
            adiq::forEachGainGridTick(owner.displayRange, [&](double gridGain)
            {
                const auto gain = static_cast<float>(gridGain);
                graphics.setColour(gain == 0 ? grid.brighter(0.3f) : grid.withAlpha(0.4f));
                graphics.drawHorizontalLine(static_cast<int>(yFor(gain)), area.getX(), curveArea().getRight());
                graphics.setColour(muted);
                gainLabels[static_cast<size_t>(juce::jlimit(-30, 30, static_cast<int>(gain)) + 30)]
                    .draw(graphics, juce::AffineTransform::translation(area.getRight() - 52, yFor(gain) - 7));
            });
            trace("graph_axes_end");
            graphics.saveState();
            graphics.reduceClipRegion(curveArea().toNearestInt());
            trace("graph_spectrum_begin");
            owner.drawSpectrum(graphics, *this);
            trace("graph_spectrum_end");
            trace("graph_responses_begin");
            const auto responseTransform = adiq::GraphResponsePaths::transform(area, halfPlotHeight(), owner.displayRange);
            const auto auditionBand = owner.infoCard.solo.gesture ? owner.infoCard.index
                : owner.solo.isDown() ? owner.active() : -1;
            const auto auditionColour = secondResponse;
            if (auditionBand >= 0)
            {
                const auto auditionFrequency = owner.value("freq", auditionBand);
                const auto auditionShape = static_cast<int>(owner.value("filter_type", auditionBand));
                const auto order = zlp::POrder::kOrderArray[static_cast<size_t>(owner.value("order", auditionBand))];
                const auto auditionQuality = auditionShape == 9 && order == 1 ? 0.70710678f
                    : std::max(0.025f, owner.value("q", auditionBand));
                const auto halfBandwidth = 0.5f / auditionQuality;
                const auto root = std::sqrt(1.0f + halfBandwidth * halfBandwidth);
                auto lower = xFor(auditionFrequency * (root - halfBandwidth));
                auto upper = xFor(auditionFrequency * (root + halfBandwidth));
                if (auditionShape == 1 || auditionShape == 4) { lower = area.getX(); upper = xFor(auditionFrequency); }
                else if (auditionShape == 2 || auditionShape == 3) { lower = xFor(auditionFrequency); upper = curveArea().getRight(); }
                else if (auditionShape == 7 || auditionShape == 8 || auditionShape == 10
                    || ((auditionShape == 0 || auditionShape == 5 || auditionShape == 6) && order < 2))
                { lower = area.getX(); upper = curveArea().getRight(); }
                graphics.setColour(auditionColour.withAlpha(0.04f));
                graphics.fillRect(juce::Rectangle<float>(lower, area.getY(), upper - lower, area.getHeight()));
                graphics.setColour(auditionColour.withAlpha(0.5f));
                graphics.drawLine(lower, area.getY(), lower, area.getBottom(), 1.0f);
                graphics.drawLine(upper, area.getY(), upper, area.getBottom(), 1.0f);
            }
            for (int index = 0; index < bandCount; ++index)
            {
                if (owner.value("filter_status", index) < 0.5f || curveGrid.count == 0) continue;
                const auto& paths = responsePaths[static_cast<size_t>(index)];
                const bool isSelected = owner.selected.contains(index);
                const auto colour = (index == auditionBand ? auditionColour : bandColour(index))
                    .withMultipliedAlpha(owner.value("filter_status", index) > 1.5f ? 1.0f : 0.35f);
                graphics.setColour(colour.withMultipliedAlpha(isSelected || responseBasis == 3 ? 0.9f : 0.4f));
                graphics.strokePath(paths.line, juce::PathStrokeType(isSelected ? 1.7f : 1.0f), responseTransform);
                if (owner.value("dynamic_on", index) > 0.5f && hasGainControl(static_cast<int>(owner.value("filter_type", index))))
                {
                    graphics.setColour(colour.withMultipliedAlpha(isSelected ? 0.23f : 0.10f));
                    graphics.fillPath(paths.envelope, responseTransform);
                }
                graphics.setColour(colour.withMultipliedAlpha(isSelected ? 0.12f : 0.025f));
                graphics.fillPath(paths.fill, responseTransform);
            }
            if (responseBasis != 3)
            {
                const auto totalColour = auditionBand >= 0 ? auditionColour : accent;
                graphics.setColour(totalColour.withAlpha(0.13f));
                graphics.strokePath(totalPath, juce::PathStrokeType(4.5f), responseTransform);
                graphics.setColour(totalColour);
                graphics.strokePath(totalPath, juce::PathStrokeType(2.2f), responseTransform);
                if (responseBasis != 0)
                {
                    graphics.setColour(secondResponse);
                    graphics.strokePath(secondTotalPath, juce::PathStrokeType(2.2f), responseTransform);
                }
            }
            if (responseBasis != 0)
            {
                graphics.setFont(juce::FontOptions(10.0f));
                graphics.setColour(muted);
                const auto text = responseBasis == 3 ? juce::String("Mixed L/R + M/S: individual band responses")
                    : juce::String(responseBasis == 1 ? "L / R responses" : "M / S responses")
                        + (hasRoutedSpectral ? " - spectral range shown per band" : "");
                graphics.drawText(text, area.withHeight(16).reduced(4, 0), juce::Justification::centredLeft);
            }
            trace("graph_responses_end");
            for (int index = 0; index < bandCount; ++index)
            {
                if (owner.value("filter_status", index) < 0.5f) continue;
                const auto point = node(index);
                const bool isSelected = owner.selected.contains(index);
                const auto colour = bandColour(index).withMultipliedAlpha(owner.value("filter_status", index) > 1.5f ? 1.0f : 0.4f);
                if (owner.value("dynamic_on", index) > 0.5f)
                {
                    const auto target = yFor(owner.value("target_gain", index));
                    graphics.setColour(colour.withAlpha(0.55f));
                    graphics.drawLine(point.x, point.y, point.x, target, 3.0f);
                    graphics.fillEllipse(point.x - 4, target - 4, 8, 8);
                }
                graphics.setColour(colour.withMultipliedAlpha(0.13f));
                graphics.fillEllipse(point.x - 15, point.y - 15, 30, 30);
                graphics.setColour(colour);
                graphics.fillEllipse(point.x - 7, point.y - 7, 14, 14);
                graphics.setColour(isSelected ? ink : background);
                graphics.drawEllipse(point.x - 7, point.y - 7, 14, 14, isSelected ? 2.0f : 1.0f);
                graphics.setColour(background);
                graphics.setFont(juce::FontOptions(9.0f).withStyle("Bold"));
                graphics.drawText(juce::String(index + 1), juce::Rectangle<float>(point.x - 7, point.y - 7, 14, 14), juce::Justification::centred);
            }
            if (marquee)
            {
                graphics.setColour(accent.withAlpha(0.08f)); graphics.fillRect(rectangle);
                graphics.setColour(accent.withAlpha(0.6f)); graphics.drawRect(rectangle, 1.0f);
            }
            graphics.restoreState();
            if (owner.selected.empty())
            {
                graphics.setColour(muted.withAlpha(0.75f)); graphics.setFont(juce::FontOptions(12.0f));
                graphics.drawText("Click to add a band  /  Drag nodes to shape  /  Wheel to focus",
                    area.withHeight(22).withY(area.getBottom() - 34), juce::Justification::centred);
            }
        }


        void mouseMove(const juce::MouseEvent& event) override { hover = event.position; hasHover = true; owner.updateInfoCard(); owner.nodeOverlay.repaint(); }
        void mouseExit(const juce::MouseEvent&) override { hasHover = false; owner.nodeOverlay.repaint(); }

        int modifierFlags(const juce::ModifierKeys& modifiers) const
        {
            const int shift = modifiers.getRawFlags() & juce::ModifierKeys::shiftModifier;
            const bool qualityMode = !rangeDragging && downBand >= 0
                && std::any_of(owner.selected.begin(), owner.selected.end(), [this](int index)
                    { return hasGainControl(static_cast<int>(owner.value("filter_type", index))); }) && command(modifiers);
            return shift | (qualityMode ? juce::ModifierKeys::ctrlModifier : 0);
        }

        void rebaseDrag(juce::Point<float> position, bool rebaseFrequency = true)
        {
            if (rebaseFrequency) dragOrigin.x = position.x;
            dragOrigin.y = position.y;
            for (int index : owner.selected)
                dragStart[static_cast<size_t>(index)] = {
                    rebaseFrequency ? owner.value("freq", index) : dragStart[static_cast<size_t>(index)][0], owner.value("gain", index),
                                                       owner.value("q", index), owner.value("target_gain", index) };
        }

        void beginDrag()
        {
            rebaseDrag(down);
            std::vector<juce::RangedAudioParameter*> parameters;
            for (int index : owner.selected)
            {
                for (const auto* base : { "freq", "gain", "q", "target_gain", "order", "slope", "spectral_slope", "dynamic_on" })
                    parameters.push_back(owner.parameter(base, index));
            }
            gesture = owner.processor.history.begin("Move bands", parameters);
        }

        void mouseDown(const juce::MouseEvent& event) override
        {
            owner.processor.history.flushPendingGesture();
            owner.automaticRange.resetHistory();
            gestureDisplayRange = owner.displayRange;
            grabKeyboardFocus();
            gesture.reset();
            down = hover = dragOrigin = lastDragPosition = event.position;
            maximumDragDistance = {};
            dragging = marquee = zooming = false;
            rectangle = {};
            beforeSelection = owner.selected;
            const auto rangeBand = rangeHit(event.position);
            rangeDragging = rangeBand >= 0;
            downBand = rangeDragging ? rangeBand : hit(event.position);
            dragModifiers = modifierFlags(event.mods);
            toggleSelectionOnClick = collapseSelectionOnClick = false;
            altClick = false;
            if (event.mods.isPopupMenu()) { owner.contextMenu(downBand, event); return; }
            if (event.position.y > plot().getBottom())
            { zooming = true; startLog = logStart; endLog = logEnd; return; }
            if (downBand >= 0)
            {
                if (event.mods.isAltDown() && command(event.mods))
                { owner.change("filter_type", downBand, static_cast<float>((static_cast<int>(owner.value("filter_type", downBand)) + 1) % 11)); downBand = -1; return; }
                if (event.mods.isAltDown() && event.mods.isShiftDown())
                {
                    owner.selected = { downBand }; owner.currentBand = downBand;
                    if (owner.usesSpectralSlope(downBand))
                    {
                        constexpr std::array<float, 9> steps { 6, 12, 18, 24, 30, 36, 48, 72, 96 };
                        const auto nextSlope = std::upper_bound(steps.begin(), steps.end(), owner.effectiveSlope(downBand));
                        owner.setSlope(nextSlope == steps.end() ? steps.front() : *nextSlope);
                    }
                    else
                        owner.setSlope(6.0f * static_cast<float>(zlp::POrder::kOrderArray[static_cast<size_t>((static_cast<int>(owner.value("order", downBand)) + 1) % 7)]));
                    downBand = -1; return;
                }
                altClick = event.mods.isAltDown();
                if (event.mods.isShiftDown() && owner.active() >= 0)
                {
                    const auto first = owner.value("freq", owner.active()), last = owner.value("freq", downBand);
                    for (int index = 0; index < bandCount; ++index)
                        if (owner.value("filter_status", index) > 0.5f && owner.value("freq", index) >= std::min(first, last) && owner.value("freq", index) <= std::max(first, last))
                            owner.selected.insert(index);
                }
                else if (command(event.mods))
                {
                    if (owner.selected.contains(downBand) && owner.selected.size() > 1) toggleSelectionOnClick = true;
                    else owner.selected.insert(downBand);
                }
                else if (!owner.selected.contains(downBand)) owner.selected = { downBand };
                else collapseSelectionOnClick = !altClick && !rangeDragging && owner.selected.size() > 1;
                owner.currentBand = downBand;
                owner.selectionChanged();
                return;
            }
            createCandidate = beforeSelection.empty() || command(event.mods) || std::abs(gainFor(event.position.y)) < owner.displayRange * 0.025f;
            if (!command(event.mods) && !event.mods.isShiftDown()) owner.selected.clear();
            if (command(event.mods))
            {
                downBand = owner.createBand(frequencyFor(down.x), gainFor(down.y), down, event.mods.isAltDown(), event.mods.isAltDown() && event.mods.isShiftDown());
                createCandidate = false;
            }
            owner.selectionChanged();
        }

        void mouseDrag(const juce::MouseEvent& event) override
        {
           #if ADI_Q_UI_TIMING
            const juce::Component::SafePointer<Graph> safeGraph(this);
            ++timingSequence;
            trace("mouse_drag_received", static_cast<double>(event.eventTime.toMilliseconds()), &event.position);
            const juce::ScopeGuard timingGuard { [safeGraph] { if (safeGraph != nullptr) safeGraph->trace("mouse_drag_end"); } };
           #endif
            if (!dragging && std::abs(event.position.x - down.x) <= 4.0f && std::abs(event.position.y - down.y) <= 4.0f) return;
            dragging = true;
            if (zooming)
            {
                const float ratio = juce::jlimit(0.1f, 1.0f, std::exp((event.position.y - down.y) / 180.0f));
                const auto span = (endLog - startLog) * ratio;
                const auto centre = startLog + (down.x - plot().getX()) / plot().getWidth() * (endLog - startLog);
                logStart = centre - (down.x - plot().getX()) / plot().getWidth() * span - (event.position.x - down.x) / plot().getWidth() * span;
                logStart = juce::jlimit(std::log(10.0f), std::log(30000.0f) - span, logStart);
                logEnd = logStart + span;
                updateCurves(); repaint(); return;
            }
            if (downBand < 0 && createCandidate && std::abs(gainFor(down.y)) < owner.displayRange * 0.025f)
            {
                downBand = owner.createBand(frequencyFor(down.x), 0.0f, down, event.mods.isAltDown(), event.mods.isAltDown() && event.mods.isShiftDown());
                createCandidate = false;
            }
            if (downBand < 0)
            {
                marquee = true;
                rectangle = juce::Rectangle<float>(down, event.position);
                owner.selected = command(event.mods) || event.mods.isShiftDown() ? beforeSelection : std::set<int>{};
                for (int index = 0; index < bandCount; ++index)
                    if (owner.value("filter_status", index) > 0.5f && rectangle.contains(node(index))) owner.selected.insert(index);
                owner.selectionChanged(); repaint(); return;
            }
            if (!gesture) beginDrag();
            const auto modifiers = modifierFlags(event.mods);
            if (modifiers != dragModifiers)
            {
                const bool rebaseFrequency = ((modifiers ^ dragModifiers) & juce::ModifierKeys::shiftModifier) != 0;
                rebaseDrag(event.position, rebaseFrequency);
                lastDragPosition.y = event.position.y;
                if (rebaseFrequency) lastDragPosition.x = event.position.x;
                dragModifiers = modifiers;
            }
            auto difference = event.position - dragOrigin;
            auto increment = event.position - lastDragPosition;
            if (event.mods.isShiftDown()) { difference *= 0.1f; increment *= 0.1f; }
            if (event.mods.isAltDown())
            {
                maximumDragDistance.x = std::max(maximumDragDistance.x, std::abs(event.position.x - down.x));
                maximumDragDistance.y = std::max(maximumDragDistance.y, std::abs(event.position.y - down.y));
                if (maximumDragDistance.x > maximumDragDistance.y) { difference.y = 0; increment.y = 0; }
                else { difference.x = 0; increment.x = 0; }
            }
            const float ratio = std::exp(difference.x / plot().getWidth() * (logEnd - logStart));
            const float gainDifference = -difference.y / halfPlotHeight() * gestureDisplayRange;
            const auto effectiveGain = [this](int index)
            {
                const auto shape = static_cast<int>(owner.value("filter_type", index));
                const auto& values = dragStart[static_cast<size_t>(index)];
                return hasGainControl(shape) ? values[1] : adiq::nodeDisplayGain(shape, values[1], values[2], owner.effectiveSlope(index));
            };
            const float anchorGain = effectiveGain(downBand);
            float maximumGain = 0.0f;
            for (int index : owner.selected) maximumGain = std::max(maximumGain, std::abs(effectiveGain(index)));
            const float groupDenominator = anchorGain == 0.0f ? 0.0f : std::copysign(maximumGain, anchorGain);
            const bool selectionHasGain = std::any_of(owner.selected.begin(), owner.selected.end(), [this](int index)
            { return hasGainControl(static_cast<int>(owner.value("filter_type", index))); });
            trace("parameter_set_begin");
            for (int index : owner.selected)
            {
                const auto values = dragStart[static_cast<size_t>(index)];
                if (rangeDragging)
                    gesture->setValue(*owner.parameter("target_gain", index), juce::jlimit(-30.0f, 30.0f, values[3] + gainDifference));
                else
                {
                    gesture->setValue(*owner.parameter("freq", index), juce::jlimit(10.0f, 30000.0f, values[0] * ratio));
                    const auto bandShape = static_cast<int>(owner.value("filter_type", index));
                    if (command(event.mods) || !hasGainControl(bandShape))
                    {
                        if (!command(event.mods) && !hasGainControl(bandShape) && selectionHasGain) continue;
                        if (!adiq::nodeSupportsQuality(bandShape, owner.effectiveSlope(index))) continue;
                        const bool directQuality = command(event.mods) && hasGainControl(bandShape);
                        gesture->setValue(*owner.parameter("q", index), adiq::draggedQuality(
                            directQuality ? owner.value("q", index) : values[2], bandShape,
                            anchorGain, directQuality ? increment.y : difference.y, 2.0f * halfPlotHeight(), directQuality));
                        continue;
                    }
                    const float factor = owner.selected.size() > 1 && std::abs(groupDenominator) > std::numeric_limits<float>::epsilon()
                        ? values[1] / groupDenominator : 1.0f;
                    const float adjusted = values[1] + gainDifference * factor;
                    const auto dragGain = juce::jlimit(-30.0f, 30.0f, adjusted);
                    gesture->setValue(*owner.parameter("gain", index), dragGain);
                    gesture->setValue(*owner.parameter("target_gain", index), juce::jlimit(-30.0f, 30.0f, values[3] + dragGain - values[1]));
                }
            }
            trace("parameter_set_end");
            owner.adjustDisplayRange(true);
            lastDragPosition = event.position;
            pendingCurves = true;
            trace("repaint_request_begin");
            owner.updateInfoCard();
            owner.positionBandPanel();
            repaint();
            owner.nodeOverlay.repaint();
            trace("repaint_request_end");
            if (isShowing())
                if (auto* peer = getPeer())
                {
                    trace("peer_flush_begin");
                    peer->performAnyPendingRepaintsNow();
                   #if ADI_Q_UI_TIMING
                    if (safeGraph != nullptr) safeGraph->trace("peer_flush_end");
                   #endif
                }
        }

        void mouseUp(const juce::MouseEvent& event) override
        {
            gesture.reset();
            owner.automaticRange.resetHistory();
            if (!dragging && altClick && downBand >= 0)
                owner.change("filter_status", downBand, owner.value("filter_status", downBand) > 1.5f ? 1.0f : 2.0f);
            else if (!dragging && toggleSelectionOnClick && downBand >= 0)
            { owner.selected.erase(downBand); owner.selectionChanged(); }
            else if (!dragging && collapseSelectionOnClick && downBand >= 0)
            { owner.selected = { downBand }; owner.selectionChanged(); }
            else if (!dragging && !zooming && downBand < 0 && createCandidate && !event.mods.isPopupMenu())
                owner.createBand(frequencyFor(down.x), gainFor(down.y), down, event.mods.isAltDown(), event.mods.isAltDown() && event.mods.isShiftDown());
            createCandidate = false;
            marquee = dragging = zooming = rangeDragging = false;
            owner.refresh(); repaint();
        }

        void mouseDoubleClick(const juce::MouseEvent& event) override
        {
            owner.processor.history.flushPendingGesture();
            if (event.position.y > plot().getBottom())
            { logStart = std::log(10.0f); logEnd = std::log(30000.0f); updateCurves(); repaint(); return; }
            const auto index = hit(event.position);
            if (index >= 0)
            {
                owner.selected = { index }; owner.currentBand = index; owner.selectionChanged();
                owner.updateInfoCard();
                owner.infoCard.beginEdit(0);
            }
            else owner.createBand(frequencyFor(event.position.x), gainFor(event.position.y), event.position, event.mods.isAltDown(), event.mods.isAltDown() && event.mods.isShiftDown());
            createCandidate = false;
        }

        void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
        {
            if (event.mods.isShiftDown() && command(event.mods)) return;
            if (!gesture && hit(event.position) < 0) return;
            if (const auto index = hit(event.position); !gesture && index >= 0 && !owner.selected.contains(index))
            { owner.selected = { index }; owner.currentBand = index; owner.selectionChanged(); }
            if (owner.selected.empty()) return;
            const float delta = (wheel.deltaY != 0 ? wheel.deltaY : wheel.deltaX) * (wheel.isReversed ? -1.0f : 1.0f);
            if (delta == 0.0f) return;
            const float scale = event.mods.isShiftDown() ? 0.1f : 1.0f;
            const auto timestamp = event.eventTime.toMilliseconds();
            const double elapsed = lastWheelTime == 0 || timestamp < lastWheelTime ? 500.0 : static_cast<double>(timestamp - lastWheelTime);
            lastWheelTime = timestamp;
            const float detents = delta * (512.0f / 120.0f);
            float velocity = adiq::wheelVelocity(detents, elapsed);
            const int wheelAnchor = gesture ? downBand : hit(event.position);
            if (wheelAnchor >= 0 && static_cast<int>(owner.value("filter_type", wheelAnchor)) == 0
                && (gesture || (!command(event.mods) && !event.mods.isAltDown()))
                && adiq::reverseBellWheel(owner.value("gain", wheelAnchor), owner.value("target_gain", wheelAnchor), gainFor(event.position.y), gesture != nullptr))
                velocity = -velocity;
            const bool selectionHasNonCut = std::any_of(owner.selected.begin(), owner.selected.end(), [this](int index)
            { const int shape = static_cast<int>(owner.value("filter_type", index)); return shape != 2 && shape != 4; });
            std::vector<juce::RangedAudioParameter*> parameters;
            for (int index : owner.selected)
                for (const auto* base : { "q", "order", "slope", "gain", "target_gain", "dynamic_on" }) parameters.push_back(owner.parameter(base, index));
            auto wheelGesture = gesture ? nullptr : owner.processor.history.begin("Adjust bands", parameters);
            auto* transaction = gesture ? gesture.get() : wheelGesture.get();
            for (int index : owner.selected)
            {
                const int bandShape = static_cast<int>(owner.value("filter_type", index));
                if ((bandShape == 2 || bandShape == 4) && selectionHasNonCut) continue;
                if ((command(event.mods) && (bandShape == 2 || bandShape == 4)) || (gesture && bandShape != 2 && bandShape != 4))
                    transaction->setValue(*owner.parameter("q", index), adiq::qualityFromNormalized(
                        adiq::normalizedQuality(owner.value("q", index)) + 2.0f * velocity * scale));
                else if (event.mods.isAltDown())
                {
                    if (command(event.mods)) transaction->setValue(*owner.parameter("gain", index), juce::jlimit(-30.0f, 30.0f, owner.value("gain", index) - 12.0f * velocity * scale));
                    else transaction->setValue(*owner.parameter("target_gain", index), juce::jlimit(-30.0f, 30.0f, owner.value("target_gain", index) + 12.0f * velocity * scale));
                }
                else if (command(event.mods))
                    transaction->setValue(*owner.parameter("gain", index), juce::jlimit(-30.0f, 30.0f, owner.value("gain", index) + 12.0f * velocity * scale));
                else if (bandShape == 2 || bandShape == 4)
                {
                    const auto current = owner.effectiveSlope(index);
                    if (event.mods.isShiftDown())
                        transaction->setValue(*owner.parameter("slope", index), adiq::slopeFromWheelPosition(
                            adiq::wheelPositionFromSlope(current) + 0.2f * velocity));
                    else
                    {
                        const std::array<float, 9> steps { 6, 12, 18, 24, 30, 36, 48, 72, 96 };
                        float nextSlope = delta > 0 ? 96.0f : 6.0f;
                        if (delta > 0)
                        { for (const auto step : steps) if (step > current + 0.01f) { nextSlope = step; break; } }
                        else
                        { for (auto iterator = steps.rbegin(); iterator != steps.rend(); ++iterator) if (*iterator < current - 0.01f) { nextSlope = *iterator; break; } }
                        owner.setSlopeValue(*transaction, index, nextSlope);
                    }
                }
                else transaction->setValue(*owner.parameter("q", index), adiq::qualityFromNormalized(
                    adiq::normalizedQuality(owner.value("q", index)) + 2.0f * velocity * scale));
            }
            wheelGesture.reset();
            if (gesture) rebaseDrag(lastDragPosition);
            owner.refresh(); updateCurves(); repaint();
        }

        bool keyPressed(const juce::KeyPress& key) override { return owner.editor.keyPressed(key); }
    };

    struct PianoStrip final : juce::Component, juce::SettableTooltipClient
    {
        Impl& owner;
        std::unique_ptr<ParameterHistory::Gesture> gesture;
        std::vector<std::pair<juce::RangedAudioParameter*, float>> initial;
        float anchorFrequency = 440.0f;
        explicit PianoStrip(Impl& ui) : owner(ui)
        {
            setName("Frequency piano");
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
        }
        float xFor(double note) const { return owner.graph.xFor(static_cast<float>(adiq::noteFrequency(note))); }
        void paint(juce::Graphics& graphics) override
        {
            const auto area = owner.graph.plot();
            graphics.reduceClipRegion(juce::Rectangle<int>(static_cast<int>(area.getX()), 0,
                static_cast<int>(owner.graph.curveArea().getRight() - area.getX()), getHeight()));
            graphics.fillAll(background);
            const auto lower = static_cast<int>(std::floor(adiq::frequencyNote(owner.graph.frequencyFor(area.getX())))) - 2;
            const auto upper = static_cast<int>(std::ceil(adiq::frequencyNote(owner.graph.frequencyFor(owner.graph.curveArea().getRight())))) + 2;
            for (int note = lower; note <= upper; ++note)
            {
                if (adiq::blackPianoKey(note)) continue;
                int previousKey = note - 1, nextKey = note + 1;
                while (adiq::blackPianoKey(previousKey)) --previousKey;
                while (adiq::blackPianoKey(nextKey)) ++nextKey;
                const auto left = (xFor(previousKey) + xFor(note)) * 0.5f;
                const auto right = (xFor(nextKey) + xFor(note)) * 0.5f;
                graphics.setColour(muted.withAlpha(note >= 21 && note <= 108 ? 0.48f : 0.23f));
                graphics.fillRect(left + 0.5f, 1.0f, std::max(0.0f, right - left - 1.0f), static_cast<float>(getHeight()) - 2.0f);
            }
            for (int note = lower; note <= upper; ++note)
            {
                if (!adiq::blackPianoKey(note)) continue;
                const auto width = std::max(1.0f, (xFor(note + 1) - xFor(note)) * 0.72f);
                graphics.setColour(background.brighter(0.12f));
                graphics.fillRect(xFor(note) - width * 0.5f, 1.0f, width, static_cast<float>(getHeight()) * 0.64f);
            }
            for (int band = 0; band < bandCount; ++band)
            {
                if (owner.value("filter_status", band) < 0.5f) continue;
                const auto horizontal = owner.graph.xFor(owner.value("freq", band));
                graphics.setColour(bandColour(band).withAlpha(owner.selected.contains(band) ? 1.0f : 0.5f));
                graphics.fillEllipse(horizontal - 3.0f, static_cast<float>(getHeight()) - 7.0f, 6.0f, 6.0f);
            }
        }
        void setFrequency(float frequency)
        {
            if (!gesture || !gesture->isValid()) { gesture.reset(); initial.clear(); return; }
            const auto snapped = static_cast<float>(adiq::nearestNoteFrequency(frequency));
            for (const auto& [parameter, before] : initial)
                gesture->setValue(*parameter, juce::jlimit(10.0f, 30000.0f, before * snapped / anchorFrequency));
            owner.refresh(); owner.graph.updateCurves(); owner.graph.repaint(); owner.nodeOverlay.repaint(); repaint();
        }
        void mouseDown(const juce::MouseEvent& event) override
        {
            if (!event.mods.isLeftButtonDown()) return;
            gesture.reset(); initial.clear();
            int nearestBand = -1;
            float nearestDistance = 8.0f;
            for (int band = 0; band < bandCount; ++band)
            {
                if (owner.value("filter_status", band) < 0.5f) continue;
                const auto distance = std::abs(owner.graph.xFor(owner.value("freq", band)) - event.position.x);
                if (distance < nearestDistance) { nearestDistance = distance; nearestBand = band; }
            }
            if (nearestBand >= 0)
            {
                if (!owner.selected.contains(nearestBand)) owner.selected = { nearestBand };
                owner.currentBand = nearestBand;
                owner.selectionChanged();
            }
            const auto band = owner.active();
            if (band < 0) return;
            anchorFrequency = owner.value("freq", band);
            std::vector<juce::RangedAudioParameter*> parameters;
            for (const auto selectedIndex : owner.selected)
            {
                auto* parameter = owner.parameter("freq", selectedIndex);
                parameters.push_back(parameter); initial.emplace_back(parameter, owner.value("freq", selectedIndex));
            }
            gesture = owner.processor.history.begin("Tune band to note", parameters);
            setFrequency(nearestBand >= 0 ? anchorFrequency : owner.graph.frequencyFor(event.position.x));
        }
        void mouseDrag(const juce::MouseEvent& event) override { setFrequency(owner.graph.frequencyFor(event.position.x)); }
        void mouseUp(const juce::MouseEvent&) override { gesture.reset(); initial.clear(); }
        void mouseMove(const juce::MouseEvent& event) override
        {
            const auto noteFrequency = adiq::nearestNoteFrequency(owner.graph.frequencyFor(event.position.x));
            setTooltip(adiq::pitchText(noteFrequency) + " / " + adiq::frequencyText(noteFrequency) + " - tune selected band");
        }
    };

    struct NodeOverlay final : juce::Component
    {
        Impl& owner;
        explicit NodeOverlay(Impl& ui) : owner(ui) { setName("EQ node overlay"); }
        bool hitTest(int x, int y) override
        {
            const juce::Point<float> position(static_cast<float>(x), static_cast<float>(y));
            return owner.graph.plot().expanded(8.0f).contains(position) && owner.graph.hit(position) >= 0;
        }
        void paint(juce::Graphics& graphics) override
        {
            owner.graph.trace("nodes_paint_begin");
            const juce::ScopeGuard timingGuard { [this] { owner.graph.trace("nodes_paint_end"); } };
            graphics.reduceClipRegion(owner.graph.plot().expanded(8.0f).toNearestInt());
            for (int index = 0; index < bandCount; ++index)
            {
                if (owner.value("filter_status", index) < 0.5f) continue;
                const auto point = owner.graph.node(index);
                graphics.setColour(bandColour(index).withMultipliedAlpha(owner.value("filter_status", index) > 1.5f ? 1.0f : 0.4f));
                graphics.fillEllipse(point.x - 7, point.y - 7, 14, 14);
                graphics.setColour(owner.selected.contains(index) ? ink : background);
                graphics.drawEllipse(point.x - 7, point.y - 7, 14, 14, owner.selected.contains(index) ? 2.0f : 1.0f);
                graphics.setColour(background);
                graphics.setFont(juce::FontOptions(9.0f).withStyle("Bold"));
                graphics.drawText(juce::String(index + 1), juce::Rectangle<float>(point.x - 7, point.y - 7, 14, 14), juce::Justification::centred);
                const auto route = static_cast<int>(owner.value("lr_mode", index));
                if (route != 0)
                {
                    const auto limits = owner.graph.plot().expanded(7.0f);
                    const bool preferLeft = route == 1 || route == 3;
                    auto badgeX = point.x + (preferLeft ? -23.0f : 10.0f);
                    if (badgeX < limits.getX()) badgeX = point.x + 10.0f;
                    if (badgeX + 13.0f > limits.getRight()) badgeX = point.x - 23.0f;
                    const juce::Rectangle<float> badge(badgeX, juce::jlimit(limits.getY(), limits.getBottom() - 11.0f, point.y - 5.5f), 13, 11);
                    graphics.setColour(bandColour(index).withMultipliedAlpha(owner.value("filter_status", index) > 1.5f ? 0.9f : 0.4f));
                    graphics.fillRoundedRectangle(badge, 2);
                    graphics.setColour(background);
                    graphics.setFont(juce::FontOptions(9.0f).withStyle("Bold"));
                    graphics.drawText(adiq::channelBadge(route), badge, juce::Justification::centred);
                }
            }
        }
        void mouseDown(const juce::MouseEvent& event) override { owner.graph.mouseDown(event.getEventRelativeTo(&owner.graph)); repaint(); }
        void mouseDrag(const juce::MouseEvent& event) override { owner.graph.mouseDrag(event.getEventRelativeTo(&owner.graph)); }
        void mouseUp(const juce::MouseEvent& event) override { owner.graph.mouseUp(event.getEventRelativeTo(&owner.graph)); repaint(); }
        void mouseMove(const juce::MouseEvent& event) override { owner.graph.mouseMove(event.getEventRelativeTo(&owner.graph)); }
        void mouseExit(const juce::MouseEvent& event) override { owner.graph.mouseExit(event.getEventRelativeTo(&owner.graph)); }
        void mouseDoubleClick(const juce::MouseEvent& event) override { owner.graph.mouseDoubleClick(event.getEventRelativeTo(&owner.graph)); repaint(); }
        void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override { owner.graph.mouseWheelMove(event.getEventRelativeTo(&owner.graph), wheel); repaint(); }
    };

    struct NodeInfoCard final : juce::Component
    {
        struct Entry final : juce::TextEditor
        {
            std::function<bool(const juce::KeyPress&)> navigate;
            std::function<void()> blurred;
            void focusLost(FocusChangeType cause) override
            {
                if (blurred) blurred();
                juce::TextEditor::focusLost(cause);
            }
            bool keyPressed(const juce::KeyPress& key) override
            {
                if (navigate && navigate(key)) return true;
                return juce::TextEditor::keyPressed(key);
            }
        };

        struct Field final : juce::Component
        {
            NodeInfoCard& card;
            int number;
            bool keyboardFocusVisible = false;
            Field(NodeInfoCard& parent, int field) : card(parent), number(field)
            {
                setName(field == 0 ? "Info frequency" : field == 1 ? "Info gain" : "Info Q");
                setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
                setWantsKeyboardFocus(true);
            }
            void paint(juce::Graphics& graphics) override
            {
                if (card.index < 0) return;
                if (keyboardFocusVisible && isEnabled())
                {
                    const auto outline = getLocalBounds().toFloat().reduced(1.0f);
                    graphics.setColour(accent.withAlpha(0.12f));
                    graphics.fillRoundedRectangle(outline, 3.0f);
                    graphics.setColour(accent);
                    graphics.drawRoundedRectangle(outline, 3.0f, 1.5f);
                }
                const auto value = card.owner.value(number == 0 ? "freq" : number == 1 ? "gain" : "q", card.index);
                const auto text = number == 0 ? adiq::frequencyText(value) : number == 1
                    ? (value >= 0 ? "+" : "") + juce::String(value, 2) + " dB"
                    : "Q: " + juce::String(value, 3) + "  Ctrl";
                graphics.setColour(isEnabled() ? ink : muted);
                graphics.setFont(juce::FontOptions(11.5f));
                graphics.drawText(text, getLocalBounds(), juce::Justification::centred);
            }
            void focusGained(FocusChangeType) override { keyboardFocusVisible = true; card.retain(); repaint(); }
            void focusLost(FocusChangeType) override { keyboardFocusVisible = false; repaint(); }
            void mouseDoubleClick(const juce::MouseEvent&) override { card.beginEdit(number); }
            void mouseDown(const juce::MouseEvent& event) override
            {
                if (!isEnabled() || !event.mods.isLeftButtonDown()) return;
                if (!card.finishEdit(true)) return;
                card.selectTarget();
                card.activeDrag = number;
                card.gainDragPrevious = event.position;
                card.control(number).slider.mouseDown(event);
            }
            void mouseDrag(const juce::MouseEvent& event) override
            {
                if (card.activeDrag != number) return;
                auto& numeric = card.control(number);
                if (numeric.gesture && !numeric.gesture->isValid()) { card.endDrag(); return; }
                if (number == 1)
                {
                    if (!numeric.slider.dragging) return;
                    const auto distance = card.gainDragPrevious.y - event.position.y;
                    card.gainDragPrevious = event.position;
                    numeric.slider.setValue(numeric.slider.getValue()
                        + adiq::cardGainDragChange(distance, event.mods.isShiftDown()), juce::sendNotificationSync);
                }
                else numeric.slider.mouseDrag(event);
                card.changed();
            }
            void mouseUp(const juce::MouseEvent&) override { card.endDrag(); }
            void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
            {
                if (!isEnabled() || card.editField >= 0 || card.activeDrag >= 0) return;
                const float detents = (wheel.deltaY != 0.0f ? wheel.deltaY : wheel.deltaX)
                    * (512.0f / 120.0f) * (wheel.isReversed ? -1.0f : 1.0f);
                if (detents == 0.0f) return;
                auto& numeric = card.control(number);
                if (numeric.endInvalidWheelGesture()) numeric.refresh();
                auto& slider = numeric.slider;
                const auto timestamp = juce::Time::getMillisecondCounterHiRes();
                card.wheelUntil = timestamp + adiq::cardWheelIdleMilliseconds;
                if (!slider.wheeling) card.selectTarget();
                if (!isEnabled() || card.index < 0 || card.owner.value("filter_status", card.index) < 0.5f) return;
                slider.continueFieldWheelGesture(timestamp);
                slider.setValue(adiq::cardFieldWheelValue(number, slider.getValue(), detents,
                    event.mods.isShiftDown()), juce::sendNotificationSync);
                card.changed();
            }
            bool keyPressed(const juce::KeyPress& key) override
            {
                if (key.getKeyCode() != juce::KeyPress::returnKey) return false;
                card.beginEdit(number); return true;
            }
        };

        struct Listen final : juce::TextButton
        {
            NodeInfoCard& card;
            juce::Point<float> origin;
            float frequency = 0, quality = 1;
            double auditionGain = 0;
            std::unique_ptr<ParameterHistory::Gesture> gesture;
            explicit Listen(NodeInfoCard& parent) : TextButton("Solo"), card(parent) { setTitle("Info solo"); }
            void stop()
            {
                gesture.reset();
                card.owner.processor.getController().setSoloWholeIdx(2 * zlp::kBandNum);
                card.owner.processor.getController().resetSoloGain();
                setToggleState(false, juce::dontSendNotification);
                setState(juce::Button::buttonNormal);
                repaint(); card.owner.graph.repaint(); card.owner.nodeOverlay.repaint();
            }
            void mouseDown(const juce::MouseEvent& event) override
            {
                if (!event.mods.isLeftButtonDown()) return;
                if (!card.finishEdit(true)) return;
                card.selectTarget();
                origin = event.position;
                frequency = card.owner.value("freq", card.index); quality = card.owner.value("q", card.index);
                auditionGain = card.owner.processor.getController().getSoloGain();
                gesture = card.owner.processor.history.begin("Audition band", {
                    card.owner.parameter("freq", card.index), card.owner.parameter("q", card.index) });
                card.owner.processor.getController().setSoloWholeIdx(static_cast<size_t>(card.index));
                setToggleState(true, juce::dontSendNotification);
                juce::TextButton::mouseDown(event);
                repaint(); card.owner.graph.repaint(); card.owner.nodeOverlay.repaint();
            }
            void mouseDrag(const juce::MouseEvent& event) override
            {
                if (!gesture) return;
                if (!gesture->isValid()) { stop(); return; }
                const auto difference = (event.position - origin) * (event.mods.isShiftDown() ? 0.1f : 1.0f);
                const auto& responseGraph = card.owner.graph;
                gesture->setValue(*card.owner.parameter("freq", card.index), juce::jlimit(10.0f, 30000.0f,
                    frequency * std::exp(difference.x / responseGraph.plot().getWidth() * (responseGraph.logEnd - responseGraph.logStart))));
                const auto bandShape = static_cast<int>(card.owner.value("filter_type", card.index));
                if (command(event.mods) || !hasGainControl(bandShape))
                    gesture->setValue(*card.owner.parameter("q", card.index), adiq::draggedQuality(quality, bandShape,
                        card.owner.value("gain", card.index), difference.y, 2.0f * responseGraph.halfPlotHeight(), command(event.mods)));
                else card.owner.processor.getController().setSoloGain(std::clamp(auditionGain - difference.y * 0.1, -36.0, 24.0));
                card.changed();
            }
            void mouseUp(const juce::MouseEvent& event) override { stop(); juce::TextButton::mouseUp(event); }
        };

        Impl& owner;
        int index = -1, editField = -1, activeDrag = -1;
        int lastSelectedIndex = -1;
        bool finishing = false, menuOpen = false, pointerInside = false;
        double hoverUntil = 0.0, wheelUntil = 0.0;
        juce::Point<float> gainDragPrevious;
        Field frequency { *this, 0 }, gain { *this, 1 }, quality { *this, 2 };
        std::array<Field*, 3> fields { &frequency, &gain, &quality };
        juce::Label note;
        Entry entry;
        juce::String originalText;
        uint64_t editGeneration = 0;
        std::unique_ptr<ParameterHistory::Gesture> popupGuard;
        juce::TextButton power { "On" }, remove { "x" }, shape { "~" }, menu { "v" }, slope;
        Listen solo { *this };

        explicit NodeInfoCard(Impl& ui) : owner(ui)
        {
            setName("Band info card");
            setWantsKeyboardFocus(true);
            for (auto* child : std::initializer_list<juce::Component*>{ &frequency, &gain, &quality, &note,
                &power, &solo, &remove, &shape, &menu, &slope }) addAndMakeVisible(child);
            for (auto* button : std::initializer_list<juce::Button*>{ &power, &solo, &remove, &shape, &menu, &slope })
            {
                button->setWantsKeyboardFocus(false);
                button->setMouseClickGrabsKeyboardFocus(false);
            }
            note.setName("Info note");
            note.setFont(juce::FontOptions(11.5f));
            note.setJustificationType(juce::Justification::centred);
            note.setInterceptsMouseClicks(false, false);
            addMouseListener(this, true);
            addChildComponent(entry);
            entry.setName("Info value editor");
            entry.setJustification(juce::Justification::centred);
            entry.setFont(juce::FontOptions(11.5f));
            entry.setSelectAllWhenFocused(true);
            entry.blurred = [this] { finishEdit(true, false); };
            entry.navigate = [this](const juce::KeyPress& key)
            {
                if (editField < 0) return true;
                if (owner.historyKeyPressed(key)) return true;
                if (key.getKeyCode() == juce::KeyPress::escapeKey) { finishEdit(false); return true; }
                if (key.getKeyCode() == juce::KeyPress::returnKey) { finishEdit(true); return true; }
                if (key.getKeyCode() == juce::KeyPress::tabKey)
                {
                    int next = (editField + (key.getModifiers().isShiftDown() ? 2 : 1)) % 3;
                    if (!fields[static_cast<size_t>(next)]->isEnabled()) next = (next + (key.getModifiers().isShiftDown() ? 2 : 1)) % 3;
                    if (finishEdit(true)) beginEdit(next);
                    return true;
                }
                return false;
            };
            power.setTitle("Info power"); remove.setTitle("Info delete"); shape.setTitle("Info shape"); menu.setTitle("Info band menu");
            slope.setTitle("Info slope");
            power.onClick = [this] { selectTarget(); owner.changeSelection("filter_status", owner.value("filter_status", index) > 1.5f ? 1.0f : 2.0f); };
            remove.onClick = [this] { selectTarget(); owner.deleteSelection(); };
            shape.onClick = [this] { showMenu(1); };
            menu.onClick = [this] { showMenu(0); };
            slope.onClick = [this] { showMenu(2); };
            solo.setTooltip("Hold to listen; drag horizontally for frequency, vertically for audition level; Ctrl-drag for Q");
        }

        ~NodeInfoCard() override { removeMouseListener(this); cancel(); }
        bool keyPressed(const juce::KeyPress& key) override
        {
            return editField < 0 && key.getKeyCode() == juce::KeyPress::returnKey;
        }
        Numeric& control(int field) { return field == 0 ? owner.frequency : field == 1 ? owner.gain : owner.quality; }
        void retain()
        {
            hoverUntil = juce::Time::getMillisecondCounterHiRes() + adiq::nodeReadoutHoldMilliseconds;
            setAlpha(1.0f);
        }
        bool pinned() const
        {
            return editField >= 0 || activeDrag >= 0 || solo.gesture != nullptr || menuOpen
                || juce::Time::getMillisecondCounterHiRes() < wheelUntil;
        }
        void rememberPointer(const juce::MouseEvent& event)
        {
            pointerInside = getLocalBounds().toFloat().contains(event.getEventRelativeTo(this).position);
            retain();
        }
        void mouseEnter(const juce::MouseEvent& event) override { rememberPointer(event); }
        void mouseMove(const juce::MouseEvent& event) override { rememberPointer(event); }
        void mouseExit(const juce::MouseEvent&) override
        {
            pointerInside = false;
            retain();
        }
        void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override {}
        void selectTarget()
        {
            if (index < 0) return;
            if (!owner.selected.contains(index)) owner.selected = { index };
            owner.currentBand = index;
            const auto wasOpen = menuOpen;
            menuOpen = true;
            owner.selectionChanged();
            menuOpen = wasOpen;
        }
        void changed()
        {
            retain();
            owner.graph.pendingCurves = true;
            owner.graph.repaint(); owner.nodeOverlay.repaint(); refresh();
        }
        void endDrag()
        {
            if (activeDrag < 0) return;
            auto& numeric = control(activeDrag);
            numeric.slider.dragging = false;
            numeric.gesture.reset(); numeric.initial.clear(); activeDrag = -1;
            owner.automaticRange.resetHistory();
            changed();
        }
        void cancel()
        {
            for (int field = 0; field < 3; ++field) control(field).slider.endWheelGesture();
            finishEdit(false); endDrag(); solo.stop();
            wheelUntil = hoverUntil = 0.0; pointerInside = false;
            popupGuard.reset();
        }
        void beginEdit(int field)
        {
            if (index < 0 || !fields[static_cast<size_t>(field)]->isEnabled()) return;
            endDrag();
            if (!finishEdit(true)) return;
            selectTarget();
            editField = field;
            editGeneration = owner.processor.history.restoreGeneration();
            auto& numeric = control(field);
            numeric.begin();
            originalText = field == 0 ? adiq::frequencyText(numeric.slider.getValue())
                : juce::String(numeric.slider.getValue(), field == 1 ? 2 : 3) + (field == 1 ? " dB" : "");
            entry.setText(originalText, false);
            entry.setBounds(fields[static_cast<size_t>(field)]->getBounds());
            entry.setVisible(true); entry.toFront(false); entry.grabKeyboardFocus(); entry.selectAll();
        }
        bool editIsValid()
        {
            return editField >= 0 && editGeneration == owner.processor.history.restoreGeneration()
                && (!control(editField).gesture || control(editField).gesture->isValid());
        }
        bool finishEdit(bool commit, bool retainInvalid = true)
        {
            if (editField < 0 || finishing) return true;
            finishing = true;
            auto& numeric = control(editField);
            bool valid = editIsValid();
            if (commit && valid && entry.getText() != originalText)
            {
                auto text = entry.getText().trim();
                if (editField == 1 && text.endsWithIgnoreCase("dB")) text = text.dropLastCharacters(2).trim();
                const auto parsed = editField == 0 ? adiq::parseFrequencyText(text) : adiq::frequency_text_detail::decimal(text);
                if (!parsed && retainInvalid)
                {
                    numeric.gesture.reset(); numeric.initial.clear();
                    owner.automaticRange.resetHistory();
                    finishing = false; entry.selectAll(); entry.grabKeyboardFocus(); return false;
                }
                if (parsed)
                {
                    const auto target = editField == 0 ? std::clamp(*parsed, 10.0, 30000.0) : *parsed;
                    if (!numeric.gesture) { numeric.refresh(); numeric.begin(); }
                    valid = editIsValid();
                    if (valid) numeric.slider.setValue(target, juce::sendNotificationSync);
                }
            }
            numeric.gesture.reset(); numeric.initial.clear();
            owner.automaticRange.resetHistory();
            editField = -1;
            if (entry.hasKeyboardFocus(true) && isShowing()) grabKeyboardFocus();
            entry.setVisible(false); finishing = false;
            changed();
            return !commit || valid;
        }
        void refresh()
        {
            if (editField >= 0 && !editIsValid()) finishEdit(false);
            if (solo.gesture && !solo.gesture->isValid()) solo.stop();
            if (index < 0 || owner.value("filter_status", index) < 0.5f) { cancel(); setVisible(false); return; }
            power.setToggleState(owner.value("filter_status", index) > 1.5f, juce::dontSendNotification);
            const auto type = static_cast<int>(owner.value("filter_type", index));
            shape.getProperties().set("filterShape", type);
            shape.setTooltip(owner.shape.getItemText(type));
            gain.setEnabled(hasGainControl(type));
            quality.setEnabled(adiq::nodeSupportsQuality(type, owner.effectiveSlope(index)));
            const bool cut = type == 2 || type == 4;
            const auto relayout = slope.isVisible() != cut || gain.isVisible() != hasGainControl(type);
            slope.setVisible(cut);
            gain.setVisible(hasGainControl(type));
            if (relayout) resized();
            note.setText(adiq::pitchText(owner.value("freq", index)), juce::dontSendNotification);
            const auto slopeValue = owner.effectiveSlope(index);
            slope.setButtonText(juce::String(slopeValue, slopeValue == std::floor(slopeValue) ? 0 : 1) + " dB/oct");
            repaint();
        }
        void showMenu(int kind)
        {
            if (!finishEdit(true)) return;
            selectTarget(); menuOpen = true;
            popupGuard = owner.processor.history.begin("Band menu", {});
            const auto targetSelection = owner.selected;
            const auto targetBand = index;
            juce::PopupMenu popup;
            juce::PopupMenu shapes, slopes, routes;
            shapes = owner.bandChoiceMenu(owner.shape, "filter_type", 100, true);
            const std::array<float, 10> steps { 0, 6, 12, 18, 24, 30, 36, 48, 72, 96 };
            const auto type = static_cast<int>(owner.value("filter_type", index));
            slopes = owner.bandSlopeMenu();
            routes = owner.bandChoiceMenu(owner.routing, "lr_mode", 200);
            if (kind == 1) popup = shapes;
            else if (kind == 2) popup = slopes;
            else
            {
                popup.addItem(1, owner.toggleMenuText("Enabled", "filter_status"), true, owner.allSelected("filter_status", 2));
                popup.addItem(2, "Delete selected bands");
                popup.addSubMenu("Shape", shapes); popup.addSubMenu("Slope", slopes); popup.addSubMenu("Channel placement", routes);
                popup.addItem(3, owner.toggleMenuText("Dynamics", "dynamic_on"), true, owner.allSelected("dynamic_on", 1));
                popup.addItem(4, owner.toggleMenuText("Spectral", "spectral_on"), type == 0 || type == 1 || type == 3,
                              owner.allSelected("spectral_on", 1));
                popup.addItem(5, "Detailed controls");
                popup.addItem(6, "Select all bands");
            }
            juce::Component::SafePointer<NodeInfoCard> safe(this);
            auto& button = kind == 1 ? shape : kind == 2 ? slope : menu;
            popup.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(button).withDeletionCheck(owner.editor),
                [safe, targetSelection, targetBand, steps](int result)
                {
                    if (!safe) return;
                    safe->menuOpen = false;
                    const bool valid = safe->popupGuard && safe->popupGuard->isValid();
                    safe->popupGuard.reset();
                    auto& ui = safe->owner;
                    if (!valid || result == 0 || ui.value("filter_status", targetBand) < 0.5f) return;
                    ui.selected = targetSelection; ui.currentBand = targetBand;
                    if (result >= 300 && result < 310) ui.setSlope(steps[static_cast<size_t>(result - 300)]);
                    else if (result >= 200 && result < 205) ui.changeSelection("lr_mode", static_cast<float>(result - 200));
                    else if (result >= 100 && result < 111) ui.changeSelection("filter_type", static_cast<float>(result - 100));
                    else if (result == 1) ui.changeSelection("filter_status", ui.value("filter_status", targetBand) > 1.5f ? 1.0f : 2.0f);
                    else if (result == 2) ui.deleteSelection();
                    else if (result == 3) ui.toggleDynamic();
                    else if (result == 4) ui.toggleSpectral();
                    else if (result == 5) ui.advancedPanel(false);
                    else if (result == 6)
                        for (int band = 0; band < bandCount; ++band)
                            if (ui.value("filter_status", band) > 0.5f) ui.selected.insert(band);
                    ui.selectionChanged();
                });
        }
        void paint(juce::Graphics& graphics) override
        {
            graphics.setColour(panel); graphics.fillRoundedRectangle(getLocalBounds().toFloat(), 5);
            graphics.setColour(bandColour(std::max(0, index)).withAlpha(0.7f));
            graphics.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 5, 1);
        }
        void resized() override
        {
            const int rowHeight = std::max(12, (getHeight() - 4) / 4);
            power.setBounds(2, 2, 18, rowHeight);
            frequency.setBounds(21, 2, getWidth() - 61, rowHeight);
            solo.setBounds(getWidth() - 39, 2, 18, rowHeight);
            remove.setBounds(getWidth() - 20, 2, 18, rowHeight);
            note.setBounds(21, 2 + rowHeight, getWidth() - 42, rowHeight);
            gain.setBounds(21, 2 + 2 * rowHeight, getWidth() - 42, rowHeight);
            quality.setBounds(21, 2 + (gain.isVisible() ? 3 : 2) * rowHeight, getWidth() - 42, rowHeight);
            slope.setBounds(21, 2 + 3 * rowHeight, getWidth() - 42, rowHeight);
            shape.setBounds(2, 2 + 3 * rowHeight, 18, rowHeight);
            menu.setBounds(getWidth() - 20, 2 + 3 * rowHeight, 18, rowHeight);
            if (editField >= 0) entry.setBounds(fields[static_cast<size_t>(editField)]->getBounds());
        }
    };

    ADIQAudioProcessorEditor& editor;
    ADIQAudioProcessor& processor;
    adiq::UiTiming timing;
    Look look;
    juce::TooltipWindow tooltips { &editor, 650 };
    std::set<int> selected;
    int currentBand = -1;
    bool syncing = false, showingB = false, spectrumOn = true;
    bool observedTimingLimit = false;
    float displayRange = 12.0f;
    adiq::AutomaticDisplayRange automaticRange;
    double lastRangeFrame = 0.0;
    Graph graph { *this };
    PianoStrip piano { *this };
    NodeOverlay nodeOverlay { *this };
    Card bandPanel;
    Numeric frequency { *this, "Frequency", "freq" }, gain { *this, "Gain", "gain" }, quality { *this, "Q", "q" }, dynamicRange { *this, "Dynamic range", "target_gain", true, true };
    Numeric output { *this, "Output", "total_output_gain", false };
    Numeric threshold { *this, "Threshold", "threshold" }, attack { *this, "Attack", "attack" }, release { *this, "Release", "release" }, density { *this, "Density", "spectral_density" };
    NodeInfoCard infoCard { *this };
    juce::TextButton polarity { "Polarity" }, autoGain { "Auto" };
    juce::TextButton presets { "Init" }, save { "Save" }, load { "Load" }, undo { "Undo" }, redo { "Redo" }, compare { "A / B" }, copy { "A > B" };
    juce::TextButton bypass { "Active" }, dynamic { "Dynamic" }, spectral { "Spectral" }, solo { "Listen" }, remove { "Delete" }, advanced { "More" }, previous { "<" }, next { ">" };
    ChoiceRow analyzer { "Analyzer", { "Off", "In", "Out", "In + Out" } };
    juce::TextButton globalBypass { "Bypass: Off" }, globalSettings { "Settings" }, midiLearn { "MIDI Learn" };
    juce::ComboBox shape, slope, routing, mode, resolution;
    juce::Label bandLabel, message;
    std::unique_ptr<juce::FileChooser> chooser;
    ADIQPresetStore::Preset alternate;
    juce::String presetName = "Init";
    juce::dsp::FFT fft { 12 };
    adiq::SpectrumRate spectrumRate;
    std::array<float, fftSize> spectrumWindow {};
    std::array<std::array<float, fftSize>, 4> history {};
    std::array<std::array<float, fftSize / 2>, 2> spectrum {};
    int historyPosition = 0, sinceFFT = 0;
    std::unique_ptr<juce::Component> detailsPanel;
    std::function<bool()> detailsInteracting;
    adiq::RendererChoice requestedRenderer = adiq::RendererChoice::automatic;
    juce::uint32 rendererPeerId = 0;
    int observedRendererIndex = -1;
    juce::String automaticRenderer, rendererStatus = "Active: no editor peer (request pending)", lastRendererState, rendererOverrideValue;
    juce::File rendererLogFile;
    bool updatingRenderer = false, rendererLogAvailable = false;
    adiq::EditorStartupPolicy startupPolicy;
    juce::VBlankAttachment rangeAnimation;

    explicit Impl(ADIQAudioProcessorEditor& owner, ADIQAudioProcessor& engine, std::function<double()> outputWheelClock)
        : editor(owner), processor(engine)
    {
        if (outputWheelClock) output.slider.wheelClock = std::move(outputWheelClock);
        for (int i = 0; i < fftSize; ++i)
            spectrumWindow[static_cast<size_t>(i)] = 0.5f - 0.5f * std::cos(2.0f * pi * static_cast<float>(i) / fftSize);
        initialiseRendererDiagnostics();
        editor.setLookAndFeel(&look);
        editor.addAndMakeVisible(graph);
        editor.addAndMakeVisible(piano);
        editor.addAndMakeVisible(bandPanel);
        bandPanel.setName("Band controls");
        for (auto* component : std::initializer_list<juce::Component*>{ &frequency, &gain, &quality, &dynamicRange,
                                 &shape, &slope, &routing, &bypass, &dynamic, &spectral, &solo, &remove, &advanced, &previous, &next, &bandLabel,
                                 &threshold, &attack, &release, &density })
            bandPanel.addAndMakeVisible(component);
        for (auto* component : std::initializer_list<juce::Component*>{ &presets, &save, &load, &undo, &redo, &compare, &copy,
                                 &mode, &resolution, &analyzer, &globalBypass, &globalSettings, &message, &output, &polarity, &autoGain, &midiLearn })
            editor.addAndMakeVisible(component);
        for (auto* button : { &presets, &save, &load, &undo, &redo, &compare, &copy })
        {
            button->setWantsKeyboardFocus(false);
            button->setMouseClickGrabsKeyboardFocus(false);
        }
        editor.addAndMakeVisible(nodeOverlay);
        editor.addChildComponent(infoCard);
        bandLabel.setJustificationType(juce::Justification::centred);
        bandLabel.setFont(juce::FontOptions(11.0f));
        message.setColour(juce::Label::textColourId, muted);
        message.setFont(juce::FontOptions(11.0f));
        presets.setTitle("Preset browser");
        for (auto* first : { &save, &undo, &compare }) first->setConnectedEdges(juce::Button::ConnectedOnRight);
        for (auto* last : { &load, &redo, &copy }) last->setConnectedEdges(juce::Button::ConnectedOnLeft);
        previous.setConnectedEdges(juce::Button::ConnectedOnRight);
        next.setConnectedEdges(juce::Button::ConnectedOnLeft);
        bandLabel.setColour(juce::Label::backgroundColourId, background);
        presets.setTooltip("Browse user presets or restore Init. Preset loads can be undone.");
        save.onClick = [this] { chooseFile(true); };
        load.onClick = [this] { chooseFile(false); };
        presets.onClick = [this] { presetMenu(); };
        undo.onClick = [this] { navigateHistory(false); };
        redo.onClick = [this] { navigateHistory(true); };
        compare.onClick = [this]
        {
            auto current = ADIQPresetStore::capture(processor, presetName);
            applyPreset(alternate);
            alternate = std::move(current);
            showingB = !showingB;
            compare.setButtonText(showingB ? "B / A" : "A / B");
            copy.setButtonText(showingB ? "B > A" : "A > B");
        };
        copy.onClick = [this] { alternate = ADIQPresetStore::capture(processor, presetName); message.setText("Copied current comparison slot", juce::dontSendNotification); };
        alternate = ADIQPresetStore::capture(processor, "Init");
        configureChoice(shape, "filter_type", { "Bell", "Low shelf", "High cut", "High shelf", "Low cut", "Notch", "Band pass", "Tilt shelf", "Flat tilt", "All pass", "Flat gain" });
        slope.addItemList({ "0 dB/oct", "6 dB/oct", "12 dB/oct", "18 dB/oct", "24 dB/oct", "30 dB/oct", "36 dB/oct", "48 dB/oct", "72 dB/oct", "96 dB/oct" }, 1);
        slope.setEditableText(true);
        slope.setTooltip("Choose a slope or type a fractional dB/oct value for cuts. Shift-wheel on a cut node adjusts continuously.");
        slope.onChange = [this]
        {
            if (syncing || active() < 0) return;
            const auto text = slope.getText().trim();
            if (text.isEmpty() || (!juce::CharacterFunctions::isDigit(text[0]) && text[0] != '.')) { refresh(); return; }
            setSlope(juce::jlimit(0.0f, 96.0f, text.getFloatValue()));
        };
        configureChoice(routing, "lr_mode", { "Stereo", "Left", "Right", "Mid", "Side" });
        configureChoice(mode, "total_filter_structure", zlp::PFilterStructure::kChoices, false);
        configureChoice(resolution, "spectral_resolution", { "Spectral: Low", "Spectral: Medium", "Spectral: High" }, false);
        resolution.setTitle("Spectral resolution");
        shape.setTitle("Band shape"); slope.setTitle("Band slope"); routing.setTitle("Band routing"); mode.setTitle("Processing mode");
        rangeAnimation = juce::VBlankAttachment(&editor, [this](double timestamp)
        {
            const auto elapsed = lastRangeFrame > 0.0 ? timestamp - lastRangeFrame : 1.0 / 60.0;
            lastRangeFrame = timestamp;
            advanceDisplayRange(elapsed);
        });
        midiLearn.setTooltip("Map an incoming MIDI controller to a parameter. Route MIDI into the effect in your host.");
        midiLearn.onClick = [this] { showMidiLearnMenu(); };
        bypass.onClick = [this] { changeSelection("filter_status", value("filter_status", active()) > 1.5f ? 1.0f : 2.0f); };
        dynamic.onClick = [this] { toggleDynamic(); };
        spectral.onClick = [this] { toggleSpectral(); };
        polarity.onClick = [this] { change("total_phase_flip", -1, value("total_phase_flip") > 0.5f ? 0.0f : 1.0f); };
        autoGain.onClick = [this] { change("total_auto_gain", -1, value("total_auto_gain") > 0.5f ? 0.0f : 1.0f); };
        spectral.setTooltip("Per-frequency dynamics for bell and shelf bands. Adds the selected spectral processing latency.");
        remove.onClick = [this] { deleteSelection(); };
        solo.onStateChange = [this]
        {
            processor.getController().setSoloWholeIdx(solo.isDown() && active() >= 0 ? static_cast<size_t>(active()) : 2 * zlp::kBandNum);
            graph.repaint();
        };
        solo.setTooltip("Hold to audition the selected frequency region");
        advanced.onClick = [this] { advancedPanel(false); };
        globalSettings.onClick = [this] { advancedPanel(true); };
        previous.onClick = [this] { stepSelection(-1); };
        next.onClick = [this] { stepSelection(1); };
        analyzer.onChoose = [this](int index)
        {
            if (static_cast<int>(value("analyzer_mode")) != index)
                change("analyzer_mode", -1, static_cast<float>(index));
        };
        globalBypass.onClick = [this] { change("total_bypass", -1, value("total_bypass") > 0.5f ? 0.0f : 1.0f); };
        globalBypass.setTitle("Global bypass");
        globalBypass.setTooltip("Bypass On passes audio without equalization; Bypass Off processes audio.");
        processor.setSpectrumEnabled(value("analyzer_mode") > 0.5f);
        processor.setSpectralDisplayEnabled(true);
        refresh();
        startTimerHz(30);
    }

    ~Impl() override
    {
        stopTimer();
        infoCard.cancel();
        graph.trace("editor_closed");
        logRenderer("editor closed; " + lastRendererState);
        processor.setSpectrumEnabled(false);
        processor.setSpectralDisplayEnabled(false);
        processor.getController().setSoloWholeIdx(2 * zlp::kBandNum);
        editor.setLookAndFeel(nullptr);
    }

    void logRenderer(const juce::String& text)
    {
        if (rendererLogAvailable)
            rendererLogAvailable = rendererLogFile.appendText(juce::Time::getCurrentTime().toISO8601(true) + " " + text + "\n");
    }

    void initialiseRendererDiagnostics()
    {
        rendererOverrideValue = juce::SystemStats::getEnvironmentVariable("ADI_Q_RENDERER", {});
        requestedRenderer = adiq::rendererChoiceFromEnvironment(rendererOverrideValue);
        updateRenderer();
    }

    void startRendererDiagnostics()
    {
        if (!startupPolicy.startRendererLog(editor.getPeer() != nullptr)) return;
        const auto directory = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("ADI").getChildFile("ADI-Q").getChildFile("Logs");
        rendererLogFile = directory.getChildFile("renderer-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S")
            + "-" + juce::Uuid().toString() + ".log");
        rendererLogAvailable = directory.createDirectory().wasOk();
        logRenderer("editor opened; ADI-Q " + juce::String(JucePlugin_VersionString) + "; " + juce::SystemStats::getJUCEVersion() + "; requested="
            + adiq::rendererChoiceName(requestedRenderer) + "; ADI_Q_RENDERER=" + rendererOverrideValue
            + (adiq::validRendererEnvironment(rendererOverrideValue) ? juce::String() : " (invalid; using Automatic)"));
       #if ADI_Q_UI_TIMING
        logRenderer("variant=timing; timing=" + juce::String(timing.enabled() ? "enabled" : "disabled")
            + "; timing_log=" + timing.path());
       #endif
    }

    bool updateInitialKeyboardFocus()
    {
        if (startupPolicy.isKeyboardFocusHandled()) return true;
        auto* peer = editor.getPeer();
        if (peer == nullptr || !editor.isShowing()) return true;
       #if JUCE_WINDOWS
        const auto window = static_cast<HWND>(peer->getNativeHandle());
        const auto foreground = GetForegroundWindow();
        const bool windowForeground = window != nullptr && foreground != nullptr
            && GetAncestor(window, GA_ROOT) == GetAncestor(foreground, GA_ROOT);
       #else
        const bool windowForeground = juce::Process::isForegroundProcess();
       #endif
        if (!startupPolicy.requestKeyboardFocus(true, true, windowForeground, editor.hasKeyboardFocus(true),
                juce::ModifierKeys::getCurrentModifiersRealtime().isAnyMouseButtonDown(),
                editor.isCurrentlyBlockedByAnotherModalComponent())) return true;
        const juce::Component::SafePointer<ADIQAudioProcessorEditor> safe(&editor);
        editor.grabKeyboardFocus();
        return safe != nullptr;
    }

    void updateRenderer(bool applyRequest = false)
    {
        if (updatingRenderer) return;
        const juce::ScopedValueSetter<bool> updating(updatingRenderer, true);
        auto* peer = editor.getPeer();
        if (peer == nullptr)
        {
            if (rendererPeerId == 0 && lastRendererState.isNotEmpty() && !applyRequest) return;
            rendererPeerId = 0;
            observedRendererIndex = -1;
            automaticRenderer.clear();
            rendererStatus = "Active: no editor peer (request pending)";
            const auto state = "peer=none; requested=" + adiq::rendererChoiceName(requestedRenderer) + "; actual=none; available=[]";
            if (state != lastRendererState) { logRenderer(state); lastRendererState = state; }
            return;
        }
        startRendererDiagnostics();
        const auto peerId = peer->getUniqueID();
        if (!applyRequest && rendererPeerId == peerId && observedRendererIndex == peer->getCurrentRenderingEngine()) return;
        const auto engines = peer->getAvailableRenderingEngines();
        if (rendererPeerId != peerId)
        {
            rendererPeerId = peerId;
            automaticRenderer = adiq::rendererEngineName(engines, peer->getCurrentRenderingEngine());
            applyRequest = true;
        }
        const auto requestedIndex = adiq::rendererEngineIndex(requestedRenderer, engines, automaticRenderer);
        bool supported = requestedIndex >= 0;
       #if ! JUCE_WINDOWS
        supported = supported && requestedRenderer == adiq::RendererChoice::automatic;
       #endif
        if (applyRequest && supported && peer->getCurrentRenderingEngine() != requestedIndex)
        {
            peer->setCurrentRenderingEngine(requestedIndex);
            editor.repaint();
        }
        const auto actualIndex = peer->getCurrentRenderingEngine();
        observedRendererIndex = actualIndex;
        const auto actual = adiq::rendererEngineName(engines, actualIndex);
        rendererStatus = "Active: " + adiq::rendererDisplayName(actual);
        if (!supported) rendererStatus += " - requested engine unavailable";
        else if (actualIndex != requestedIndex) rendererStatus += " - request not active";
        const auto state = "peer=" + juce::String(peerId) + "; requested=" + adiq::rendererChoiceName(requestedRenderer)
            + "; actual=" + actual + "; index=" + juce::String(actualIndex) + "; initial=" + automaticRenderer
            + "; available=[" + engines.joinIntoString(", ") + "]; status=" + rendererStatus;
        if (state != lastRendererState) { logRenderer(state); lastRendererState = state; }
    }

    void selectRenderer(adiq::RendererChoice choice)
    {
        requestedRenderer = choice;
        updateRenderer(true);
    }

    void showMidiLearnMenu()
    {
        juce::PopupMenu menu;
        const auto band = active();
        menu.addSectionHeader("Learn the next MIDI CC");
        menu.addItem(1, "Band frequency", band >= 0);
        menu.addItem(2, "Band gain", band >= 0 && hasGainControl(static_cast<int>(value("filter_type", band))));
        menu.addItem(3, "Band Q", band >= 0);
        menu.addItem(4, "Output gain");
        menu.addSeparator();
        menu.addItem(5, "Cancel learning", processor.midiLearnParameter() >= 0);
        menu.addItem(6, "Clear MIDI mappings");
        juce::PopupMenu mapped;
        for (int controller = 0; controller < 128; ++controller)
        {
            const auto target = processor.midiMappingForController(controller);
            if (target >= 0 && target < processor.getParameters().size())
                mapped.addItem(1000 + controller, "CC " + juce::String(controller) + " : "
                    + processor.getParameters()[target]->getName(64), false);
        }
        if (mapped.getNumItems() > 0) menu.addSubMenu("Current mappings", mapped);
        juce::Component::SafePointer<ADIQAudioProcessorEditor> safe(&editor);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(midiLearn).withDeletionCheck(editor),
            [safe, band](int result)
            {
                if (!safe) return;
                auto& ui = *safe->impl;
                if (result >= 1 && result <= 3 && band >= 0 && ui.value("filter_status", band) > 0.5f)
                {
                    const auto base = result == 1 ? "freq" : result == 2 ? "gain" : "q";
                    ui.processor.armMidiLearn(ADIQAudioProcessor::bandParameterId(base, static_cast<size_t>(band)));
                }
                else if (result == 4) ui.processor.armMidiLearn("total_output_gain");
                else if (result == 5) ui.processor.cancelMidiLearn();
                else if (result == 6) ui.processor.clearMidiMappings();
                ui.refresh();
            });
    }

    int active() const { return selected.contains(currentBand) ? currentBand : selected.empty() ? -1 : *selected.begin(); }
    juce::RangedAudioParameter* parameter(const juce::String& base, int index = -1) const
    { return processor.parameters.getParameter(index < 0 ? base : ADIQAudioProcessor::bandParameterId(base, static_cast<size_t>(index))); }
    float value(const juce::String& base, int index = -1) const
    { const auto* item = parameter(base, index); return item == nullptr ? 0.0f : item->convertFrom0to1(item->getValue()); }

    void change(const juce::String& base, int index, float target)
    { if (auto* item = parameter(base, index)) processor.history.setValue(*item, target); refresh(); graph.updateCurves(); graph.repaint(); }

    void changeSelection(const juce::String& base, float target)
    {
        std::vector<juce::RangedAudioParameter*> parameters;
        for (int index : selected) parameters.push_back(parameter(base, index));
        auto transaction = processor.history.begin("Adjust selected bands", parameters);
        for (auto* item : parameters) transaction->setValue(*item, target);
        transaction.reset(); refresh(); graph.updateCurves(); graph.repaint();
    }

    void configureChoice(juce::ComboBox& control, const juce::String& base, const juce::StringArray& names, bool band = true)
    {
        control.addItemList(names, 1);
        if (base == "filter_type")
        {
            control.getRootMenu()->clear();
            adiq::addChoiceItems(*control.getRootMenu(), names, 1, 0, true, ink);
        }
        control.onChange = [this, &control, base, band]
        {
            if (syncing || control.getSelectedId() == 0) return;
            if (band) changeSelection(base, static_cast<float>(control.getSelectedId() - 1));
            else change(base, -1, static_cast<float>(control.getSelectedId() - 1));
        };
    }

    bool usesSpectralSlope(int index) const
    {
        const auto shapeValue = static_cast<int>(value("filter_type", index));
        return value("spectral_on", index) > 0.5f && (shapeValue == 0 || shapeValue == 1 || shapeValue == 3);
    }

    float effectiveSlope(int index) const
    {
        const auto custom = value("slope", index);
        const auto shapeValue = static_cast<int>(value("filter_type", index));
        if (custom >= 0 && (shapeValue == 2 || shapeValue == 4)) return custom;
        auto order = static_cast<int>(zlp::POrder::kOrderArray[static_cast<size_t>(value("order", index))]);
        if (usesSpectralSlope(index))
            order = adiq::spectralOrder(order, static_cast<int>(value("spectral_slope", index)));
        return 6.0f * static_cast<float>(order);
    }

    void setSlopeValue(ParameterHistory::Gesture& transaction, int index, float target)
    {
        const auto shapeValue = static_cast<int>(value("filter_type", index));
        if (shapeValue == 2 || shapeValue == 4)
        {
            transaction.setValue(*parameter("slope", index), target);
            return;
        }
        if (usesSpectralSlope(index))
        {
            const int choice = target == 18.0f ? 1 : target == 30.0f ? 2 : 0;
            transaction.setValue(*parameter("spectral_slope", index), static_cast<float>(choice));
            if (choice != 0) return;
        }
        int discrete = -1;
        for (size_t choice = 0; choice < zlp::POrder::kOrderArray.size(); ++choice)
            if (std::abs(target - 6.0f * static_cast<float>(zlp::POrder::kOrderArray[choice])) < 0.01f) discrete = static_cast<int>(choice);
        if (discrete >= 0)
        {
            transaction.setValue(*parameter("order", index), static_cast<float>(discrete));
            transaction.setValue(*parameter("slope", index), -1.0f);
        }
        else if (shapeValue == 2 || shapeValue == 4)
            transaction.setValue(*parameter("slope", index), target);
    }

    void setSlope(float target)
    {
        std::vector<juce::RangedAudioParameter*> parameters;
        for (const auto index : selected)
            for (const auto* base : { "order", "slope", "spectral_slope" }) parameters.push_back(parameter(base, index));
        auto transaction = processor.history.begin("Adjust slope", parameters);
        for (const auto index : selected) setSlopeValue(*transaction, index, target);
        transaction.reset(); refresh(); graph.updateCurves(); graph.repaint();
    }

    void toggleDynamic()
    {
        const bool enabled = value("dynamic_on", active()) < 0.5f;
        std::vector<juce::RangedAudioParameter*> parameters;
        for (const auto index : selected)
            parameters.push_back(parameter("dynamic_on", index));
        auto transaction = processor.history.begin("Toggle dynamics", parameters);
        for (const auto index : selected)
            transaction->setValue(*parameter("dynamic_on", index), enabled ? 1.0f : 0.0f);
        transaction.reset(); refresh(); layout(); graph.repaint();
    }

    void toggleSpectral()
    {
        const bool enabled = value("spectral_on", active()) < 0.5f;
        std::vector<juce::RangedAudioParameter*> parameters;
        for (const auto index : selected)
        {
            const auto shapeValue = static_cast<int>(value("filter_type", index));
            if (shapeValue == 0 || shapeValue == 1 || shapeValue == 3)
                parameters.push_back(parameter("spectral_on", index));
        }
        auto transaction = processor.history.begin("Toggle spectral mode", parameters);
        for (const auto index : selected)
        {
            const auto shapeValue = static_cast<int>(value("filter_type", index));
            if (shapeValue != 0 && shapeValue != 1 && shapeValue != 3) continue;
            transaction->setValue(*parameter("spectral_on", index), enabled ? 1.0f : 0.0f);
        }
        transaction.reset(); refresh(); graph.updateCurves(); graph.repaint();
    }

    int createBand(float frequencyValue, float gainValue, juce::Point<float> position, bool dynamicBand, bool spectralBand = false)
    {
        int index = -1;
        for (int candidate = 0; candidate < bandCount; ++candidate)
            if (value("filter_status", candidate) < 0.5f) { index = candidate; break; }
        if (index < 0) { message.setText("All 24 bands are in use", juce::dontSendNotification); return -1; }
        std::vector<juce::RangedAudioParameter*> parameters;
        const auto& allParameters = processor.getParameters();
        for (int offset = 0; offset < 25; ++offset)
            parameters.push_back(dynamic_cast<juce::RangedAudioParameter*>(allParameters[9 + index * 25 + offset]));
        for (int offset = 0; offset < 5; ++offset)
            parameters.push_back(dynamic_cast<juce::RangedAudioParameter*>(allParameters[adiq::legacyParameterCount + index * 5 + offset]));
        parameters.push_back(parameter("spectral_slope", index));
        parameters.push_back(parameter("spectral_key", index));
        auto transaction = processor.history.begin("Add band", parameters);
        for (auto* item : parameters)
            transaction->setValue(*item, item->convertFrom0to1(item->getDefaultValue()));
        int shapeValue = 0;
        if (position.x < graph.plot().getX() + 34) shapeValue = gainValue < -displayRange * 0.4f ? 4 : 1;
        else if (position.x > graph.plot().getRight() - 34) shapeValue = gainValue < -displayRange * 0.4f ? 2 : 3;
        else if (gainValue < -displayRange * 0.88f) shapeValue = 5;
        if (spectralBand && shapeValue != 1 && shapeValue != 3) shapeValue = 0;
        transaction->setValue(*parameter("filter_status", index), 2);
        transaction->setValue(*parameter("filter_type", index), static_cast<float>(shapeValue));
        transaction->setValue(*parameter("order", index), 1);
        transaction->setValue(*parameter("slope", index), -1);
        transaction->setValue(*parameter("freq", index), juce::jlimit(10.0f, 30000.0f, frequencyValue));
        transaction->setValue(*parameter("gain", index), juce::jlimit(-30.0f, 30.0f, gainValue));
        transaction->setValue(*parameter("target_gain", index), juce::jlimit(-30.0f, 30.0f, gainValue + (dynamicBand ? -3.0f : 0.0f)));
        transaction->setValue(*parameter("q", index), 1.0f);
        transaction->setValue(*parameter("dynamic_on", index), dynamicBand ? 1.0f : 0.0f);
        transaction->setValue(*parameter("lr_mode", index), 0);
        transaction->setValue(*parameter("spectral_on", index), spectralBand ? 1.0f : 0.0f);
        transaction->setValue(*parameter("spectral_density", index), 50.0f);
        transaction->setValue(*parameter("spectral_tilt", index), 1.0f);
        transaction->setValue(*parameter("spectral_auto", index), 1.0f);
        transaction.reset();
        selected = { index }; currentBand = index; selectionChanged(); graph.updateCurves(); graph.repaint();
        return index;
    }

    void deleteSelection()
    {
        changeSelection("filter_status", 0);
        selected.clear(); currentBand = -1; selectionChanged();
    }

    void stepSelection(int direction)
    {
        std::vector<int> bands;
        for (int index = 0; index < bandCount; ++index) if (value("filter_status", index) > 0.5f) bands.push_back(index);
        std::sort(bands.begin(), bands.end(), [this](int first, int second) { return value("freq", first) < value("freq", second); });
        if (bands.empty()) return;
        auto found = std::find(bands.begin(), bands.end(), active());
        int position = found == bands.end() ? 0 : static_cast<int>(std::distance(bands.begin(), found));
        position = (position + direction + static_cast<int>(bands.size())) % static_cast<int>(bands.size());
        currentBand = bands[static_cast<size_t>(position)]; selected = { currentBand }; selectionChanged();
    }

    void selectionChanged() { processor.history.flushPendingGesture(); refresh(); layout(); graph.repaint(); }

    float displayExtent() const
    {
        float extent = 0.0f;
        for (int index = 0; index < bandCount; ++index)
        {
            if (value("filter_status", index) < 1.5f) continue;
            const auto type = static_cast<int>(value("filter_type", index));
            const auto nodeGain = adiq::nodeDisplayGain(type, value("gain", index), value("q", index), effectiveSlope(index));
            extent = std::max(extent, adiq::displayRangePeak(nodeGain, value("target_gain", index),
                hasGainControl(type) && value("dynamic_on", index) > 0.5f));
        }
        return extent;
    }

    void adjustDisplayRange(bool)
    {
        automaticRange.advance(displayExtent(), 0.0);
    }

    void advanceDisplayRange(double elapsedSeconds)
    {
        const auto nextRange = automaticRange.advance(displayExtent(), elapsedSeconds);
        if (nextRange == displayRange) return;
        displayRange = nextRange;
        updateInfoCard(); graph.repaint(); nodeOverlay.repaint();
    }

    void updateInfoCard()
    {
        const auto selectedIndex = active();
        const bool newSelection = selectedIndex != infoCard.lastSelectedIndex;
        if (newSelection && selectedIndex != infoCard.index) infoCard.wheelUntil = 0.0;
        if (infoCard.pinned()) { infoCard.retain(); infoCard.refresh(); return; }
        infoCard.lastSelectedIndex = selectedIndex;
        const auto hovered = graph.hasHover ? graph.hit(graph.hover) : -1;
        const auto now = juce::Time::getMillisecondCounterHiRes();
        const bool dragging = graph.dragging && graph.downBand >= 0;
        const bool pointerAtCard = infoCard.isVisible() && infoCard.index >= 0 && (infoCard.pointerInside || (graph.hasHover
            && adiq::nodeReadoutBridgeContains(graph.getLocalArea(&infoCard, infoCard.getLocalBounds()).toFloat(),
                graph.node(infoCard.index), graph.hover)));
        if (dragging || hovered >= 0 || pointerAtCard || (newSelection && selectedIndex >= 0)) infoCard.retain();
        const auto opacity = adiq::nodeReadoutOpacity(now, infoCard.hoverUntil);
        const auto index = dragging ? graph.downBand : hovered >= 0 ? hovered
            : newSelection && selectedIndex >= 0 ? selectedIndex : infoCard.index;
        if (index < 0 || value("filter_status", index) < 0.5f) { infoCard.index = -1; infoCard.setVisible(false); return; }
        infoCard.index = index;
        if (opacity <= 0.0f) { infoCard.setVisible(false); return; }
        const auto anchor = graph.node(index);
        const auto available = graph.plot().withTop(42.0f - static_cast<float>(graph.getY()));
        const auto placement = adiq::nodeReadoutPlacement(anchor, available,
            anchor.y > graph.yFor(0.0f), 174.0f, 76.0f, 76.0f, true);
        infoCard.setBounds(placement.bounds.translated(static_cast<float>(graph.getX()), static_cast<float>(graph.getY())).toNearestInt());
        infoCard.setAlpha(opacity); infoCard.setVisible(true); infoCard.refresh();
    }

    void navigateHistory(bool forward)
    {
        // A history command supersedes typed card text before it can commit on focus loss.
        infoCard.finishEdit(false);
        if (forward) processor.history.redo(); else processor.history.undo();
        refresh(); graph.updateCurves(); graph.repaint();
    }

    bool historyKeyPressed(const juce::KeyPress& key)
    {
        if (!command(key.getModifiers())) return false;
        if (key.getKeyCode() == 'z' || key.getKeyCode() == 'Z')
        { navigateHistory(key.getModifiers().isShiftDown()); return true; }
        if (key.getKeyCode() == 'y' || key.getKeyCode() == 'Y')
        { navigateHistory(true); return true; }
        return false;
    }

    void refresh()
    {
        syncing = true;
        midiLearn.setButtonText(processor.midiLearnParameter() >= 0 ? "Move MIDI CC..." : "MIDI Learn");
        for (auto iterator = selected.begin(); iterator != selected.end();)
            if (value("filter_status", *iterator) < 0.5f) iterator = selected.erase(iterator); else ++iterator;
        for (auto* control : { &frequency, &gain, &quality, &dynamicRange, &output, &threshold, &attack, &release, &density }) control->refresh();
        bandPanel.setVisible(active() >= 0 && !detailsPanel);
        piano.repaint();
        const auto index = std::max(0, active());
        const auto bandAccent = bandColour(index);
        for (auto* control : { &frequency, &gain, &quality, &dynamicRange })
            if (control->slider.findColour(juce::Slider::rotarySliderFillColourId) != bandAccent)
                control->slider.setColour(juce::Slider::rotarySliderFillColourId, bandAccent);
        const auto commonShape = commonSelectionValue("filter_type");
        shape.setSelectedId(commonShape ? static_cast<int>(*commonShape) + 1 : 0, juce::dontSendNotification);
        shape.setTextWhenNothingSelected(selected.size() > 1 ? "Mixed" : "Shape");
        slope.setText(juce::String(effectiveSlope(index), 2).trimCharactersAtEnd("0").trimCharactersAtEnd(".") + " dB/oct", juce::dontSendNotification);
        const auto commonRoute = commonSelectionValue("lr_mode");
        routing.setSelectedId(commonRoute ? static_cast<int>(*commonRoute) + 1 : 0, juce::dontSendNotification);
        routing.setTextWhenNothingSelected(selected.size() > 1 ? "Mixed" : "Stereo");
        if (selected.size() > 1 && !commonSelectionValue("slope")) slope.setText("Mixed", juce::dontSendNotification);
        mode.setSelectedId(static_cast<int>(value("total_filter_structure")) + 1, juce::dontSendNotification);
        resolution.setSelectedId(static_cast<int>(value("spectral_resolution")) + 1, juce::dontSendNotification);
        bool hasSpectral = false;
        for (int band = 0; band < bandCount; ++band)
        {
            const auto type = static_cast<int>(value("filter_type", band));
            hasSpectral = hasSpectral || (value("spectral_on", band) > 0.5f && value("filter_status", band) > 0.5f
                && (type == 0 || type == 1 || type == 3));
        }
        resolution.setVisible(hasSpectral);
        bypass.setButtonText(value("filter_status", index) > 1.5f ? "Active" : "Bypassed");
        bypass.setToggleState(value("filter_status", index) > 1.5f, juce::dontSendNotification);
        dynamic.setToggleState(value("dynamic_on", index) > 0.5f, juce::dontSendNotification);
        spectral.setToggleState(value("spectral_on", index) > 0.5f, juce::dontSendNotification);
        const auto shapeValue = static_cast<int>(value("filter_type", index));
        spectral.setEnabled(shapeValue == 0 || shapeValue == 1 || shapeValue == 3);
        const auto cut = shapeValue == 2 || shapeValue == 4;
        slope.setEditableText(cut);
        slope.setItemEnabled(1, cut);
        const bool acceptsOddSlope = std::all_of(selected.begin(), selected.end(), [this](int bandIndex)
        {
            const auto type = static_cast<int>(value("filter_type", bandIndex));
            return type == 2 || type == 4 || usesSpectralSlope(bandIndex);
        });
        for (const auto choice : { 4, 6 }) slope.setItemEnabled(choice, acceptsOddSlope);
        globalBypass.setButtonText(value("total_bypass") > 0.5f ? "Bypass: On" : "Bypass: Off");
        globalBypass.setToggleState(value("total_bypass") > 0.5f, juce::dontSendNotification);
        const int analyzerMode = static_cast<int>(value("analyzer_mode"));
        spectrumOn = analyzerMode != 0;
        processor.setSpectrumEnabled(spectrumOn);
        analyzer.select(analyzerMode);
        polarity.setToggleState(value("total_phase_flip") > 0.5f, juce::dontSendNotification);
        autoGain.setToggleState(value("total_auto_gain") > 0.5f, juce::dontSendNotification);
        const bool showDynamics = active() >= 0 && value("dynamic_on", index) > 0.5f;
        const bool resizedDynamics = threshold.isVisible() != showDynamics;
        for (auto* control : { &threshold, &attack, &release, &density }) control->setVisible(showDynamics);
        density.setEnabled(value("spectral_on", index) > 0.5f);
        threshold.setEnabled(value("spectral_on", index) < 0.5f || value("spectral_auto", index) < 0.5f);
        bandLabel.setText(selected.size() > 1 ? juce::String(static_cast<int>(selected.size())) + " bands" : "Band " + juce::String(index + 1), juce::dontSendNotification);
        undo.setEnabled(processor.history.canUndo()); redo.setEnabled(processor.history.canRedo());
        undo.setTooltip(processor.history.undoDescription()); redo.setTooltip(processor.history.redoDescription());
        presets.setButtonText(presetName);
        syncing = false;
        if (resizedDynamics) layout();
        updateInfoCard();
        positionBandPanel();
    }

    void positionBandPanel()
    {
        // Never move a control under a held knob, active text editor or open popup.
        auto* focus = juce::Component::getCurrentlyFocusedComponent();
        const bool panelGesture = frequency.gesture || gain.gesture || quality.gesture || dynamicRange.gesture
            || threshold.gesture || attack.gesture || release.gesture || density.gesture;
        const bool editingPanel = !graph.dragging && (panelGesture || bandPanel.isMouseOver(true)
            || (focus && bandPanel.isParentOf(focus)) || shape.isPopupActive() || slope.isPopupActive() || routing.isPopupActive());
        const auto area = graph.plot().translated(static_cast<float>(graph.getX()), static_cast<float>(graph.getY())).toNearestInt();
        const auto index = active();
        const auto anchor = index >= 0 ? graph.node(index).toInt() + graph.getPosition() : area.getCentre();
        const auto cardAvoid = infoCard.isVisible() && infoCard.index == index ? infoCard.getBounds() : juce::Rectangle<int>();
        std::array<juce::Rectangle<int>, bandCount> visibleNodes;
        size_t visibleCount = 0;
        for (int band = 0; band < bandCount; ++band)
        {
            if (value("filter_status", band) < 0.5f) continue;
            const auto point = graph.node(band).toInt() + graph.getPosition();
            visibleNodes[visibleCount++] = { point.x - 20, point.y - 20, 40, 40 };
        }
        const auto nodeBounds = std::span<const juce::Rectangle<int>>(visibleNodes.data(), visibleCount);
        if (!editingPanel || !area.contains(bandPanel.getBounds()))
        {
            // Reserve only the optional row's floating footprint, never graph space.
            const auto footprint = adiq::floatingBandPanelBounds(area, { bandPanel.getWidth(), 166 }, anchor,
                bandPanel.getBounds().withHeight(166), graph.dragging, cardAvoid, nodeBounds);
            bandPanel.setTopLeftPosition(footprint.getPosition());
        }
        if (detailsPanel)
        {
            const bool editingDetails = !graph.dragging && ((detailsInteracting && detailsInteracting())
                || detailsPanel->isMouseOver(true) || (focus && detailsPanel->isParentOf(focus)));
            if (!editingDetails || !area.contains(detailsPanel->getBounds()))
                detailsPanel->setBounds(adiq::floatingBandPanelBounds(area,
                    { std::min(editor.getWidth() - 48, 800), 148 }, anchor, detailsPanel->getBounds(), graph.dragging, cardAvoid, nodeBounds));
            detailsPanel->toFront(false);
        }
        bandPanel.toFront(false);
        infoCard.toFront(false);
    }

    void layout()
    {
        const int width = editor.getWidth(), height = editor.getHeight();
        graph.setBounds(0, 54, width, height - 132);
        piano.setBounds(0, graph.getY() + static_cast<int>(graph.plot().getBottom()) + 16, width, 22);
        nodeOverlay.setBounds(graph.getBounds());
        int horizontal = 170;
        presets.setBounds(horizontal, 13, std::max(140, width - 704), 28); horizontal = presets.getRight() + 8;
        for (auto* button : { &save, &load, &undo, &redo, &compare, &copy }) {
            button->setBounds(horizontal, 13, 69, 28);
            horizontal += button->isConnectedOnRight() ? 69 : 75;
        }
        midiLearn.setBounds(20, height - 70, 112, 22);
        mode.setBounds(20, height - 40, 174, 27);
        analyzer.setBounds(203, height - 40, 200, 27);
        globalBypass.setBounds(412, height - 40, 96, 27);
        globalSettings.setBounds(517, height - 40, 80, 27);
        resolution.setBounds(606, height - 40, std::min(126, width - 790), 27);
        message.setBounds(745, height - 40, std::max(0, width - 930), 27);
        output.setBounds(width - 180, height - 68, 85, 64);
        output.label.setVisible(false);
        output.slider.setBounds(output.getLocalBounds());
        output.slider.setTooltip("Output gain");
        polarity.setBounds(width - 87, height - 64, 75, 24);
        autoGain.setBounds(width - 87, height - 34, 75, 24);
        const int cardWidth = std::min(width - 48, 660);
        bandPanel.setSize(cardWidth, threshold.isVisible() ? 166 : 116);
        shape.setBounds(12, 9, 112, 22); slope.setBounds(12, 35, 112, 22); routing.setBounds(12, 61, 112, 22);
        bypass.setBounds(12, 89, 54, 20); solo.setBounds(70, 89, 54, 20);
        const int knobWidth = (cardWidth - 260) / 4;
        int knobX = 134;
        for (auto* control : { &frequency, &gain, &quality, &dynamicRange }) { control->setBounds(knobX, 9, knobWidth, 98); knobX += knobWidth; }
        int dynamicsX = 134;
        for (auto* control : { &threshold, &attack, &release, &density })
        {
            control->slider.setSliderStyle(juce::Slider::LinearHorizontal);
            control->setBounds(dynamicsX, 118, knobWidth, 44); dynamicsX += knobWidth;
        }
        const int right = cardWidth - 112;
        previous.setBounds(right, 8, 22, 22); bandLabel.setBounds(right + 22, 8, 56, 22); next.setBounds(right + 78, 8, 22, 22);
        dynamic.setBounds(right, 36, 100, 22); spectral.setBounds(right, 62, 100, 22);
        advanced.setBounds(right, 89, 48, 20); remove.setBounds(right + 52, 89, 48, 20);
        graph.updateCurves();
        updateInfoCard();
        positionBandPanel();
    }

    void paint(juce::Graphics& graphics)
    {
        graphics.fillAll(background);
        graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xff3a3b41), 0, 0, juce::Colour(0xff2c2d32), 0, 54, false));
        graphics.fillRect(0, 0, editor.getWidth(), 54);
        graphics.setColour(ink); graphics.setFont(juce::FontOptions(19.0f).withStyle("Bold"));
        graphics.drawText("ADI-Q", 23, 10, 122, 31, juce::Justification::centredLeft);
       #if ADI_Q_UI_TIMING
        graphics.setColour(muted); graphics.setFont(juce::FontOptions(9.0f));
        graphics.drawText(timing.limitReached() ? "TIMING / CAPPED" : timing.enabled() ? "TIMING / RECORDING" : "TIMING / OFF",
            24, 38, 130, 12, juce::Justification::centredLeft);
       #endif
        graphics.setColour(grid); graphics.drawHorizontalLine(53, 0, static_cast<float>(editor.getWidth()));
        graphics.drawHorizontalLine(editor.getHeight() - 78, 0, static_cast<float>(editor.getWidth()));
        graphics.setColour(muted); graphics.setFont(juce::FontOptions(10.0f));
        graphics.drawText("ANALYZER", 205, editor.getHeight() - 57, 120, 14, juce::Justification::centredLeft);
        graphics.drawText("OUTPUT", output.getX(), editor.getHeight() - 77, output.getWidth(), 12, juce::Justification::centred);
    }

    void drawSpectrum(juce::Graphics& graphics, const Graph& display)
    {
        if (!spectrumOn) return;
        const auto area = display.plot();
        const float sampleRate = static_cast<float>(spectrumRate.rate());
        for (int channel = 0; channel < 2; ++channel)
        {
            if ((static_cast<int>(value("analyzer_mode")) & (1 << channel)) == 0) continue;
            juce::Path path;
            path.startNewSubPath(area.getX(), area.getBottom());
            for (int point = 0; point < curvePoints; ++point)
            {
                const auto horizontal = area.getX() + area.getWidth() * static_cast<float>(point) / (curvePoints - 1);
                const auto bin = display.frequencyFor(horizontal) * fftSize / sampleRate;
                const auto lower = juce::jlimit(0, fftSize / 2 - 2, static_cast<int>(bin));
                const auto fraction = juce::jlimit(0.0f, 1.0f, bin - static_cast<float>(lower));
                const auto& data = spectrum[static_cast<size_t>(channel)];
                const float magnitude = data[static_cast<size_t>(lower)] * (1 - fraction) + data[static_cast<size_t>(lower + 1)] * fraction;
                const float decibels = 20.0f * std::log10(juce::jmax(1.0e-6f, magnitude));
                const float vertical = area.getBottom() - juce::jlimit(0.0f, 1.0f, (decibels + 96.0f) / 108.0f) * area.getHeight();
                path.lineTo(horizontal, bin > fftSize / 2 - 1 ? area.getBottom() : vertical);
            }
            path.lineTo(area.getRight(), area.getBottom()); path.closeSubPath();
            const auto colour = channel == 0 ? juce::Colour(0xffb8bcc6) : secondResponse;
            graphics.setGradientFill(juce::ColourGradient(colour.withAlpha(0.34f), 0, area.getY(),
                colour.withAlpha(0.03f), 0, area.getBottom(), false));
            graphics.fillPath(path);
            graphics.setColour(colour.withAlpha(channel == 0 ? 0.4f : 0.65f));
            graphics.strokePath(path, juce::PathStrokeType(1.0f));
        }
    }

    void timerCallback() override
    {
        graph.trace("timer_begin");
        const juce::Component::SafePointer<Graph> safeGraph(&graph);
        const juce::ScopeGuard timingGuard { [safeGraph] { if (safeGraph != nullptr) safeGraph->trace("timer_end"); } };
       #if ADI_Q_UI_TIMING
        if (const auto capped = timing.limitReached(); capped != observedTimingLimit)
        {
            observedTimingLimit = capped;
            editor.repaint(24, 38, 130, 12);
        }
       #endif
        updateRenderer();
        if (!updateInitialKeyboardFocus()) return;
        if (spectrumRate.configure(processor.getAtomicSampleRate()))
        {
            history = {};
            spectrum = {};
            historyPosition = sinceFFT = 0;
        }
        std::array<std::array<float, 2048>, 4> incoming;
        int received = 0, totalReceived = 0;
        do
        {
            received = processor.popStereoSpectrum(incoming[0].data(), incoming[1].data(), incoming[2].data(), incoming[3].data(),
                                                    static_cast<int>(incoming[0].size()));
            if (!spectrumRate.converting())
            {
                const int first = std::min(received, fftSize - historyPosition);
                for (std::size_t ch = 0; ch < history.size(); ++ch)
                {
                    std::copy_n(incoming[ch].data(), first, history[ch].data() + historyPosition);
                    std::copy_n(incoming[ch].data() + first, received - first, history[ch].data());
                }
                historyPosition = (historyPosition + received) % fftSize;
                sinceFFT += received;
            }
            else
                for (int sample = 0; sample < received; ++sample)
                {
                    const auto i = static_cast<std::size_t>(sample);
                    adiq::SpectrumRate::Frame frame {incoming[0][i], incoming[1][i], incoming[2][i], incoming[3][i]};
                    if (spectrumRate.process(frame))
                    {
                        for (std::size_t ch = 0; ch < history.size(); ++ch)
                            history[ch][static_cast<std::size_t>(historyPosition)] = frame[ch];
                        historyPosition = (historyPosition + 1) % fftSize;
                        ++sinceFFT;
                    }
                }
            totalReceived += received;
        } while (received > 0 && totalReceived < 32768);
        if (sinceFFT >= 1024 && spectrumOn)
        {
            sinceFFT = 0;
            std::array<std::array<float, fftSize / 2>, 2> powers {};
            std::array<float, fftSize * 2> scratch {};
            for (size_t channel = 0; channel < history.size(); ++channel)
            {
                scratch.fill(0.0f);
                for (int sample = 0; sample < fftSize; ++sample)
                    scratch[static_cast<size_t>(sample)] = history[channel][static_cast<size_t>((historyPosition + sample) % fftSize)] *
                        spectrumWindow[static_cast<size_t>(sample)];
                fft.performFrequencyOnlyForwardTransform(scratch.data());
                for (int bin = 0; bin < fftSize / 2; ++bin)
                {
                    const auto amplitude = scratch[static_cast<size_t>(bin)] * 4.0f / fftSize;
                    powers[channel / 2][static_cast<size_t>(bin)] += amplitude * amplitude * 0.5f;
                }
            }
            for (size_t source = 0; source < spectrum.size(); ++source)
                for (size_t bin = 0; bin < spectrum[source].size(); ++bin)
                    spectrum[source][bin] = std::max(std::sqrt(powers[source][bin]), spectrum[source][bin] * 0.88f);
        }
        else if (received == 0)
            for (auto& channel : spectrum) for (auto& sample : channel) sample *= 0.97f;
        refresh(); graph.updateCurves(); graph.repaint(); nodeOverlay.repaint();
    }

    void applyPreset(const ADIQPresetStore::Preset& preset)
    {
        if (const auto result = ADIQPresetStore::validate(processor, preset); result.failed())
        { message.setText(result.getErrorMessage(), juce::dontSendNotification); return; }
        std::vector<juce::RangedAudioParameter*> parameters;
        for (const auto& entry : preset.parameters) parameters.push_back(parameter(entry.id));
        auto transaction = processor.history.begin("Load " + preset.name, parameters);
        for (const auto& entry : preset.parameters) transaction->setValue(*parameter(entry.id), entry.value);
        transaction.reset();
        presetName = preset.name; selected.clear(); currentBand = -1;
        selectionChanged(); graph.updateCurves();
    }

    void presetMenu()
    {
        juce::PopupMenu menu;
        menu.addItem(1, "Init");
        menu.addSeparator();
        const auto files = ADIQPresetStore::userPresets();
        for (int index = 0; index < files.size(); ++index) menu.addItem(index + 10, files[index].getFileNameWithoutExtension());
        if (files.isEmpty()) menu.addItem(2, "No saved user presets", false);
        juce::Component::SafePointer<ADIQAudioProcessorEditor> safe(&editor);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(presets), [safe, files](int result)
        {
            if (!safe || result == 0) return;
            auto& ui = *safe->impl;
            if (result == 1) ui.applyPreset(ADIQPresetStore::factoryInit(ui.processor));
            else if (result >= 10 && result - 10 < files.size()) ui.loadFile(files[result - 10]);
        });
    }

    void loadFile(const juce::File& file)
    {
        ADIQPresetStore::Preset preset;
        const auto result = ADIQPresetStore::load(file, processor, preset);
        if (result.wasOk()) { applyPreset(preset); message.setText("Loaded " + preset.name, juce::dontSendNotification); }
        else message.setText(result.getErrorMessage(), juce::dontSendNotification);
    }

    void saveFile(const juce::File& file)
    {
        const auto preset = ADIQPresetStore::capture(processor, file.getFileNameWithoutExtension());
        const auto result = ADIQPresetStore::save(file, processor, preset);
        if (result.wasOk()) { presetName = preset.name; refresh(); message.setText("Saved " + preset.name, juce::dontSendNotification); }
        else message.setText(result.getErrorMessage(), juce::dontSendNotification);
    }

    void chooseFile(bool saving)
    {
        if (chooser != nullptr) return;
        auto directory = ADIQPresetStore::userPresetDirectory();
        if (saving && directory.createDirectory().failed()) { message.setText("Unable to create preset directory", juce::dontSendNotification); return; }
        chooser = std::make_unique<juce::FileChooser>(saving ? "Save ADI-Q preset" : "Load ADI-Q preset",
            saving ? directory.getChildFile(juce::File::createLegalFileName(presetName) + ".adi-q") : directory, "*.adi-q");
        save.setEnabled(false); load.setEnabled(false);
        juce::Component::SafePointer<ADIQAudioProcessorEditor> safe(&editor);
        chooser->launchAsync((saving ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                                     : juce::FileBrowserComponent::openMode) | juce::FileBrowserComponent::canSelectFiles,
            [safe, saving](const juce::FileChooser& dialog)
            {
                if (!safe) return;
                auto& ui = *safe->impl;
                const auto chosen = dialog.getResult();
                ui.save.setEnabled(true); ui.load.setEnabled(true);
                if (chosen != juce::File())
                {
                    if (!saving) ui.loadFile(chosen);
                    else
                    {
                        const auto destination = chosen.withFileExtension(".adi-q");
                        if (destination != chosen && destination.existsAsFile())
                            juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
                                .withTitle("Replace preset?").withMessage("A preset with this name already exists. Replace it?")
                                .withButton("Replace", 1).withButton("Cancel", 0).withAssociatedComponent(safe.getComponent()),
                                [safe, destination](int result) { if (safe && result == 1) safe->impl->saveFile(destination); });
                        else ui.saveFile(destination);
                    }
                }
                juce::MessageManager::callAsync([safe] { if (safe) safe->impl->chooser.reset(); });
            });
    }

    std::optional<float> commonSelectionValue(const juce::String& base) const
    {
        std::optional<float> common;
        for (int index : selected)
        {
            const auto candidate = base == "slope" ? effectiveSlope(index) : value(base, index);
            if (common && std::abs(*common - candidate) > 0.001f) return {};
            common = candidate;
        }
        return common;
    }

    bool allSelected(const juce::String& base, float expected) const
    {
        const auto common = commonSelectionValue(base);
        return common && std::abs(*common - expected) < 0.001f;
    }

    juce::String toggleMenuText(const juce::String& text, const juce::String& base) const
    {
        return text + (!selected.empty() && !commonSelectionValue(base) ? " (mixed)" : "");
    }

    juce::PopupMenu bandChoiceMenu(const juce::ComboBox& choice, const juce::String& base,
                                   int firstId, bool shapes = false) const
    {
        juce::StringArray names;
        for (int item = 0; item < choice.getNumItems(); ++item) names.add(choice.getItemText(item));
        const auto common = commonSelectionValue(base);
        juce::PopupMenu menu;
        adiq::addChoiceItems(menu, names, firstId, common ? std::optional<int>(static_cast<int>(*common)) : std::nullopt, shapes, ink);
        return menu;
    }

    juce::PopupMenu bandSlopeMenu() const
    {
        juce::PopupMenu menu;
        const auto common = commonSelectionValue("slope");
        if (!common) menu.addSectionHeader("Mixed selection");
        const std::array<float, 10> steps { 0, 6, 12, 18, 24, 30, 36, 48, 72, 96 };
        for (size_t item = 0; item < steps.size(); ++item)
        {
            bool enabled = !selected.empty();
            for (int index : selected)
            {
                const auto type = static_cast<int>(value("filter_type", index));
                enabled = enabled && (type == 2 || type == 4 || (item != 0 && (usesSpectralSlope(index) || (item != 3 && item != 5))));
            }
            menu.addItem(300 + static_cast<int>(item), juce::String(steps[item], 0) + " dB/oct", enabled,
                         common && std::abs(*common - steps[item]) < 0.001f);
        }
        if (common && std::none_of(steps.begin(), steps.end(), [&](float step) { return std::abs(*common - step) < 0.001f; }))
            menu.addItem(399, juce::String(*common, 1) + " dB/oct (custom)", false, true);
        return menu;
    }

    void contextMenu(int index, const juce::MouseEvent& event)
    {
        if (index >= 0 && !selected.contains(index)) { selected = { index }; currentBand = index; selectionChanged(); }
        juce::PopupMenu menu;
        menu.addItem(1, "Delete selected bands", !selected.empty());
        menu.addItem(2, toggleMenuText("Enabled", "filter_status"), !selected.empty(), allSelected("filter_status", 2));
        menu.addItem(3, toggleMenuText("Dynamics", "dynamic_on"), !selected.empty(), allSelected("dynamic_on", 1));
        menu.addItem(6, toggleMenuText("Spectral", "spectral_on"), !selected.empty(), allSelected("spectral_on", 1));
        menu.addSeparator();
        menu.addSubMenu("Shape", bandChoiceMenu(shape, "filter_type", 100, true), !selected.empty());
        menu.addSubMenu("Slope", bandSlopeMenu(), !selected.empty());
        menu.addSubMenu("Channel placement", bandChoiceMenu(routing, "lr_mode", 200), !selected.empty());
        menu.addItem(4, "Select all bands");
        menu.addItem(5, "Detailed controls", !selected.empty());
        juce::Component::SafePointer<ADIQAudioProcessorEditor> safe(&editor);
        menu.showMenuAsync(adiq::popupAtMouseEvent(graph, event, editor), [safe](int result)
        {
            if (!safe || result == 0) return;
            auto& ui = *safe->impl;
            if (result >= 300 && result < 310)
            {
                const std::array<float, 10> slopes { 0, 6, 12, 18, 24, 30, 36, 48, 72, 96 };
                ui.setSlope(slopes[static_cast<size_t>(result - 300)]);
            }
            else if (result >= 200 && result < 205) ui.changeSelection("lr_mode", static_cast<float>(result - 200));
            else if (result >= 100 && result < 111) ui.changeSelection("filter_type", static_cast<float>(result - 100));
            else if (result == 1) ui.deleteSelection();
            else if (result == 2 && ui.active() >= 0) ui.changeSelection("filter_status", ui.value("filter_status", ui.active()) > 1.5f ? 1.0f : 2.0f);
            else if (result == 3 && ui.active() >= 0) ui.toggleDynamic();
            else if (result == 4) { for (int band = 0; band < bandCount; ++band) if (ui.value("filter_status", band) > 0.5f) ui.selected.insert(band); ui.selectionChanged(); }
            else if (result == 5) ui.advancedPanel(false);
            else if (result == 6 && ui.active() >= 0) ui.toggleSpectral();
        });
    }

    struct Details final : juce::Component, private juce::Timer
    {
        juce::Component::SafePointer<ADIQAudioProcessorEditor> safe;
        std::vector<std::unique_ptr<Numeric>> numbers;
        std::vector<std::unique_ptr<juce::TextButton>> toggles;
        std::vector<std::pair<juce::String, bool>> toggleIds;
        std::vector<std::unique_ptr<juce::ComboBox>> choices;
        std::vector<int> displayedChoiceIds;
        juce::Label heading;
        juce::Label rendererLabel, rendererActive;
        juce::ComboBox renderer;
        juce::TextButton close { "Close" };
        ChoiceRow page;
        int pageIndex = 0;
        bool globals;
        int index;

        Details(Impl& owner, bool global) : safe(&owner.editor),
            page("Details page", global ? juce::StringArray{"Processing", "Interface"}
                                        : juce::StringArray{"Dynamics", "Detector / Spectral", "Options"}),
            globals(global), index(owner.active())
        {
            owner.detailsInteracting = [self = juce::Component::SafePointer<Details>(this)]
            {
                if (!self) return false;
                for (const auto& number : self->numbers)
                    if (number->gesture || number->slider.dragging) return true;
                for (const auto& choice : self->choices)
                    if (choice->isPopupActive()) return true;
                return self->renderer.isPopupActive();
            };
            setName("Detailed controls");
            setLookAndFeel(&owner.look);
            heading.setText(global ? "GLOBAL PROCESSING" : "BAND DYNAMICS & DETECTOR", juce::dontSendNotification);
            heading.setFont(juce::FontOptions(14.0f).withStyle("Bold")); addAndMakeVisible(heading);
            close.onClick = [editor = safe]
            { juce::MessageManager::callAsync([editor] { if (editor) { editor->impl->detailsPanel.reset(); editor->impl->refresh(); editor->impl->layout(); } }); };
            addAndMakeVisible(close);
            addAndMakeVisible(page);
            page.onChoose = [this](int chosen) { pageIndex = chosen; resized(); };
            auto addNumber = [&](const char* title, const char* base)
            { auto control = std::make_unique<Numeric>(owner, title, base, !global); addAndMakeVisible(*control); numbers.push_back(std::move(control)); };
            auto addToggle = [&](const char* title, const char* base)
            {
                auto button = std::make_unique<juce::TextButton>(title);
                auto* raw = button.get();
                const juce::String identifier(base);
                button->onClick = [this, identifier]
                {
                    if (!safe) return;
                    auto& ui = *safe->impl;
                    if (globals) ui.change(identifier, -1, ui.value(identifier) > 0.5f ? 0.0f : 1.0f);
                    else ui.changeSelection(identifier, ui.value(identifier, ui.active()) > 0.5f ? 0.0f : 1.0f);
                };
                raw->setToggleState(owner.value(identifier, global ? -1 : std::max(0, index)) > 0.5f, juce::dontSendNotification);
                addAndMakeVisible(*button); toggles.push_back(std::move(button)); toggleIds.emplace_back(identifier, global);
            };
            if (global)
            {
                addNumber("Gain scale", "total_gain_scale"); addNumber("Lookahead", "total_lookahead");
                addToggle("External sidechain", "total_external_side"); addToggle("Auto gain", "total_auto_gain");
                addToggle("Static gain compensation", "total_static_gain"); addToggle("Invert polarity", "total_phase_flip");
                rendererLabel.setText("UI renderer", juce::dontSendNotification);
                rendererLabel.setFont(juce::FontOptions(12.0f));
                rendererActive.setFont(juce::FontOptions(11.0f));
                rendererActive.setTitle("Active UI renderer");
                rendererActive.setColour(juce::Label::textColourId, muted);
                renderer.setTitle("UI renderer");
                renderer.addItem("Automatic", static_cast<int>(adiq::RendererChoice::automatic));
                renderer.addItem("GDI", static_cast<int>(adiq::RendererChoice::gdi));
                renderer.addItem("Direct2D", static_cast<int>(adiq::RendererChoice::direct2d));
                renderer.setSelectedId(static_cast<int>(owner.requestedRenderer), juce::dontSendNotification);
                renderer.setTooltip("Diagnostic renderer selection for this editor only. Automatic restores the peer's initial renderer. Does not change UI scaling.");
                renderer.onChange = [editor = safe, control = juce::Component::SafePointer<juce::ComboBox>(&renderer)]
                {
                    if (editor && control && control->getSelectedId() != 0)
                        editor->impl->selectRenderer(static_cast<adiq::RendererChoice>(control->getSelectedId()));
                };
                addAndMakeVisible(rendererLabel); addAndMakeVisible(renderer); addAndMakeVisible(rendererActive);
                refreshRenderer();
            }
            else
            {
                addNumber("Threshold", "threshold"); addNumber("Knee", "knee_width"); addNumber("Attack", "attack"); addNumber("Release", "release");
                addNumber("RMS length", "dynamic_rms_length"); addNumber("RMS mix", "dynamic_rms_mix"); addNumber("Smooth", "dynamic_smooth");
                addNumber("Detector frequency", "side_freq"); addNumber("Detector Q", "side_q");
                addNumber("Spectral density", "spectral_density");
                addToggle("Spectral auto threshold", "spectral_auto"); addToggle("Spectral tilt +3 dB/oct", "spectral_tilt");
                addToggle("Learn threshold", "dynamic_learn"); addToggle("Dynamics bypass", "dynamic_bypass"); addToggle("Relative threshold", "dynamic_relative");
                addToggle("Swap detector channels", "side_swap"); addToggle("Link detector", "side_link");
                auto addChoice = [&](const char* title, const char* base, const juce::StringArray& labels)
                {
                    auto control = std::make_unique<juce::ComboBox>(); control->setTitle(title); control->setTooltip(title);
                    control->setComponentID(base);
                    owner.configureChoice(*control, base, labels);
                    displayedChoiceIds.push_back(static_cast<int>(owner.value(base, std::max(0, index))) + 1);
                    control->setSelectedId(displayedChoiceIds.back(), juce::dontSendNotification);
                    addAndMakeVisible(*control); choices.push_back(std::move(control));
                };
                addChoice("Detector shape", "side_filter_type", { "Detector: Band pass", "Detector: Low pass", "Detector: High pass", "Detector: All" });
                addChoice("Detector slope", "side_order", zlp::PSideOrder::kChoices);
                addChoice("Spectral input", "spectral_key", { "Input: follow global", "Input: internal", "Input: external" });
            }
            setSize(868, 148);
            startTimerHz(10);
        }

        ~Details() override { setLookAndFeel(nullptr); }
        void refreshRenderer()
        {
            if (!globals || !safe) return;
            auto& ui = *safe->impl;
            renderer.setSelectedId(static_cast<int>(ui.requestedRenderer), juce::dontSendNotification);
            rendererActive.setText(ui.rendererStatus, juce::dontSendNotification);
            rendererActive.setTooltip(ui.rendererStatus + "\n" + (ui.rendererLogAvailable
                ? "Log: " + ui.rendererLogFile.getFullPathName() : "Renderer log unavailable (cannot write the user log folder)"));
            auto* peer = safe->getPeer();
            const auto engines = peer != nullptr ? peer->getAvailableRenderingEngines() : juce::StringArray();
            for (const auto choice : { adiq::RendererChoice::gdi, adiq::RendererChoice::direct2d })
            {
                bool supported = peer == nullptr || adiq::rendererEngineIndex(choice, engines, {}) >= 0;
               #if ! JUCE_WINDOWS
                supported = false;
               #endif
                renderer.setItemEnabled(static_cast<int>(choice), supported);
            }
        }
        void paint(juce::Graphics& graphics) override { graphics.fillAll(panel); }
        void resized() override
        {
            close.setBounds(getWidth() - 78, 8, 66, 25);
            heading.setBounds(12, 8, 300, 27);
            page.setBounds(getWidth() - 350, 8, 260, 25);
            page.select(pageIndex);
            if (!globals)
            {
                const int cellWidth = (getWidth() - 24) / 5;
                for (size_t item = 0; item < numbers.size(); ++item)
                {
                    numbers[item]->setVisible(static_cast<int>(item / 5) == pageIndex);
                    numbers[item]->setBounds(12 + static_cast<int>(item % 5) * cellWidth, 42, cellWidth, 100);
                }
                int item = 0;
                for (auto& button : toggles)
                {
                    button->setVisible(pageIndex == 2);
                    button->setBounds(12 + (item % 3) * (getWidth() - 24) / 3, 42 + (item / 3) * 34, (getWidth() - 36) / 3, 30);
                    ++item;
                }
                for (auto& choice : choices)
                {
                    const bool spectralInput = choice->getComponentID() == "spectral_key";
                    choice->setVisible(pageIndex == (spectralInput ? 1 : 2));
                    if (spectralInput)
                    {
                        const int inputWidth = juce::jlimit(0, cellWidth, page.getX() - 120);
                        choice->setBounds(page.getX() - inputWidth - 8, 8, inputWidth, 25);
                        if (pageIndex == 1)
                            heading.setSize(juce::jmax(0, choice->getX() - heading.getX() - 8), heading.getHeight());
                    }
                    else
                    {
                        choice->setBounds(12 + (item % 3) * (getWidth() - 24) / 3, 42 + (item / 3) * 34, (getWidth() - 36) / 3, 30);
                        ++item;
                    }
                }
                return;
            }
            for (size_t item = 0; item < numbers.size(); ++item)
            {
                numbers[item]->setVisible(pageIndex == 0);
                numbers[item]->setBounds(12 + static_cast<int>(item) * 150, 42, 144, 100);
            }
            const auto toggleWidth = (getWidth() - 336) / 2;
            for (size_t item = 0; item < toggles.size(); ++item)
            {
                toggles[item]->setVisible(pageIndex == 0);
                toggles[item]->setBounds(320 + static_cast<int>(item % 2) * (toggleWidth + 4),
                    50 + static_cast<int>(item / 2) * 40, toggleWidth, 30);
            }
            for (auto* component : std::initializer_list<juce::Component*>{ &rendererLabel, &renderer, &rendererActive })
                component->setVisible(pageIndex == 1);
            rendererLabel.setBounds(12, 50, 100, 26);
            renderer.setBounds(116, 50, 250, 26);
            rendererActive.setBounds(12, 94, getWidth() - 24, 30);
        }
        void timerCallback() override
        {
            if (!safe) { stopTimer(); return; }
            auto& ui = *safe->impl;
            refreshRenderer();
            ui.syncing = true;
            const auto active = std::max(0, ui.active());
            const auto shapeValue = static_cast<int>(ui.value("filter_type", active));
            const auto spectralActive = !globals && ui.value("spectral_on", active) > 0.5f
                && (shapeValue == 0 || shapeValue == 1 || shapeValue == 3);
            for (auto& control : numbers)
            {
                control->refresh();
                const auto spectralControl = control->base.startsWith("spectral_");
                const auto shared = control->base == "attack" || control->base == "release"
                    || (control->base == "threshold" && (!spectralActive || ui.value("spectral_auto", active) < 0.5f));
                control->setEnabled(globals || shared || (spectralActive ? spectralControl : !spectralControl));
            }
            for (size_t item = 0; item < toggles.size(); ++item)
            {
                toggles[item]->setToggleState(ui.value(toggleIds[item].first, globals ? -1 : std::max(0, ui.active())) > 0.5f, juce::dontSendNotification);
                const auto& identifier = toggleIds[item].first;
                toggles[item]->setEnabled(globals || identifier == "dynamic_bypass"
                    || (spectralActive ? identifier.startsWith("spectral_") : !identifier.startsWith("spectral_")));
            }
            for (std::size_t item = 0; item < choices.size(); ++item)
            {
                auto& choice = *choices[item];
                const auto& identifier = choice.getComponentID();
                choice.setEnabled(identifier == "spectral_key" ? spectralActive : !spectralActive);
                const auto selectedId = static_cast<int>(ui.value(identifier, active)) + 1;
                if (selectedId != displayedChoiceIds[item])
                {
                    displayedChoiceIds[item] = selectedId;
                    choice.setSelectedId(selectedId, juce::dontSendNotification);
                }
            }
            ui.syncing = false;
        }
    };

    void advancedPanel(bool globals)
    {
        if (!globals && active() < 0) return;
        if (detailsPanel) { detailsPanel.reset(); refresh(); layout(); return; }
        detailsPanel = std::make_unique<Details>(*this, globals);
        editor.addAndMakeVisible(*detailsPanel);
        refresh(); layout();
        detailsPanel->toFront(true);
    }
};

ADIQAudioProcessorEditor::ADIQAudioProcessorEditor(ADIQAudioProcessor& processor, std::function<double()> outputWheelClock)
    : AudioProcessorEditor(processor), impl(std::make_unique<Impl>(*this, processor, std::move(outputWheelClock)))
{
    const auto retainedSize = processor.editorSize;
    setResizable(true, true);
    setResizeLimits(900, 600, 2200, 1400);
    setWantsKeyboardFocus(true);
    setSize(juce::jlimit(900, 2200, retainedSize.x), juce::jlimit(600, 1400, retainedSize.y));
}

ADIQAudioProcessorEditor::~ADIQAudioProcessorEditor() = default;
float ADIQAudioProcessorEditor::getDisplayRange() const { return impl->displayRange; }
void ADIQAudioProcessorEditor::advanceDisplayRange(double elapsedSeconds) { impl->advanceDisplayRange(elapsedSeconds); }
void ADIQAudioProcessorEditor::paint(juce::Graphics& graphics) { if (impl) impl->paint(graphics); }
void ADIQAudioProcessorEditor::resized()
{
    if (!impl) return;
    impl->processor.editorSize = { getWidth(), getHeight() };
    impl->layout();
}

void ADIQAudioProcessorEditor::parentHierarchyChanged()
{
    if (impl) { impl->updateRenderer(); impl->updateInitialKeyboardFocus(); }
}

void ADIQAudioProcessorEditor::visibilityChanged()
{
    if (impl) impl->updateInitialKeyboardFocus();
}

bool ADIQAudioProcessorEditor::keyPressed(const juce::KeyPress& key)
{
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr) return false;
    if (impl->historyKeyPressed(key)) return true;
    if (command(key.getModifiers()) && (key.getKeyCode() == 'a' || key.getKeyCode() == 'A'))
    {
        for (int index = 0; index < bandCount; ++index) if (impl->value("filter_status", index) > 0.5f) impl->selected.insert(index);
        impl->selectionChanged(); return true;
    }
    if (key.getKeyCode() == juce::KeyPress::deleteKey || key.getKeyCode() == juce::KeyPress::backspaceKey)
    { impl->deleteSelection(); return true; }
    if (key.getKeyCode() == juce::KeyPress::escapeKey)
    { impl->selected.clear(); impl->selectionChanged(); return true; }
    return false;
}
