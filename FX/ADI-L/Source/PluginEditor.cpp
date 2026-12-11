#include "PluginEditor.h"
#include "../../../Shared/DecimalFloat.h"
#include "ControlInteraction.h"
#include <algorithm>
#include <charconv>
#include <cmath>

namespace
{
const juce::Colour background{0xff1c1d21}, panel{0xff17181b}, raised{0xff34353b}, edge{0xff45464d};
const juce::Colour foreground{0xffeceef2}, muted{0xff9a9da6}, ink{0xff16171a}, accent{0xffffa93a};
const juce::Colour signalBlue{0xff4fc3ea}, reductionRed{0xffff4a4a}, loudGreen{0xff62d36b}, loudYellow{0xfff2c53d};

juce::String levelText(float value, int decimals = 1)
{
    const auto rounded = adil::roundedDisplayValue(value, decimals);
    return value <= -159.0f || !std::isfinite(value) ? "--" : juce::String(rounded, decimals);
}

void roundedPanel(juce::Graphics& graphics, juce::Rectangle<int> bounds)
{
    graphics.setColour(panel);
    auto face = bounds.toFloat().reduced(0.5f);
    graphics.fillRoundedRectangle(face, 9.0f);
    graphics.setColour(raised);
    graphics.drawRoundedRectangle(face, 9.0f, 1.0f);
}
}

class ADILAudioProcessorEditor::Theme final : public juce::LookAndFeel_V4
{
    class NumericLabel final : public juce::Label
    {
        class Editor final : public juce::TextEditor
        {
        public:
            void mouseDoubleClick(const juce::MouseEvent&) override { selectAll(); }
        };
        juce::TextEditor* createEditorComponent() override
        {
            auto* numericEditor = new Editor();
            numericEditor->applyFontToAllText(getLookAndFeel().getLabelFont(*this));
            copyAllExplicitColoursTo(*numericEditor);
            return numericEditor;
        }
    };
public:
    Theme()
    {
        setColour(juce::TextButton::buttonColourId, raised);
        setColour(juce::TextButton::buttonOnColourId, accent);
        setColour(juce::TextButton::textColourOffId, foreground);
        setColour(juce::TextButton::textColourOnId, ink);
        setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff3d3d3d));
        setColour(juce::ComboBox::textColourId, foreground);
        setColour(juce::ComboBox::outlineColourId, raised.brighter(0.2f));
        setColour(juce::PopupMenu::backgroundColourId, panel);
        setColour(juce::PopupMenu::textColourId, foreground);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, raised);
        setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxTextColourId, foreground);
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour(juce::TextEditor::backgroundColourId, background);
        setColour(juce::TextEditor::textColourId, foreground);
        setColour(juce::TextEditor::highlightColourId, accent.withAlpha(0.3f));
        setColour(juce::TextEditor::focusedOutlineColourId, accent);
        setColour(juce::Label::textColourId, foreground);
        setColour(juce::ToggleButton::textColourId, foreground);
        setColour(juce::ToggleButton::tickColourId, accent);
    }

    juce::Label* createSliderTextBox(juce::Slider& slider) override
    {
        auto* field = new NumericLabel();
        field->setJustificationType(juce::Justification::centred);
        field->setKeyboardType(juce::TextInputTarget::decimalKeyboard);
        field->setColour(juce::Label::textColourId, slider.findColour(juce::Slider::textBoxTextColourId));
        field->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        field->setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
        field->setBorderSize({});
        field->setFont(juce::FontOptions(11.5f, juce::Font::bold));
        field->setColour(juce::TextEditor::textColourId, foreground);
        field->setColour(juce::TextEditor::backgroundColourId, background);
        field->setColour(juce::TextEditor::highlightColourId, accent.withAlpha(0.3f));
        return field;
    }

    juce::Slider::SliderLayout getSliderLayout(juce::Slider& slider) override
    {
        auto area = slider.getLocalBounds();
        juce::Slider::SliderLayout layout;
        if (static_cast<bool>(slider.getProperties()["valueInside"]))
        {
            layout.sliderBounds = area;
            layout.textBoxBounds = area.withSizeKeepingCentre(area.getWidth() * 2 / 3, 20);
        }
        else
        {
            layout.textBoxBounds = area.removeFromBottom(18);
            layout.sliderBounds = area;
        }
        return layout;
    }

    void drawRotarySlider(juce::Graphics& graphics, int left, int top, int width, int height, float position,
                          float startAngle, float endAngle, juce::Slider& slider) override
    {
        const auto radius = juce::jmax(4.0f, juce::jmin(width, height) * 0.5f - 7.0f);
        const juce::Point<float> center(left + width * 0.5f, top + height * 0.5f);
        const auto angle = startAngle + position * (endAngle - startAngle);
        juce::Path ring, fill;
        ring.addCentredArc(center.x, center.y, radius, radius, 0.0f, startAngle, endAngle, true);
        fill.addCentredArc(center.x, center.y, radius, radius, 0.0f, startAngle, angle, true);
        const float stroke = juce::jmax(3.2f, radius * 0.13f);
        const auto colour = slider.isEnabled() ? accent : muted;
        const auto rounded = [stroke](float extra) { return juce::PathStrokeType(stroke + extra, juce::PathStrokeType::curved, juce::PathStrokeType::rounded); };
        graphics.setColour(ink.darker());
        graphics.strokePath(ring, rounded(1.5f));
        graphics.setColour(raised);
        graphics.strokePath(ring, rounded(-0.5f));
        graphics.setColour(colour.withAlpha(0.15f));
        graphics.strokePath(fill, rounded(4.5f));
        graphics.setColour(colour);
        graphics.strokePath(fill, rounded(0.0f));
        const float disk = juce::jmax(2.0f, radius - stroke - 3.0f);
        const auto face = juce::Rectangle<float>(disk * 2.0f, disk * 2.0f).withCentre(center);
        juce::ColourGradient gradient(juce::Colour(0xff55565e), face.getX() + .36f * face.getWidth(),
            face.getY() + .26f * face.getHeight(), juce::Colour(0xff191a1d), face.getRight(), face.getBottom(), true);
        gradient.addColour(.55, juce::Colour(0xff2d2e33));
        graphics.setGradientFill(gradient);
        graphics.fillEllipse(face);
        graphics.setColour(ink);
        graphics.drawEllipse(face, 1.2f);
        const auto direction = juce::Point<float>(std::sin(angle), -std::cos(angle));
        const auto outer = center + direction * juce::jmax(1.0f, disk - 2.0f);
        const auto inner = outer - direction * juce::jmax(4.0f, radius * .2f);
        graphics.setColour(colour);
        graphics.drawLine({inner, outer}, juce::jmax(1.8f, radius * .045f));
        if (slider.hasKeyboardFocus(true))
        {
            graphics.setColour(accent);
            graphics.drawRoundedRectangle(slider.getLocalBounds().toFloat().reduced(1.0f), 5.0f, 1.0f);
        }
    }

    void drawButtonBackground(juce::Graphics& graphics, juce::Button& button, const juce::Colour& colour,
                              bool hovered, bool down) override
    {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
        const bool segment = button.getProperties().contains("choiceSegment");
        if (segment && !button.getToggleState() && !hovered && !down && !button.hasKeyboardFocus(true)) return;
        const float corner = segment ? bounds.getHeight() * .5f : 6.0f;
        juce::Path shape;
        const bool left = !button.isConnectedOnLeft(), right = !button.isConnectedOnRight();
        shape.addRoundedRectangle(bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight(),
                                  corner, corner, left, right, left, right);
        graphics.setColour(colour.brighter(down ? 0.15f : hovered ? 0.07f : 0.0f));
        graphics.fillPath(shape);
        if (!segment) { graphics.setColour(edge); graphics.strokePath(shape, juce::PathStrokeType(1.0f)); }
        if (button.hasKeyboardFocus(true))
        {
            graphics.setColour(accent);
            graphics.drawRoundedRectangle(bounds, 5.0f, 1.0f);
        }
    }

    juce::Font getTextButtonFont(juce::TextButton& button, int) override
    {
        const float size = button.getProperties().contains("choiceSegment") && button.getWidth() < 30 ? 9.0f : 11.5f;
        return juce::FontOptions(size, button.getToggleState() ? juce::Font::bold : juce::Font::plain);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool, bool) override
    {
        const auto id = button.getComponentID();
        const auto area = button.getLocalBounds();
        auto textColour = button.findColour(button.getToggleState() ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId);
        g.setColour(textColour.withMultipliedAlpha(button.isEnabled() ? 1.f : .4f));
        if (id == "preset" || id == "loudnessTime" || id == "loudnessRange" || id == "loudnessTarget")
        {
            g.setFont(juce::FontOptions(11.5f));
            g.drawFittedText(button.getButtonText(),area.reduced(7,0).withTrimmedRight(12),juce::Justification::centredLeft,1);
            juce::Path arrow;
            const float x=float(area.getRight()-14), y=float(area.getCentreY()-2);
            arrow.startNewSubPath(x,y); arrow.lineTo(x+3.5f,y+3.5f); arrow.lineTo(x+7.f,y);
            g.setColour(muted);g.strokePath(arrow,juce::PathStrokeType(1.5f));
        }
        else if (id == "clearLoudness" || id == "pauseLoudness")
        {
            const auto centre=area.toFloat().getCentre();
            if(id=="pauseLoudness")
            {
                for(const float offset : {-4.5f,1.3f}) g.fillRoundedRectangle(centre.x+offset,centre.y-5,3.2f,10,1.f);
            }
            else
            {
                juce::Path resetIcon;
                resetIcon.addCentredArc(centre.x,centre.y,5.f,5.f,0.f,1.5f,7.3f,true);
                resetIcon.lineTo(centre.x+1.2f,centre.y-2.f);
                resetIcon.startNewSubPath(centre.x+4.5f,centre.y-6.f);resetIcon.lineTo(centre.x+4.5f,centre.y-2.f);
                g.strokePath(resetIcon,juce::PathStrokeType(1.5f));
            }
        }
        else if (id == "undo" || id == "redo")
        {
            juce::Path arrow;
            arrow.startNewSubPath(-6,-2); arrow.lineTo(2,-2); arrow.cubicTo(9,-2,9,7,2,7);
            arrow.lineTo(-2,7); arrow.startNewSubPath(-2,-6); arrow.lineTo(-6,-2); arrow.lineTo(-2,2);
            arrow.applyTransform(juce::AffineTransform::scale(id=="redo" ? -1.f : 1.f,1.f)
                                 .translated(area.getWidth()*.5f,area.getHeight()*.5f-1));
            g.strokePath(arrow, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        else
        {
            g.setFont(getTextButtonFont(button, area.getHeight()));
            g.drawFittedText(button.getButtonText(), area.reduced(2,0), juce::Justification::centred,1);
        }
    }

    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button, bool over, bool down) override
    {
        auto bounds = button.getLocalBounds().toFloat().reduced(.5f);
        const bool on = button.getToggleState();
        g.setColour((on ? accent : juce::Colour(0xff26272c)).brighter(down ? .12f : over ? .05f : 0.f));
        g.fillRoundedRectangle(bounds,bounds.getHeight()*.5f);
        g.setColour(button.hasKeyboardFocus(true) ? foreground : (on ? accent : edge));
        g.drawRoundedRectangle(bounds,bounds.getHeight()*.5f,1.f);
        g.setColour(on ? ink : foreground);
        g.setFont(juce::FontOptions(10.5f,on ? juce::Font::bold : juce::Font::plain));
        g.drawFittedText(button.getButtonText(),button.getLocalBounds().reduced(3,0),juce::Justification::centred,1);
    }

    juce::Font getPopupMenuFont() override { return juce::FontOptions(11.5f); }
    int getPopupMenuBorderSize() override { return 4; }

    void getIdealPopupMenuItemSize(const juce::String& text, bool separator, int standardHeight,
                                   int& width, int& height) override
    {
        width = juce::GlyphArrangement::getStringWidthInt(getPopupMenuFont(), text) + 52;
        height = separator ? 9 : juce::jmax(23, standardHeight);
    }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override
    {
        const auto frame = juce::Rectangle<float>(float(width), float(height)).reduced(.5f);
        g.setColour(juce::Colour(0xff222327));
        g.fillRoundedRectangle(frame, 7.f);
        g.setColour(edge);
        g.drawRoundedRectangle(frame, 7.f, 1.f);
    }

    void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area,
                           bool separator, bool active, bool highlighted, bool selected, bool submenu,
                           const juce::String& text, const juce::String& shortcut,
                           const juce::Drawable* icon, const juce::Colour* textColour) override
    {
        if (separator)
        {
            g.setColour(raised);
            g.drawHorizontalLine(area.getCentreY(), float(area.getX()+4), float(area.getRight()-4));
            return;
        }
        if (highlighted && active)
        {
            g.setColour(raised);
            g.fillRoundedRectangle(area.toFloat(), 4.f);
        }
        const float left = float(area.getX()), right = float(area.getRight()), centre = float(area.getCentreY());
        if (selected)
        {
            juce::Path tick;
            tick.startNewSubPath(left+5,centre);
            tick.lineTo(left+8.2f,centre+3.2f);
            tick.lineTo(left+14.2f,centre-4.2f);
            g.setColour(active ? accent : muted);
            g.strokePath(tick, juce::PathStrokeType(1.9f));
        }
        else if (icon)
            icon->drawWithin(g, area.toFloat().withWidth(18.f).reduced(2.f), juce::RectanglePlacement::centred, active ? 1.f : .5f);
        if (submenu)
        {
            juce::Path arrow;
            arrow.startNewSubPath(right-10, centre-4.f);
            arrow.lineTo(right-6,centre);
            arrow.lineTo(right-10,centre+4.f);
            g.setColour(muted);
            g.strokePath(arrow,juce::PathStrokeType(1.5f));
        }
        auto textArea = area.withTrimmedLeft(21).withTrimmedRight(16);
        g.setFont(getPopupMenuFont());
        g.setColour(active ? (textColour ? *textColour : foreground) : muted.darker(.32f));
        if (shortcut.isNotEmpty())
        {
            auto width = juce::GlyphArrangement::getStringWidthInt(getPopupMenuFont(), shortcut) + 6;
            g.drawText(shortcut,textArea.removeFromRight(width),juce::Justification::centredRight);
        }
        g.drawFittedText(text,textArea,juce::Justification::centredLeft,1);
    }
};

class ADILAudioProcessorEditor::Control final : public juce::Component
{
    class Knob final : public juce::Slider, private juce::Timer
    {
    public:
        std::function<void()> context;
        std::function<void()> reset;
        std::function<void()> beforeWheel;
        bool compensated = false;
        bool inputGain = false;
        void lookAndFeelChanged() override
        {
            juce::Slider::lookAndFeelChanged();
            for (auto* child : getChildren())
                if (auto* field = dynamic_cast<juce::Label*>(child))
                {
                    field->setInterceptsMouseClicks(false, true);
                    field->onEditorShow = [this] { endWheel(); };
                }
        }
        bool isWheeling() const noexcept { return wheeling; }
        void endWheel()
        {
            stopTimer();
            if (!wheeling) return;
            wheeling = false;
            lastWheelTime = 0.0;
            if (onDragEnd) onDragEnd();
        }
        void mouseDown(const juce::MouseEvent& event) override
        {
            endWheel();
            if (event.mods.isPopupMenu()) { if (context) context(); }
            else if (event.mods.isCommandDown()) { if (reset) reset(); }
            else
            {
                lastDrag = event.position;
                dragging = true;
                compensated = event.mods.isAltDown();
                juce::Slider::mouseDown(event);
            }
        }
        void mouseDrag(const juce::MouseEvent& event) override
        {
            if (!dragging) return;
            const auto change = event.position - lastDrag;
            lastDrag = event.position;
            const auto extent = inputGain ? 464.0 : 264.0;
            const auto sensitivity = extent * (event.mods.isShiftDown() ? (inputGain ? 100.0 : 8.0) : 1.0);
            setValue(getValue() + (change.x - change.y) / sensitivity, juce::sendNotificationSync);
        }
        void mouseUp(const juce::MouseEvent& event) override
        {
            if (!dragging) return;
            dragging = false;
            juce::Slider::mouseUp(event);
        }
        void mouseDoubleClick(const juce::MouseEvent& event) override
        {
            if (event.mods.isPopupMenu() || event.mods.isCommandDown()) return;
            mouseUp(event);
            showTextBox();
        }
        void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
        {
            if (!isEnabled() || dragging || !isScrollWheelEnabled()) return;
            const auto detents = (wheel.deltaY != 0.0f ? wheel.deltaY : -wheel.deltaX)
                * (512.0 / 120.0) * (wheel.isReversed ? -1.0 : 1.0);
            if (detents == 0.0) return;
            if (beforeWheel) beforeWheel();
            const auto now = juce::Time::getMillisecondCounterHiRes();
            if (wheeling && (now < lastWheelTime || now - lastWheelTime >= adil::wheelIdleMilliseconds)) endWheel();
            const auto elapsed = wheeling ? now - lastWheelTime : 500.0;
            if (!wheeling)
            {
                compensated = false;
                wheeling = true;
                if (onDragStart) onDragStart();
            }
            lastWheelTime = now;
            startTimer(adil::wheelIdleMilliseconds);
            setValue(getValue() + adil::wheelChange(detents, elapsed, event.mods.isShiftDown()), juce::sendNotificationSync);
        }
        void focusLost(FocusChangeType cause) override
        {
            endWheel();
            juce::Slider::focusLost(cause);
        }
    private:
        void timerCallback() override { endWheel(); }
        juce::Point<float> lastDrag;
        bool dragging = false;
        bool wheeling = false;
        double lastWheelTime = 0.0;
    };

public:
    Control(ADILAudioProcessor& owner, adil::ParameterIndex parameterIndex)
        : processor(owner), index(parameterIndex), parameter(owner.parameter(index))
    {
        setName(parameter.getName(64));
        setComponentID(adil::parameterIds[static_cast<size_t>(index)]);
        label.setText(index == adil::dither ? "DITHER, BIT" : parameter.getName(64).toUpperCase(), juce::dontSendNotification);
        label.setJustificationType(juce::Justification::centred);
        label.setFont(juce::FontOptions(10.f, juce::Font::bold).withKerningFactor(.045f));
        label.setColour(juce::Label::textColourId, muted);
        addAndMakeVisible(label);
        if (auto* choices = dynamic_cast<juce::AudioParameterChoice*>(&parameter))
        {
            label.setJustificationType(juce::Justification::centredLeft);
            if (index == adil::oversampling || index == adil::dither || index == adil::noiseShape)
            {
                kind = 3;
                for (int i = 0; i < choices->choices.size(); ++i)
                {
                    const auto choiceText = choices->choices[i];
                    auto& segment = *segments.add(new juce::TextButton(index == adil::dither ? choiceText.upToFirstOccurrenceOf(" ", false, false) : choiceText));
                    segment.setTitle(parameter.getName(64) + " " + choiceText);
                    segment.setTooltip(segment.getTitle());
                    segment.setRadioGroupId(1, juce::dontSendNotification);
                    segment.getProperties().set("choiceSegment", true);
                    segment.onClick = [this, i]
                    {
                        if (static_cast<int>(processor.value(index)) != i)
                            processor.history.setValue(parameter, static_cast<float>(i));
                        sync();
                    };
                    addAndMakeVisible(segment);
                }
            }
            else
            {
                combo.addItemList(choices->choices, 1);
                combo.setTooltip(parameter.getName(64));
                combo.setTitle(parameter.getName(64));
                combo.onChange = [this] { processor.history.setValue(parameter, static_cast<float>(combo.getSelectedItemIndex())); };
                addAndMakeVisible(combo);
                kind = 1;
            }
        }
        else if (dynamic_cast<juce::AudioParameterBool*>(&parameter) != nullptr)
        {
            toggle.setButtonText(parameter.getName(64));
            toggle.setTooltip(parameter.getName(64));
            toggle.onClick = [this] { processor.history.setValue(parameter, toggle.getToggleState() ? 1.0f : 0.0f); };
            addAndMakeVisible(toggle);
            label.setVisible(false);
            kind = 2;
        }
        else
        {
            knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            knob.inputGain = index == adil::gain;
            knob.setRotaryParameters(juce::degreesToRadians(222.f), juce::degreesToRadians(498.f), true);
            knob.setBufferedToImage(true);
            knob.setRange(0.0, 1.0);
            knob.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 102, 23);
            knob.setDoubleClickReturnValue(false, parameter.getDefaultValue());
            knob.setVelocityBasedMode(false);
            knob.setMouseDragSensitivity(index == adil::gain ? 464 : 264);
            knob.setTooltip(parameter.getName(64) + ": drag to adjust, Shift for fine adjustment, double-click to type, Ctrl-click to reset, right-click for MIDI learn."
                            + (index == adil::gain ? " Alt-drag adjusts Output inversely." : ""));
            knob.setTitle(parameter.getName(64));
            knob.textFromValueFunction = [this](double normalized)
            {
                const auto physical = parameter.convertFrom0to1(static_cast<float>(normalized));
                if ((index == adil::attack || index == adil::release) && physical >= 1000.0f)
                    return juce::String(adil::roundedDisplayValue(physical / 1000.0f, 3), 3) + " sec";
                return parameter.getText(static_cast<float>(normalized), 32) + " " + parameter.getLabel();
            };
            knob.valueFromTextFunction = [this](const juce::String& text)
            {
                auto input = text.trim().toStdString();
                if (!input.empty() && input.front() == '+') input.erase(input.begin());
                float physical = 0.0f;
                const auto parsed = adi::fromCharsFloat(input.data(), input.data() + input.size(), physical);
                if (parsed.ec != std::errc{} || !std::isfinite(physical)) return parameter.getValue();
                const auto suffix = juce::String::fromUTF8(parsed.ptr, static_cast<int>(input.data() + input.size() - parsed.ptr)).trim();
                if (parameter.getLabel() == "ms" && (suffix.equalsIgnoreCase("s") || suffix.equalsIgnoreCase("sec"))) physical *= 1000.0f;
                else if (suffix.isNotEmpty() && !suffix.equalsIgnoreCase(parameter.getLabel())) return parameter.getValue();
                if (!std::isfinite(physical)) return parameter.getValue();
                const auto& range = parameter.getNormalisableRange();
                const auto maximum = linkIsStereo() ? 100.0f : range.end;
                return parameter.convertTo0to1(juce::jlimit(range.start, maximum, physical));
            };
            knob.onDragStart = [this]
            {
                std::vector<juce::RangedAudioParameter*> parameters{&parameter};
                if (index == adil::gain && knob.compensated) parameters.push_back(&processor.parameter(adil::output));
                gesture = processor.history.begin("Adjust " + parameter.getName(64), parameters);
                if (knob.isWheeling()) processor.history.setPendingGesture(*gesture, [this] { knob.endWheel(); });
            };
            knob.onDragEnd = [this] { gesture.reset(); };
            knob.onValueChange = [this]
            {
                const auto physical = parameter.convertFrom0to1(static_cast<float>(knob.getValue()));
                if (gesture)
                {
                    const auto change = physical - processor.value(index);
                    gesture->setValue(parameter, physical);
                    if (index == adil::gain && knob.compensated)
                        gesture->setValue(processor.parameter(adil::output), processor.value(adil::output) - change);
                }
                else processor.history.setValue(parameter, physical);
            };
            knob.context = [this] { showContext(); };
            knob.beforeWheel = [this] { sync(); };
            knob.reset = [this]
            {
                gesture.reset();
                processor.history.setValue(parameter, parameter.convertFrom0to1(parameter.getDefaultValue()));
                sync();
            };
            addAndMakeVisible(knob);
            knob.updateText();
        }
        sync();
    }

    ~Control() override { knob.endWheel(); }

    void sync()
    {
        if (knob.isWheeling() && gesture && (!gesture->isValid() || gesture->hasExternalChanges())) knob.endWheel();
        if (index == adil::oversampling)
        {
            const bool exporting = processor.isNonRealtime() && processor.value(adil::exportOversampling) >= 0.5f;
            const int mode = exporting ? 2 : processor.isPlaybackBudgetEnabled() ? 1 : 0;
            const auto activeFactor = processor.activeOversampling();
            if (mode != lastQualityMode || activeFactor != lastActiveFactor)
            {
                lastQualityMode = mode;
                lastActiveFactor = activeFactor;
                juce::String caption("OVERSAMPLING");
                if (mode != 0)
                {
                    caption += exporting ? " / EXPORT" : " / AUTO";
                    if (activeFactor > 0) caption += " " + juce::String(activeFactor) + "x";
                }
                label.setText(caption, juce::dontSendNotification);
                setDescription(mode == 1 ? "The selected factor is the maximum. Auto shows the active playback factor." : caption);
            }
        }
        if (kind == 1 || kind == 3)
        {
            const auto next = static_cast<int>(processor.value(index));
            if (next != lastChoiceValue)
            {
                lastChoiceValue = next;
                if (kind == 1) combo.setSelectedItemIndex(next, juce::dontSendNotification);
                else for (int i = 0; i < segments.size(); ++i)
                    segments[i]->setToggleState(i == next, juce::dontSendNotification);
            }
        }
        else if (kind == 2) toggle.setToggleState(processor.value(index) >= 0.5f, juce::dontSendNotification);
        else if (!gesture)
        {
            const auto editing = std::any_of(knob.getChildren().begin(), knob.getChildren().end(), [](const auto* child)
            {
                const auto* field = dynamic_cast<const juce::Label*>(child);
                return field != nullptr && field->isBeingEdited();
            });
            if (!editing)
            {
                knob.setRange(0.0, linkIsStereo() ? 0.5 : 1.0);
                knob.setValue(parameter.getValue(), juce::dontSendNotification);
            }
        }
    }

    void resized() override
    {
        auto bounds = getLocalBounds();
        if (kind == 2)
        {
            const auto textWidth = juce::GlyphArrangement::getStringWidthInt(juce::FontOptions(10.5f, juce::Font::bold),toggle.getButtonText());
            const int width = juce::jmin(bounds.getWidth() - 4, textWidth + 32);
            toggle.setBounds(4, juce::jmax(0,(bounds.getHeight()-24)/2), width, juce::jmin(24,bounds.getHeight()));
            return;
        }
        if (kind == 1 || kind == 3)
        {
            label.setBounds(bounds.removeFromTop(22).reduced(3,0));
            auto row = bounds.removeFromTop(kind == 1 ? 29 : 26).reduced(3,0);
            if (kind == 1) combo.setBounds(row);
            else
            {
                segmentBounds = row;
                row.reduce(2,2);
                for (int i = 0; i < segments.size(); ++i)
                    segments[i]->setBounds(row.removeFromLeft(row.getWidth() / (segments.size()-i)).reduced(1,0));
            }
            return;
        }
        const bool gainControl = index == adil::gain || index == adil::output;
        valueInside = gainControl && bounds.getHeight() >= 122;
        const int radius = valueInside ? juce::jmin(52,(bounds.getHeight()-62)/2,(bounds.getWidth()-28)/2)
            : juce::jlimit(8,gainControl ? 24 : 30,(bounds.getHeight()-42)/2);
        const int centre = bounds.getCentreY() + (valueInside ? 4 : -1);
        label.setBounds(0,centre-radius-(valueInside ? 31 : 26),bounds.getWidth(),19);
        knob.getProperties().set("valueInside",valueInside);
        const int diameter = 2*(radius+7);
        const int controlWidth = valueInside ? diameter : bounds.getWidth();
        knob.setBounds(bounds.getCentreX()-controlWidth/2,centre-radius-7,controlWidth,diameter+(valueInside ? 0 : 18));
        if (valueInside)
            limits = {bounds.getCentreX()-radius,centre+radius+1,radius*2,15};
    }

    void paint(juce::Graphics& g) override
    {
        if (kind == 3)
        {
            auto box = segmentBounds.toFloat().reduced(.5f);
            g.setColour(ink); g.fillRoundedRectangle(box,box.getHeight()*.5f);
            g.setColour(edge); g.drawRoundedRectangle(box,box.getHeight()*.5f,1.f);
        }
        if (valueInside)
        {
            auto text = limits;
            g.setColour(muted); g.setFont(juce::FontOptions(9.5f));
            g.drawText(index==adil::gain ? "0" : "-30",text.removeFromLeft(text.getWidth()/3),juce::Justification::centred);
            g.drawText(index==adil::gain ? "+30" : "0",text.removeFromRight(text.getWidth()/2),juce::Justification::centred);
        }
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu()) showContext();
    }

private:
    bool linkIsStereo() const noexcept
    {
        return (index == adil::transientLink || index == adil::releaseLink) && processor.getTotalNumOutputChannels() <= 2;
    }
    void showContext()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel(&getLookAndFeel());
        menu.addItem(1, "Learn MIDI CC");
        menu.addItem(2, "Cancel MIDI learn", processor.midiLearnParameter() >= 0);
        menu.addItem(3, "Reset " + parameter.getName(64));
        juce::Component::SafePointer<Control> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [safe](int result)
        {
            if (safe == nullptr) return;
            if (result == 1) safe->processor.armMidiLearn(safe->index);
            if (result == 2) safe->processor.cancelMidiLearn();
            if (result == 3) safe->processor.history.setValue(safe->parameter,
                safe->parameter.convertFrom0to1(safe->parameter.getDefaultValue()));
        });
    }

    ADILAudioProcessor& processor;
    adil::ParameterIndex index;
    juce::RangedAudioParameter& parameter;
    juce::Label label;
    Knob knob;
    juce::ComboBox combo;
    juce::OwnedArray<juce::TextButton> segments;
    juce::ToggleButton toggle;
    juce::Rectangle<int> segmentBounds, limits;
    bool valueInside = false;
    std::unique_ptr<ParameterHistory::Gesture> gesture;
    int kind = 0;
    int lastChoiceValue = -1;
    int lastQualityMode = -1, lastActiveFactor = -1;
};

#include "MeterDisplayView.h"

class ADILAudioProcessorEditor::OutputPanel final : public juce::Component
{
public:
    explicit OutputPanel(ADILAudioProcessor& processor)
    {
        setComponentID("outputPanel");
        constexpr std::array<adil::ParameterIndex, 7> indices {adil::dither, adil::noiseShape, adil::outputLock,
            adil::centerLink, adil::lfeLink, adil::truePeakMeter, adil::meterAutoReset};
        for (size_t index = 0; index < fields.size(); ++index)
        {
            fields[index] = std::make_unique<Control>(processor, indices[index]);
            addAndMakeVisible(*fields[index]);
        }
        close.setButtonText("Close");
        close.onClick = [this] { setVisible(false); };
        addAndMakeVisible(close);
    }
    void sync() { for (const auto& field : fields) field->sync(); }
    void visibilityChanged() override { if (isVisible()) sync(); }
    void paint(juce::Graphics& graphics) override
    {
        graphics.setColour(background);
        graphics.fillRoundedRectangle(getLocalBounds().toFloat(), 10.0f);
        graphics.setColour(accent.withAlpha(0.6f));
        graphics.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 10.0f, 1.0f);
        graphics.setColour(foreground);
        graphics.setFont(juce::FontOptions(18.0f));
        graphics.drawText("Output & metering", 18, 10, 240, 32, juce::Justification::centredLeft);
    }
    void resized() override
    {
        auto content = getLocalBounds().reduced(18);
        close.setBounds(content.removeFromTop(28).removeFromRight(65));
        content.removeFromTop(12);
        auto choices = content.removeFromTop(64);
        fields[0]->setBounds(choices.removeFromLeft(148));
        choices.removeFromLeft(4);
        fields[1]->setBounds(choices);
        for (size_t index = 2; index < fields.size(); ++index) fields[index]->setBounds(content.removeFromTop(31));
    }
private:
    std::array<std::unique_ptr<Control>, 7> fields;
    juce::TextButton close;
};

ADILAudioProcessorEditor::ADILAudioProcessorEditor(ADILAudioProcessor& owner)
    : AudioProcessorEditor(owner), processor(owner), theme(std::make_unique<Theme>()),
      display(std::make_unique<MeterDisplay>(owner)), outputPanel(std::make_unique<OutputPanel>(owner))
{
    setWantsKeyboardFocus(true);
    constexpr std::array<adil::ParameterIndex, 19> visibleIndices {adil::gain, adil::style, adil::lookahead, adil::attack,
        adil::release, adil::transientLink, adil::releaseLink, adil::oversampling, adil::truePeak, adil::dcRemoval,
        adil::sidechain, adil::unity, adil::audition, adil::bypass, adil::output, adil::meterPause, adil::visualizationScale,
        adil::displayMode, adil::advanced};
    for (const auto index : visibleIndices)
    {
        controls[static_cast<size_t>(index)] = std::make_unique<Control>(processor, index);
        addAndMakeVisible(*controls[static_cast<size_t>(index)]);
    }
    for (auto* button : {&presetButton, &saveButton, &undoButton, &redoButton, &compareButton, &copyButton,
                         &optionsButton, &outputButton, &resetButton}) addAndMakeVisible(*button);
    addAndMakeVisible(*display);
    addChildComponent(*outputPanel);
    addAndMakeVisible(status);
    for (auto* child : getChildren())
        if (child != outputPanel.get()) child->addMouseListener(this, true);
    setLookAndFeel(theme.get());
    presetButton.setComponentID("preset");
    outputButton.setComponentID("outputOptions");
    undoButton.setComponentID("undo");
    redoButton.setComponentID("redo");
    saveButton.setConnectedEdges(juce::Button::ConnectedOnRight);
    undoButton.setConnectedEdges(juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
    redoButton.setConnectedEdges(juce::Button::ConnectedOnLeft);
    compareButton.setConnectedEdges(juce::Button::ConnectedOnRight);
    copyButton.setConnectedEdges(juce::Button::ConnectedOnLeft);
    compareButton.setColour(juce::TextButton::textColourOffId,signalBlue);
    status.setColour(juce::Label::textColourId, muted);
    status.setFont(juce::FontOptions(11.5f));
    presetButton.onClick = [this] { showPresetMenu(); };
    saveButton.onClick = [this] { choosePreset(true); };
    undoButton.onClick = [this] { processor.history.undo(); };
    redoButton.onClick = [this] { processor.history.redo(); };
    compareButton.onClick = [this] { processor.selectComparison(!processor.secondComparisonSelected()); };
    copyButton.onClick = [this] { processor.copyComparison(); transientStatus = "Comparison copied"; statusCountdown = 90; };
    optionsButton.onClick = [this] { showOptions(); };
    outputButton.onClick = [this] { outputPanel->setVisible(!outputPanel->isVisible()); outputPanel->toFront(true); };
    resetButton.onClick = [this] { display->clear(); };
    presetButton.setTooltip("Browse ADI-L presets, initialize, or load a preset file.");
    undoButton.setTooltip("Undo last edit (Ctrl+Z)");
    redoButton.setTooltip("Redo last edit (Ctrl+Shift+Z)");
    compareButton.setTooltip("Switch comparison bank. Each bank retains its settings.");
    copyButton.setTooltip("Copy current settings to the other comparison bank.");
    const auto size = processor.getEditorSize();
    setResizable(true, true);
    setResizeLimits(850, 540, 1800, 1100);
    setSize(size.x, size.y);
    timerCallback();
    startTimerHz(30);
}

ADILAudioProcessorEditor::~ADILAudioProcessorEditor()
{
    stopTimer();
    for (auto* child : getChildren())
        if (child != outputPanel.get()) child->removeMouseListener(this);
    processor.history.flushPendingGesture();
    fileChooser.reset();
    setLookAndFeel(nullptr);
}

void ADILAudioProcessorEditor::paint(juce::Graphics& graphics)
{
    graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xff2b2c31),0,0,background,0,float(getHeight()),false));
    graphics.fillRect(getLocalBounds());
    graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xff3a3b41),0,0,juce::Colour(0xff2c2d32),0,64,false));
    graphics.fillRect(0,0,getWidth(),64);
    graphics.setColour(ink);
    graphics.drawHorizontalLine(64,0,float(getWidth()));
    graphics.setColour(foreground);
    graphics.setFont(juce::FontOptions(22.0f, juce::Font::bold));
    graphics.drawText("ADI-L", 20, 12, 108, 32, juce::Justification::centredLeft);
    graphics.setColour(muted);
    graphics.setFont(juce::FontOptions(10.5f));
    graphics.drawText("DYNAMICS / ADI SUITE", 20, 44, 135, 18, juce::Justification::centredLeft);
    roundedPanel(graphics, gainArea);
    if (gainArea.getHeight() > 300)
    {
        graphics.setColour(raised);
        graphics.drawHorizontalLine(gainArea.getCentreY(), float(gainArea.getX()+12),float(gainArea.getRight()-12));
    }
    if (processor.value(adil::advanced) >= 0.5f)
    {
        roundedPanel(graphics, rackArea);
        graphics.setColour(raised);
        graphics.drawVerticalLine(controls[adil::style]->getX()-3,float(rackArea.getY()+12),float(rackArea.getBottom()-40));
    }
}

void ADILAudioProcessorEditor::resized()
{
    processor.setEditorSize({getWidth(), getHeight()});
    auto bounds = getLocalBounds().reduced(16);
    auto header = bounds.removeFromTop(48);
    header.removeFromLeft(145);
    optionsButton.setBounds(header.removeFromRight(70).reduced(2, 6));
    header.removeFromRight(2);
    copyButton.setBounds(header.removeFromRight(91).reduced(0,6));
    compareButton.setBounds(header.removeFromRight(35).reduced(0,6));
    header.removeFromRight(4);
    redoButton.setBounds(header.removeFromRight(52).reduced(0,6));
    undoButton.setBounds(header.removeFromRight(53).reduced(0,6));
    saveButton.setBounds(header.removeFromRight(53).reduced(0,6));
    presetButton.setBounds(header.reduced(4, 6));
    bounds.removeFromTop(12);
    auto footer = bounds.removeFromBottom(29);
    status.setBounds(footer.removeFromLeft(juce::jmax(200, footer.getWidth() - 292)));
    controls[adil::bypass]->setBounds(footer.removeFromRight(88));
    controls[adil::advanced]->setBounds(footer.removeFromRight(190));
    auto meterBar = bounds.removeFromBottom(56);
    controls[adil::displayMode]->setBounds(meterBar.removeFromLeft(120));
    controls[adil::visualizationScale]->setBounds(meterBar.removeFromLeft(100));
    controls[adil::meterPause]->setBounds(meterBar.removeFromLeft(130).withTrimmedTop(20));
    resetButton.setBounds(meterBar.removeFromLeft(107).withTrimmedTop(23).reduced(3, 0));
    outputButton.setBounds(meterBar.removeFromRight(122).withTrimmedTop(23));
    controls[adil::unity]->setBounds(meterBar.removeFromRight(168).withTrimmedTop(20));
    const auto advancedVisible = processor.value(adil::advanced) >= 0.5f;
    rackArea = advancedVisible ? bounds.removeFromBottom(getHeight() < 640 ? 157 : 167) : juce::Rectangle<int>{};
    constexpr std::array<adil::ParameterIndex, 6> knobs {adil::style, adil::lookahead, adil::attack,
                                                                      adil::release, adil::transientLink, adil::releaseLink};
    for (const auto index : knobs) controls[static_cast<size_t>(index)]->setVisible(advancedVisible);
    for (const auto index : {adil::oversampling, adil::truePeak, adil::dcRemoval, adil::sidechain, adil::audition})
        controls[static_cast<size_t>(index)]->setVisible(advancedVisible);
    if (advancedVisible)
    {
        auto rack = rackArea.reduced(10, 5);
        auto switches = rack.removeFromBottom(32);
        const auto qualityWidth = juce::jmax(126, rack.getWidth() / 6);
        auto quality = rack.removeFromRight(qualityWidth);
        controls[adil::style]->setBounds(quality.removeFromTop(57));
        controls[adil::oversampling]->setBounds(quality);
        for (size_t index = 1; index < knobs.size(); ++index)
            controls[static_cast<size_t>(knobs[index])]->setBounds(rack.removeFromLeft(rack.getWidth() / static_cast<int>(knobs.size() - index)).reduced(2, 0));
        controls[adil::truePeak]->setBounds(switches.removeFromLeft(switches.getWidth() / 4));
        controls[adil::dcRemoval]->setBounds(switches.removeFromLeft(switches.getWidth() / 3));
        controls[adil::sidechain]->setBounds(switches.removeFromLeft(switches.getWidth() / 2));
        controls[adil::audition]->setBounds(switches);
        bounds.removeFromBottom(10);
    }
    gainArea = bounds.removeFromLeft(juce::jlimit(132, 165, getWidth() / 7));
    bounds.removeFromLeft(12);
    displayArea = bounds;
    display->setBounds(displayArea);
    auto gainControls = gainArea.reduced(8);
    controls[adil::gain]->setBounds(gainControls.removeFromTop(gainControls.getHeight() / 2));
    controls[adil::output]->setBounds(gainControls);
    outputPanel->setBounds(getWidth() - 406, getHeight() - 375, 390, 315);
}

void ADILAudioProcessorEditor::timerCallback()
{
    const auto wasAdvanced = controls[adil::attack]->isVisible();
    for (const auto& control : controls) if (control) control->sync();
    if (outputPanel->isVisible()) outputPanel->sync();
    outputButton.setToggleState(outputPanel->isVisible(),juce::dontSendNotification);
    if (wasAdvanced != (processor.value(adil::advanced) >= 0.5f)) resized();
    display->update();
    const int interval = display->isMoving() ? 33 : 100;
    if (getTimerInterval() != interval) startTimer(interval);
    presetButton.setButtonText(processor.presetName());
    undoButton.setEnabled(processor.history.canUndo());
    redoButton.setEnabled(processor.history.canRedo());
    const auto second = processor.secondComparisonSelected();
    compareButton.setButtonText(second ? "B" : "A");
    copyButton.setButtonText(second ? "Copy B > A" : "Copy A > B");
    juce::String message;
    if (display->processingFailed())
        message = "Processing change failed; previous configuration active";
    else if (processor.midiLearnParameter() >= 0)
        message = "Move a MIDI CC to assign " + processor.parameter(static_cast<adil::ParameterIndex>(processor.midiLearnParameter())).getName(64);
    else if (statusCountdown > 0) { --statusCountdown; message = transientStatus; }
    else
        message = juce::String(processor.getSampleRate() / 1000.0, 1) + " kHz  /  "
            + juce::String(processor.getLatencySamples()) + " samples  /  " + juce::String(processor.getMainBusNumOutputChannels()) + " channels";
    status.setColour(juce::Label::textColourId, display->processingFailed() ? reductionRed : muted);
    status.setText(message, juce::dontSendNotification);
}

void ADILAudioProcessorEditor::setParameter(adil::ParameterIndex index, float value)
{
    processor.history.setValue(processor.parameter(index), value);
}

bool ADILAudioProcessorEditor::keyPressed(const juce::KeyPress& key)
{
    if (key.getKeyCode() == juce::KeyPress::escapeKey)
    {
        outputPanel->setVisible(false);
        processor.cancelMidiLearn();
        return true;
    }
    if (key.getModifiers().isCommandDown() && (key.getKeyCode() == 'Z' || key.getKeyCode() == 'z'))
    {
        if (key.getModifiers().isShiftDown()) processor.history.redo();
        else processor.history.undo();
        return true;
    }
    return false;
}

void ADILAudioProcessorEditor::mouseDown(const juce::MouseEvent& event)
{
    if (event.originalComponent != this)
    {
        if (outputPanel->isVisible() && event.originalComponent != outputPanel.get()
            && !outputPanel->isParentOf(event.originalComponent) && event.originalComponent != &outputButton)
            outputPanel->setVisible(false);
        return;
    }
    processor.history.flushPendingGesture();
    outputPanel->setVisible(false);
    grabKeyboardFocus();
}

void ADILAudioProcessorEditor::showPresetMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(theme.get());
    menu.addItem(1, "Initialize");
    menu.addItem(2, "Load ADI-L preset...");
    menu.addItem(3, "Save ADI-L preset...");
    menu.addSeparator();
    auto files = ADILAudioProcessor::presetDirectory().findChildFiles(juce::File::findFiles, false, "*.adi-l");
    std::sort(files.begin(), files.end(), [](const auto& first, const auto& second) { return first.getFileName().compareIgnoreCase(second.getFileName()) < 0; });
    for (int index = 0; index < files.size(); ++index) menu.addItem(100 + index, files[index].getFileNameWithoutExtension());
    if (files.isEmpty()) menu.addItem(4, "No saved user presets", false);
    juce::Component::SafePointer<ADILAudioProcessorEditor> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(presetButton), [safe, files](int result)
    {
        if (safe == nullptr) return;
        if (result == 1) safe->processor.resetToInit();
        else if (result == 2 || result == 3) safe->choosePreset(result == 3);
        else if (result >= 100 && result < 100 + files.size()) safe->showResult(safe->processor.loadPreset(files[result - 100]));
    });
}

void ADILAudioProcessorEditor::choosePreset(bool save)
{
    if (fileChooser) return;
    const auto directory = ADILAudioProcessor::presetDirectory();
    directory.createDirectory();
    fileChooser = std::make_unique<juce::FileChooser>(save ? "Save ADI-L preset" : "Load ADI-L preset",
        save ? directory.getChildFile(juce::File::createLegalFileName(processor.presetName()) + ".adi-l") : directory, "*.adi-l", true);
    const auto chooserFlags = save ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting
                            : juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    juce::Component::SafePointer<ADILAudioProcessorEditor> safe(this);
    fileChooser->launchAsync(chooserFlags, [safe, save](const juce::FileChooser& chooser)
    {
        if (safe == nullptr) return;
        const auto file = chooser.getResult();
        if (file != juce::File{}) safe->showResult(save ? safe->processor.savePreset(file.withFileExtension("adi-l"), file.getFileNameWithoutExtension())
                                                      : safe->processor.loadPreset(file));
        safe->fileChooser.reset();
    });
}

void ADILAudioProcessorEditor::showResult(const juce::Result& result)
{
    transientStatus = result.wasOk() ? "Preset ready" : result.getErrorMessage();
    statusCountdown = result.wasOk() ? 90 : 240;
}

void ADILAudioProcessorEditor::showOptions()
{
    juce::PopupMenu menu, speed, target, learn;
    menu.setLookAndFeel(theme.get());
    optionsButton.setToggleState(true, juce::dontSendNotification);
    menu.addItem(1, "MIDI control", true, processor.value(adil::midiEnabled) >= 0.5f);
    menu.addItem(2, "Cancel MIDI learn", processor.midiLearnParameter() >= 0);
    menu.addItem(3, "Clear MIDI mappings");
    for (int index = 0; index < adil::parameterCount; ++index) learn.addItem(100 + index, processor.parameter(static_cast<adil::ParameterIndex>(index)).getName(64));
    menu.addSubMenu("Learn MIDI CC for", learn);
    for (int index = 0; index < 3; ++index) speed.addItem(10 + index, juce::StringArray{"Fast", "Normal", "Slow"}[index], true,
                                                                    static_cast<int>(processor.value(adil::displaySpeed)) == index);
    menu.addSubMenu("History speed", speed);
    for (int value = -36; value <= -5; ++value) target.addItem(200 - value, juce::String(value) + " LUFS", true, processor.value(adil::loudnessTarget) == value);
    menu.addSubMenu("Loudness target", target);
    menu.addSeparator();
    menu.addItem(6, "Auto playback oversampling budget", true, processor.isPlaybackBudgetEnabled());
    menu.addItem(5, "32x oversampling on offline export", true, processor.value(adil::exportOversampling) >= 0.5f);
    menu.addItem(4, "Output and metering options");
    juce::Component::SafePointer<ADILAudioProcessorEditor> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(optionsButton), [safe](int result)
    {
        if (safe == nullptr) return;
        safe->optionsButton.setToggleState(false, juce::dontSendNotification);
        if (result == 1) safe->setParameter(adil::midiEnabled, safe->processor.value(adil::midiEnabled) < 0.5f ? 1.0f : 0.0f);
        else if (result == 2) safe->processor.cancelMidiLearn();
        else if (result == 3) safe->processor.clearMidiMappings();
        else if (result == 4) { safe->outputPanel->setVisible(true); safe->outputPanel->toFront(true); }
        else if (result == 5) safe->setParameter(adil::exportOversampling, safe->processor.value(adil::exportOversampling) < 0.5f ? 1.0f : 0.0f);
        else if (result == 6) safe->processor.setPlaybackBudgetEnabled(!safe->processor.isPlaybackBudgetEnabled());
        else if (result >= 10 && result <= 12) safe->setParameter(adil::displaySpeed, static_cast<float>(result - 10));
        else if (result >= 100 && result < 100 + adil::parameterCount) safe->processor.armMidiLearn(static_cast<adil::ParameterIndex>(result - 100));
        else if (result >= 205 && result <= 236) safe->setParameter(adil::loudnessTarget, static_cast<float>(200 - result));
    });
}
