#include "PluginEditor.h"
#include "SensitivityCurve.h"
#include "../../../Shared/KnobReset.h"
#include "../../../Shared/PeakReadoutReset.h"
#include "../../../Shared/UndoShortcut.h"

#include <algorithm>
#include <cmath>

namespace
{
const juce::Colour background { 0xff0d0e11 };
const juce::Colour panel { 0xff191a1e };
const juce::Colour border { 0xff393b42 };
const juce::Colour ink { 0xffeceef2 };
const juce::Colour muted { 0xffa0a3ad };
const juce::Colour accentColour { 0xffffa93a };
const juce::Colour coral { 0xffff4a4a };
const std::array<juce::Colour, 6> nodeColours {
    juce::Colour(0xffa9adb6), juce::Colour(0xfff2c53d), juce::Colour(0xff62d36b),
    juce::Colour(0xffc479ff), juce::Colour(0xff4fc3ea), juce::Colour(0xffa9adb6) };

juce::Font font(float size, bool bold = false)
{
    return juce::Font(juce::FontOptions(size, bold ? juce::Font::bold : juce::Font::plain));
}

juce::String nodeParameter(int node, const juce::String& field)
{
    if (node == 0 || node == 5)
    {
        const auto prefix = node == 0 ? juce::String("low") : juce::String("high");
        return field == "Freq" ? prefix : prefix + field;
    }
    return "band" + juce::String(node) + field;
}

float valueOf(const StillAudioProcessor& processor, const juce::String& identifier, float fallback = 0.0f)
{
    if (const auto* value = processor.parameters.getRawParameterValue(identifier))
        return value->load(std::memory_order_relaxed);
    return fallback;
}

void drawPanel(juce::Graphics& graphics, juce::Rectangle<float> bounds)
{
    graphics.setColour(panel);
    graphics.fillRoundedRectangle(bounds, 8.0f);
    graphics.setColour(border);
    graphics.drawRoundedRectangle(bounds, 8.0f, 1.0f);
}
}

StillLookAndFeel::StillLookAndFeel()
{
    setColour(juce::Slider::textBoxTextColourId, ink);
    setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::rotarySliderFillColourId, accentColour);
    setColour(juce::Label::textColourId, ink);
    setColour(juce::TextButton::buttonColourId, panel);
    setColour(juce::TextButton::textColourOffId, muted);
    setColour(juce::TextButton::textColourOnId, background);
    setColour(juce::ComboBox::backgroundColourId, background);
    setColour(juce::ComboBox::outlineColourId, border);
    setColour(juce::ComboBox::textColourId, ink);
    setColour(juce::ComboBox::arrowColourId, muted);
    setColour(juce::PopupMenu::backgroundColourId, panel);
    setColour(juce::PopupMenu::textColourId, ink);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, border);
    setColour(juce::TextEditor::backgroundColourId, panel);
    setColour(juce::TextEditor::textColourId, ink);
    setColour(juce::TextEditor::outlineColourId, accentColour);
    setColour(juce::TooltipWindow::backgroundColourId, panel);
    setColour(juce::TooltipWindow::textColourId, ink);
}

juce::Label* StillLookAndFeel::createSliderTextBox(juce::Slider& slider)
{
    return adi::createCommandResetSliderTextBox(*this, slider);
}

juce::Slider::SliderLayout StillLookAndFeel::getSliderLayout(juce::Slider& slider)
{
    auto layout = juce::LookAndFeel_V4::getSliderLayout(slider);
    if (slider.isRotary() && slider.getWidth() >= 56 && slider.getHeight() >= 44)
    {
        layout.sliderBounds = slider.getLocalBounds();
        layout.textBoxBounds = layout.sliderBounds.withSizeKeepingCentre(juce::jmin(68, slider.getWidth()), 18);
    }
    return layout;
}

void StillLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float position,
                                float start, float end, juce::Slider& slider)
{
    const float radius = juce::jmin(49.0f, .46f * static_cast<float>(juce::jmin(w, h)));
    if (radius < 5.f) return;
    const auto centre = juce::Rectangle<int>(x, y, w, h).toFloat().getCentre();
    const float ring = juce::jmax(3.2f, .13f * radius);
    const float angle = start + position * (end - start);
    const float origin = slider.getMinimum() < 0 && slider.getMaximum() > 0
        ? start + static_cast<float>(slider.valueToProportionOfLength(0)) * (end - start) : start;
    const auto colour = slider.isEnabled() ? slider.findColour(juce::Slider::rotarySliderFillColourId) : muted.darker();
    const float diameter = 2.f * (radius - ring - 2.f);
    auto face = juce::Rectangle<float>(diameter, diameter).withCentre(centre);
    juce::ColourGradient metal(juce::Colour(0xff55565e), face.getX() + .36f * diameter, face.getY() + .26f * diameter,
                                juce::Colour(0xff191a1d), face.getRight(), face.getBottom(), true);
    metal.addColour(.55, juce::Colour(0xff2d2e33));
    g.setGradientFill(metal);
    g.fillEllipse(face);
    juce::Path track, value;
    track.addCentredArc(centre.x, centre.y, radius, radius, 0, start, end, true);
    value.addCentredArc(centre.x, centre.y, radius, radius, 0, juce::jmin(origin, angle), juce::jmax(origin, angle), true);
    const juce::PathStrokeType stroke(ring, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    g.setColour(border); g.strokePath(track, stroke);
    g.setColour(colour); g.strokePath(value, stroke);
    g.drawLine(centre.x + std::sin(angle) * radius * .55f, centre.y - std::cos(angle) * radius * .55f,
               centre.x + std::sin(angle) * radius * .76f, centre.y - std::cos(angle) * radius * .76f, 1.8f);
}

void StillLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& fill,
                                    bool over, bool down)
{
    if (button.getButtonText() == "Power") return;
    const auto bounds = button.getLocalBounds().toFloat().reduced(.5f);
    const bool left = !button.isConnectedOnLeft(), right = !button.isConnectedOnRight();
    juce::Path pill;
    const auto r = bounds.getHeight() * .5f;
    pill.addRoundedRectangle(bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight(), r, r, left, right, left, right);
    g.setColour((button.getToggleState() ? fill : panel).brighter(down ? .12f : over ? .06f : 0.f));
    g.fillPath(pill);
    g.setColour(border);
    g.strokePath(pill, juce::PathStrokeType(1.f));
}


void StillLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& button, bool highlighted, bool down)
{
    const auto name = button.getButtonText();
    const auto centre = button.getLocalBounds().toFloat().getCentre();
    if (name == "Power")
    {
        const auto radius = juce::jmin(8.0f, centre.y * 0.65f);
        juce::Path ring;
        ring.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, 0.48f,
                           juce::MathConstants<float>::twoPi - 0.48f, true);
        g.setColour(button.getToggleState() ? accentColour : muted);
        g.strokePath(ring, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.drawLine(centre.x, centre.y - radius - 2.0f, centre.x, centre.y, 2.2f);
        return;
    }
    if (name == "UNDO" || name == "REDO")
    {
        const float direction = name == "UNDO" ? 1.0f : -1.0f;
        juce::Path arrow;
        arrow.startNewSubPath(centre.x - direction * 7.0f, centre.y - 2.0f);
        arrow.quadraticTo(centre.x + direction * 7.0f, centre.y - 8.0f, centre.x + direction * 7.0f, centre.y + 5.0f);
        arrow.startNewSubPath(centre.x - direction * 3.0f, centre.y - 7.0f);
        arrow.lineTo(centre.x - direction * 7.0f, centre.y - 2.0f);
        arrow.lineTo(centre.x - direction * 2.0f, centre.y + 1.0f);
        g.setColour(button.isEnabled() ? ink : muted.withAlpha(0.45f));
        g.strokePath(arrow, juce::PathStrokeType(1.6f));
        return;
    }
    juce::LookAndFeel_V4::drawButtonText(g, button, highlighted, down);
}

StillControl::StillControl(StillAudioProcessor& owner, const juce::String& parameter,
                           const juce::String& title, const juce::String& suffix, bool)
    : processor(owner)
{
    label.setFont(font(11.0f, true));
    label.setColour(juce::Label::textColourId, muted);
    label.setJustificationType(juce::Justification::centred);
    slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setRotaryParameters(juce::MathConstants<float>::pi * 1.24f, juce::MathConstants<float>::pi * 2.76f, true);
    slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 94, 21);
    slider.setColour(juce::Slider::rotarySliderFillColourId, accentColour);
    slider.setPopupDisplayEnabled(false, false, nullptr);
    addAndMakeVisible(label);
    addAndMakeVisible(slider);
    slider.onDragStart = [this]
    {
        if (!updating && target != nullptr && gesture == nullptr)
            gesture = processor.history.begin(target->getName(100), { target });
    };
    slider.onDragEnd = [this] { gesture.reset(); };
    slider.onImmediateValueChange = [this]
    {
        if (updating || target == nullptr)
            return;
        const auto value = static_cast<float>(slider.getValue());
        if (gesture != nullptr)
        {
            if (!gesture->setValue(*target, value))
                slider.setValue(target->convertFrom0to1(target->getValue()), juce::dontSendNotification);
        }
        else
            processor.history.setValue(*target, value);
    };
    bind(parameter, title, suffix);
}

StillControl::~StillControl() { gesture.reset(); }

void StillControl::bind(const juce::String& parameter, const juce::String& title, const juce::String& suffix)
{
    const juce::ScopedValueSetter<bool> updateScope(updating, true);
    gesture.reset();
    attachment.reset();
    target = nullptr;
    label.setText(title, juce::dontSendNotification);
    slider.setTextValueSuffix(suffix);
    slider.setTitle(title);
    if ((target = processor.parameters.getParameter(parameter)) != nullptr)
    {
        const auto range = target->getNormalisableRange();
        auto* boundParameter = target;
        slider.setNormalisableRange(juce::NormalisableRange<double>(range.start, range.end,
            [boundParameter](double, double, double position) { return static_cast<double>(boundParameter->convertFrom0to1(static_cast<float>(position))); },
            [boundParameter](double, double, double value) { return static_cast<double>(boundParameter->convertTo0to1(static_cast<float>(value))); },
            [range](double, double, double value) { return static_cast<double>(range.snapToLegalValue(static_cast<float>(value))); }));
        slider.textFromValueFunction = [boundParameter](double value)
        {
            return boundParameter->getText(boundParameter->convertTo0to1(static_cast<float>(value)), 0);
        };
        slider.valueFromTextFunction = [boundParameter](const juce::String& text)
        {
            return static_cast<double>(boundParameter->convertFrom0to1(boundParameter->getValueForText(text)));
        };
        if (parameter == "attack" || parameter == "release")
        {
            slider.textFromValueFunction = [](double value)
            {
                return value <= 0.0 ? juce::String("fast") : value >= 10.0 ? juce::String("slow") : juce::String(value, 1);
            };
            slider.valueFromTextFunction = [](const juce::String& text)
            {
                const auto value = text.trim();
                return value.equalsIgnoreCase("fast") ? 0.0 : value.equalsIgnoreCase("slow") ? 10.0 : value.getDoubleValue();
            };
        }
        else if (parameter.endsWith("Freq") || parameter == "low" || parameter == "high")
            slider.textFromValueFunction = [](double value) { return juce::String(juce::roundToInt(value)); };
        else if (parameter.endsWith("Q"))
            slider.textFromValueFunction = [](double value) { return juce::String(value, 2); };
        slider.updateText();
        adi::enableCommandClickReset(slider, *target);
        slider.setDescription(target->getName(100));
        slider.setTooltip(target->getName(100));
        attachment = std::make_unique<juce::ParameterAttachment>(*target,
            [this](float value) { slider.setValue(value, juce::dontSendNotification); });
        attachment->sendInitialUpdate();
        setEnabled(true);
    }
    else
        setEnabled(false);
}

void StillControl::resized()
{
    auto area = getLocalBounds();
    label.setBounds(area.removeFromTop(20));
    slider.setBounds(area);
}

StillChoice::StillChoice(StillAudioProcessor& owner, const juce::String& parameter,
                         const juce::String& title, bool useSegments)
    : processor(owner), segmented(useSegments)
{
    label.setFont(font(10.5f, true));
    label.setColour(juce::Label::textColourId, muted);
    label.setJustificationType(juce::Justification::centredLeft);
    choice.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(label);
    addChildComponent(choice);
    for (size_t index = 0; index < buttons.size(); ++index)
    {
        auto& button = buttons[index];
        button.setColour(juce::TextButton::buttonOnColourId, accentColour);
        button.onClick = [this, index] { choice.setSelectedId(static_cast<int>(index) + 1, juce::sendNotificationSync); };
        addChildComponent(button);
    }
    choice.onChange = [this]
    {
        if (target != nullptr)
            processor.history.setValue(*target, static_cast<float>(choice.getSelectedItemIndex()));
        updateButtons();
    };
    bind(parameter, title);
}

void StillChoice::bind(const juce::String& parameter, const juce::String& title)
{
    attachment.reset();
    target = nullptr;
    label.setText(title, juce::dontSendNotification);
    choice.clear(juce::dontSendNotification);
    if (auto* choiceParameter = dynamic_cast<juce::AudioParameterChoice*>(processor.parameters.getParameter(parameter)))
    {
        target = choiceParameter;
        choice.addItemList(choiceParameter->choices, 1);
        segmentCount = (segmented || parameter.endsWith("Slope")) && choice.getNumItems() <= static_cast<int>(buttons.size())
                     ? choice.getNumItems() : 0;
        for (int index = 0; index < segmentCount; ++index)
        {
            auto& button = buttons[static_cast<size_t>(index)];
            const auto text = choice.getItemText(index);
            button.setButtonText(parameter.endsWith("Slope") ? text.upToFirstOccurrenceOf(" ", false, false) : text);
            button.setTitle(title + " " + text);
            button.setConnectedEdges((index > 0 ? juce::Button::ConnectedOnLeft : 0)
                                   | (index + 1 < segmentCount ? juce::Button::ConnectedOnRight : 0));
        }
        attachment = std::make_unique<juce::ParameterAttachment>(*target, [this](float value)
        {
            choice.setSelectedItemIndex(juce::roundToInt(value), juce::dontSendNotification);
            updateButtons();
        });
        attachment->sendInitialUpdate();
        choice.setTooltip(target->getName(100));
        setEnabled(true);
    }
    else
        setEnabled(false);
    if (target == nullptr) segmentCount = 0;
    choice.setVisible(segmentCount == 0);
    for (size_t index = 0; index < buttons.size(); ++index)
        buttons[index].setVisible(static_cast<int>(index) < segmentCount);
    updateButtons();
    resized();
}

StillToggleAttachment::StillToggleAttachment(StillAudioProcessor& processor,
                                             const juce::String& identifier, juce::TextButton& owner, bool reverseState)
    : button(owner), inverted(reverseState), attachment(*processor.parameters.getParameter(identifier),
        [this](float value) { button.setToggleState((value >= 0.5f) != inverted, juce::dontSendNotification); })
{
    auto* parameter = processor.parameters.getParameter(identifier);
    button.onClick = [&processor, parameter, this]
    {
        processor.history.setValue(*parameter, button.getToggleState() != inverted ? 1.0f : 0.0f);
    };
    attachment.sendInitialUpdate();
}

StillToggleAttachment::~StillToggleAttachment() { button.onClick = nullptr; }

void StillChoice::updateButtons()
{
    for (size_t index = 0; index < buttons.size(); ++index)
        buttons[index].setToggleState(choice.getSelectedId() == static_cast<int>(index) + 1, juce::dontSendNotification);
}

void StillChoice::resized()
{
    auto area = getLocalBounds();
    if (label.getText().isNotEmpty())
        label.setBounds(area.removeFromTop(19));
    else
        label.setBounds({});
    choice.setBounds(area);
    for (int index = 0; index < segmentCount; ++index)
        buttons[static_cast<size_t>(index)].setBounds(area.removeFromLeft(area.getWidth() / (segmentCount - index)));
}

StillSpectrum::StillSpectrum(StillAudioProcessor& owner) : processor(owner)
{
    setTitle("Sensitivity curve, input spectrum and resonance reduction");
    setDescription("Drag nodes to adjust frequency and sensitivity. Scroll to change Q. Double-click to enable or disable a node.");
}

StillSpectrum::~StillSpectrum() { endDrag(); }

juce::Rectangle<float> StillSpectrum::getPlot() const
{
    return getLocalBounds().toFloat().reduced(24.0f, 12.0f).withTrimmedTop(31.0f).withTrimmedBottom(22.0f);
}

float StillSpectrum::frequencyToX(float frequency) const
{
    const auto plot = getPlot();
    return plot.getX() + plot.getWidth() * juce::jlimit(0.0f, 1.0f, std::log10(juce::jmax(20.0f, frequency) / 20.0f) / 3.0f);
}

float StillSpectrum::sensitivityToY(float sensitivity) const
{
    const auto plot = getPlot();
    return juce::jlimit(plot.getY(), plot.getBottom(), plot.getY() + plot.getHeight() * (0.42f - sensitivity * 0.025f));
}

juce::Point<float> StillSpectrum::nodePosition(int node) const
{
    const auto frequency = valueOf(processor, nodeParameter(node, "Freq"), node == 0 ? 450.0f : 16000.0f);
    const auto sensitivity = node == 0 || node == 5 ? 0.0f : valueOf(processor, nodeParameter(node, "Sens"));
    return { frequencyToX(frequency), sensitivityToY(sensitivity) };
}

int StillSpectrum::hitNode(juce::Point<float> position) const
{
    const auto selectedDistance = position.getDistanceFrom(nodePosition(selectedNode));
    auto nearest = selectedDistance < 18.0f ? selectedNode : -1;
    auto distance = juce::jmin(18.0f, selectedDistance);
    for (int node = 0; node < 6; ++node)
    {
        const auto candidate = position.getDistanceFrom(nodePosition(node));
        if (candidate < distance)
        {
            nearest = node;
            distance = candidate;
        }
    }
    return nearest;
}

bool StillSpectrum::refreshControlValues()
{
    const auto& params = processor.getParameters();
    auto changed = lastControlValues.size() != static_cast<size_t>(params.size());
    if (changed) lastControlValues.resize(static_cast<size_t>(params.size()));
    for (int i = 0; i < params.size(); ++i)
    {
        const auto value = params[i]->getValue();
        auto& previous = lastControlValues[static_cast<size_t>(i)];
        if (previous != value) { previous = value; changed = true; }
    }
    const auto channels = processor.getMainBusNumInputChannels() > 1 ? 2 : 1;
    const auto rate = processor.getSampleRate();
    changed = changed || rate != lastCurveRate || channels != lastCurveChannels || lastCurveBounds != getPlot();
    curveDirty = curveDirty || changed;
    return changed;
}

void StillSpectrum::refreshDisplay()
{
    auto changed = refreshControlValues();
    const auto range = juce::jmax(2, static_cast<int>(std::ceil(processor.engine.getMaximumReduction() / 12.0f)));
    if (range != lastRange) { lastRange = range; changed = true; }
    for (int i = 0; i < still::ResonanceEngine::displaySize; ++i)
    {
        const auto spectrumValue = processor.engine.getSpectrum(i);
        const auto reduction = processor.engine.getReduction(i);
        const auto index = static_cast<size_t>(i);
        if (lastSpectrum[index] != spectrumValue || lastReduction[index] != reduction)
        {
            lastSpectrum[index] = spectrumValue;
            lastReduction[index] = reduction;
            changed = true;
        }
    }
    if (changed) repaint();
}

void StillSpectrum::paint(juce::Graphics& graphics)
{
    const auto parameters = processor.readParameters();
    graphics.fillAll(background);
    graphics.setColour(border);
    graphics.drawRect(getLocalBounds(), 1);
    graphics.setFont(font(10.5f, true));
    graphics.setColour(ink);
    graphics.drawText("SENSITIVITY", 16, 12, 130, 18, juce::Justification::centredLeft);
    graphics.setColour(accentColour);
    graphics.drawText(parameters.sidechain ? "DETECTOR dBFS" : "INPUT dBFS", getWidth() - 264, 12, 110, 18, juce::Justification::centredLeft);
    graphics.setColour(coral);
    graphics.drawText("REDUCTION dB", getWidth() - 138, 12, 122, 18, juce::Justification::centredRight);
    const auto plot = getPlot();
    const auto zero = sensitivityToY(0.0f);
    const auto reductionRange = juce::jmax(24.0f, std::ceil(processor.engine.getMaximumReduction() / 12.0f) * 12.0f);
    graphics.setFont(font(9.5f));
    for (int grid = 0; grid <= 4; ++grid)
    {
        const auto inputY = plot.getY() + plot.getHeight() * static_cast<float>(grid) / 4.0f;
        graphics.setColour(border.withAlpha(0.45f));
        graphics.drawHorizontalLine(static_cast<int>(inputY), plot.getX(), plot.getRight());
        graphics.setColour(accentColour.withAlpha(0.6f));
        graphics.drawText(juce::String(-grid * 18), static_cast<int>(plot.getX()) + 2,
            static_cast<int>(juce::jmin(inputY + 3.0f, plot.getBottom() - 13.0f)), 26, 13, juce::Justification::centredLeft);
        const auto reductionY = zero + (plot.getBottom() - zero) * static_cast<float>(grid) / 4.0f;
        graphics.setColour(coral.withAlpha(0.75f));
        graphics.drawText(juce::String(-reductionRange * static_cast<float>(grid) / 4.0f, 0),
            static_cast<int>(plot.getRight()) - 29, static_cast<int>(juce::jmin(reductionY + 2.0f, plot.getBottom() - 13.0f)), 26, 13,
            juce::Justification::centredRight);
    }
    const std::array<float, 9> frequencies { 20.0f, 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 20000.0f };
    for (const auto frequency : frequencies)
    {
        const auto position = frequencyToX(frequency);
        graphics.setColour(border.withAlpha(0.55f));
        graphics.drawVerticalLine(static_cast<int>(position), plot.getY(), plot.getBottom());
        graphics.setColour(muted);
        const auto label = frequency >= 1000.0f ? juce::String(frequency / 1000.0f, 0) + "k" : juce::String(frequency, 0);
        graphics.drawText(label, static_cast<int>(position) - 20, static_cast<int>(plot.getBottom()) + 6, 40, 16, juce::Justification::centred);
    }
    graphics.setColour(ink.withAlpha(0.22f));
    graphics.drawHorizontalLine(static_cast<int>(zero), plot.getX(), plot.getRight());

    juce::Path spectrumPath;
    juce::Path reductionPath;
    for (int index = 0; index < still::ResonanceEngine::displaySize; ++index)
    {
        const auto position = plot.getX() + plot.getWidth() * static_cast<float>(index) / (still::ResonanceEngine::displaySize - 1);
        const auto magnitude = juce::jlimit(-72.0f, 0.0f, processor.engine.getSpectrum(index));
        const auto spectrumY = plot.getY() - magnitude * plot.getHeight() / 72.0f;
        const auto reductionY = zero + juce::jlimit(0.0f, reductionRange, processor.engine.getReduction(index)) * (plot.getBottom() - zero) / reductionRange;
        if (index == 0)
        {
            spectrumPath.startNewSubPath(position, spectrumY);
            reductionPath.startNewSubPath(position, reductionY);
        }
        else
        {
            spectrumPath.lineTo(position, spectrumY);
            reductionPath.lineTo(position, reductionY);
        }
    }
    auto spectrumFill = spectrumPath;
    spectrumFill.lineTo(plot.getBottomRight());
    spectrumFill.lineTo(plot.getBottomLeft());
    spectrumFill.closeSubPath();
    graphics.setGradientFill(juce::ColourGradient(ink.withAlpha(0.22f), plot.getTopLeft(), ink.withAlpha(0.025f), plot.getBottomLeft(), false));
    graphics.fillPath(spectrumFill);
    graphics.setColour(ink.withAlpha(0.55f));
    graphics.strokePath(spectrumPath, juce::PathStrokeType(1.1f));
    auto reductionFill = reductionPath;
    reductionFill.lineTo(plot.getRight(), zero);
    reductionFill.lineTo(plot.getX(), zero);
    reductionFill.closeSubPath();
    graphics.setColour(coral.withAlpha(0.23f));
    graphics.fillPath(reductionFill);
    graphics.setColour(coral.withAlpha(0.95f));
    graphics.strokePath(reductionPath, juce::PathStrokeType(1.6f));

    const auto channelCount = processor.getMainBusNumInputChannels() > 1 ? 2 : 1;
    refreshControlValues();
    if (curveDirty)
    {
        lastCurveRate = processor.getSampleRate();
        lastCurveBounds = plot;
        lastCurveChannels = channelCount;
        const still::SensitivityCurve sensitivityCurve(parameters, processor.getSampleRate());
        for (int channel = channelCount - 1; channel >= 0; --channel)
        {
            auto& sensitivity = sensitivityPaths[static_cast<size_t>(channel)];
            sensitivity.clear();
            for (int index = 0; index <= 256; ++index)
            {
                const auto proportion = static_cast<float>(index) / 256.0f;
                const auto frequency = 20.0f * std::pow(1000.0f, proportion);
                const auto position = plot.getX() + plot.getWidth() * proportion;
                const auto response = sensitivityCurve.responseAt(frequency, channelCount == 1 ? -1 : channel);
                const auto curveY = sensitivityToY(std::clamp(20.0f * std::log10(std::max(0.000001f, response)), -120.0f, 48.0f));
                if (index == 0)
                    sensitivity.startNewSubPath(position, curveY);
                else
                    sensitivity.lineTo(position, curveY);
            }
        }
        curveDirty = false;
    }
    for (int channel = channelCount - 1; channel >= 0; --channel)
    {
        graphics.setColour(ink.withAlpha(channel == 0 ? 0.9f : 0.42f));
        graphics.strokePath(sensitivityPaths[static_cast<size_t>(channel)],
                            juce::PathStrokeType(channel == 0 ? 2.2f : 1.0f, juce::PathStrokeType::curved));
    }

    for (int node = 0; node < 6; ++node)
    {
        const auto position = nodePosition(node);
        const auto enabled = valueOf(processor, nodeParameter(node, "Enabled"), 1.0f) >= 0.5f;
        const auto colour = nodeColours[static_cast<size_t>(node)];
        if (node == selectedNode)
        {
            graphics.setColour(colour.withAlpha(0.12f));
            graphics.fillEllipse(juce::Rectangle<float>(33.0f, 33.0f).withCentre(position));
            graphics.setColour(colour.withAlpha(0.6f));
            graphics.drawEllipse(juce::Rectangle<float>(26.0f, 26.0f).withCentre(position), 1.0f);
        }
        const auto bounds = juce::Rectangle<float>(19.0f, 19.0f).withCentre(position);
        graphics.setColour(enabled ? colour : background);
        graphics.fillEllipse(bounds);
        graphics.setColour(colour);
        graphics.drawEllipse(bounds, 1.5f);
        graphics.setFont(font(10.0f, true));
        graphics.setColour(enabled ? background : colour);
        graphics.drawText(node == 0 ? "L" : node == 5 ? "H" : juce::String(node), bounds.toNearestInt(), juce::Justification::centred);
    }
}

void StillSpectrum::setSelectedNode(int node)
{
    selectedNode = juce::jlimit(0, 5, node);
    repaint();
}

void StillSpectrum::endDrag()
{
    gesture.reset();
    draggedParameters.fill(nullptr);
    dragging = false;
}

void StillSpectrum::mouseDown(const juce::MouseEvent& event)
{
    endDrag();
    const auto node = hitNode(event.position);
    if (node < 0)
        return;
    setSelectedNode(node);
    if (onSelectionChanged)
        onSelectionChanged(node);
    draggedParameters[0] = processor.parameters.getParameter(nodeParameter(node, "Freq"));
    if (node > 0 && node < 5)
        draggedParameters[1] = processor.parameters.getParameter(nodeParameter(node, "Sens"));
    gesture = processor.history.begin(node == 0 ? "Low cut node" : node == 5 ? "High cut node" : "Band " + juce::String(node) + " node",
        { draggedParameters[0], draggedParameters[1] });
    dragging = true;
}

void StillSpectrum::mouseDrag(const juce::MouseEvent& event)
{
    if (!dragging)
        return;
    const auto plot = getPlot();
    const auto position = juce::jlimit(0.0f, 1.0f, (event.position.x - plot.getX()) / plot.getWidth());
    if (draggedParameters[0] != nullptr)
        gesture->setValue(*draggedParameters[0], 20.0f * std::pow(1000.0f, position));
    if (draggedParameters[1] != nullptr)
        gesture->setValue(*draggedParameters[1], (sensitivityToY(0.0f) - event.position.y) / (plot.getHeight() * 0.025f));
    repaint();
}

void StillSpectrum::mouseUp(const juce::MouseEvent&) { endDrag(); }

void StillSpectrum::mouseDoubleClick(const juce::MouseEvent& event)
{
    endDrag();
    const auto node = hitNode(event.position);
    if (node >= 0)
        if (auto* parameter = processor.parameters.getParameter(nodeParameter(node, "Enabled")))
        {
            processor.history.setValue(*parameter, parameter->getValue() >= 0.5f ? 0.0f : 1.0f);
            repaint();
        }
}

void StillSpectrum::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    const auto hovered = hitNode(event.position);
    const auto node = hovered >= 0 ? hovered : selectedNode;
    if (auto* parameter = processor.parameters.getParameter(nodeParameter(node, "Q")))
    {
        const auto current = parameter->convertFrom0to1(parameter->getValue());
        processor.history.setValue(*parameter, current * std::exp(wheel.deltaY * (event.mods.isShiftDown() ? 0.5f : 2.0f)));
        repaint();
    }
}

StillAudioProcessorEditor::StillAudioProcessorEditor(StillAudioProcessor& owner)
    : AudioProcessorEditor(owner), processor(owner), spectrum(owner), mode(owner, "mode", "PROCESSING", true),
      depth(owner, "depth", "AMOUNT", "", true),
      sharpness(owner, "sharpness", "FOCUS", ""), selectivity(owner, "selectivity", "BIAS", ""),
      attack(owner, "attack", "ATTACK", ""), release(owner, "release", "RELEASE", ""),
      bandFrequency(owner, "band3Freq", "FREQ", " Hz"), bandSensitivity(owner, "band3Sens", "SENS", " dB", true),
      bandQ(owner, "band3Q", "Q", ""), bandBalance(owner, "band3Balance", "BALANCE", " %"),
      bandType(owner, "band3Type", "CURVE TYPE"), stereoMode(owner, "stereoMode", "STEREO MODE", true),
      stereoLink(owner, "stereoLink", "LINK", " %"), balance(owner, "balance", "BALANCE", " %"),
      resolution(owner, "resolution", "TIME RESOLUTION", true),
      oversampling(owner, "oversampling", "SPECTRAL OVERSAMPLING", true),
      inputTrim(owner, "inputTrim", "INPUT", " dB"),
      mix(owner, "mix", "MIX", " %", true), trim(owner, "trim", "TRIM", " dB"),
      sidechainAttachment(owner, "sidechain", sidechain), bypassAttachment(owner, "bypass", bypass),
      deltaAttachment(owner, "delta", delta), powerAttachment(owner, "bypass", power, true)
{
    setLookAndFeel(&lookAndFeel);
    setWantsKeyboardFocus(true);
    for (auto* component : std::initializer_list<juce::Component*> { &spectrum, &mode, &depth, &sharpness, &selectivity, &attack, &release,
        &bandFrequency, &bandSensitivity, &bandQ, &bandBalance, &bandType, &bandEnabled, &stereoMode, &stereoLink, &balance,
        &resolution, &oversampling, &inputTrim, &mix, &trim, &sidechain, &bypass, &power, &delta, &slotA, &slotB, &copySlot, &undo, &redo,
        &presetBrowser, &savePreset, &loadPreset, &presetStatus })
        addAndMakeVisible(component);
    for (auto* button : { &bandEnabled, &sidechain, &bypass, &power, &delta })
    {
        button->setClickingTogglesState(true);
        button->setColour(juce::TextButton::buttonOnColourId, accentColour);
    }
    for (auto* button : { &slotA, &slotB })
        button->setColour(juce::TextButton::buttonOnColourId, accentColour);
    for (size_t index = 0; index < bandTabs.size(); ++index)
    {
        auto& button = bandTabs[index];
        button.setButtonText(index == 0 ? "L" : index == 5 ? "H" : juce::String(static_cast<int>(index)));
        button.setColour(juce::TextButton::buttonOnColourId, nodeColours[index]);
        button.onClick = [this, index] { selectNode(static_cast<int>(index)); };
        addAndMakeVisible(button);
    }
    savePreset.setConnectedEdges(juce::Button::ConnectedOnRight);
    loadPreset.setConnectedEdges(juce::Button::ConnectedOnLeft);
    slotA.setConnectedEdges(juce::Button::ConnectedOnRight);
    slotB.setConnectedEdges(juce::Button::ConnectedOnLeft);
    undo.setConnectedEdges(juce::Button::ConnectedOnRight);
    redo.setConnectedEdges(juce::Button::ConnectedOnLeft);
    power.setTitle("Processing power");
    power.setTooltip("Enable processing. Linked to Bypass.");
    spectrum.onSelectionChanged = [this](int node) { selectNode(node); };
    selectNode(3);
    bypass.setTooltip("Pass the latency-aligned dry signal.");
    delta.setTooltip("Listen to the component removed by resonance processing.");
    sidechain.setTooltip("Use audio routed to the external sidechain bus as the detector signal.");
    slotA.onClick = [this] { processor.selectComparisonSlot(0); updateComparisonButtons(); updateHistoryButtons(); };
    slotB.onClick = [this] { processor.selectComparisonSlot(1); updateComparisonButtons(); updateHistoryButtons(); };
    copySlot.onClick = [this] { processor.copyComparisonSlot(); };
    slotA.setTooltip("Select comparison bank A.");
    slotB.setTooltip("Select comparison bank B.");
    copySlot.setTooltip("Copy the active bank to the inactive bank.");
    undo.onClick = [this] { processor.history.undo(); updateHistoryButtons(); };
    redo.onClick = [this] { processor.history.redo(); updateHistoryButtons(); };
    processor.history.addChangeListener(this);
    updateHistoryButtons();
    updateComparisonButtons();
    presetBrowser.setTextWhenNothingSelected("Choose preset");
    presetBrowser.setTooltip("Initialize or load one of your saved ADI-Still presets.");
    presetBrowser.onChange = [this]
    {
        const auto selection = presetBrowser.getSelectedId();
        presetBrowser.setSelectedId(0, juce::dontSendNotification);
        if (selection == 1)
            applyPreset(StillPresetStore::factoryInit(processor));
        else if (juce::isPositiveAndBelow(selection - 2, presetFiles.size()))
        {
            StillPresetStore::Preset preset;
            const auto result = StillPresetStore::load(presetFiles[selection - 2], processor, preset);
            if (result.wasOk())
                applyPreset(preset);
            else
                showPresetResult(result, {});
        }
    };
    savePreset.onClick = [this] { choosePresetFile(true); };
    loadPreset.onClick = [this] { choosePresetFile(false); };
    savePreset.setTooltip("Save the current settings as an ADI-Still preset.");
    loadPreset.setTooltip("Load an ADI-Still preset file. Loading can be undone.");
    presetStatus.setFont(font(10.0f));
    presetStatus.setColour(juce::Label::textColourId, muted);
    presetStatus.setText("PRESETS  /  Your settings, saved locally", juce::dontSendNotification);
    refreshPresets();
    const auto rememberedSize = processor.editorSize;
    setResizable(true, true);
    setResizeLimits(1120, 760, 1792, 1216);
    getConstrainer()->setFixedAspectRatio(1120.0 / 760.0);
    setSize(rememberedSize.x, rememberedSize.y);
    startTimerHz(30);
}

StillAudioProcessorEditor::~StillAudioProcessorEditor()
{
    stopTimer();
    processor.displayVisible.store(false, std::memory_order_relaxed);
    processor.history.removeChangeListener(this);
    setLookAndFeel(nullptr);
}

void StillAudioProcessorEditor::selectNode(int node)
{
    selectedNode = juce::jlimit(0, 5, node);
    spectrum.setSelectedNode(selectedNode);
    const auto isCut = selectedNode == 0 || selectedNode == 5;
    bandFrequency.bind(nodeParameter(selectedNode, "Freq"), "FREQ", " Hz");
    bandQ.bind(nodeParameter(selectedNode, "Q"), "Q", "");
    bandSensitivity.setVisible(!isCut);
    bandBalance.setVisible(!isCut);
    if (!isCut)
    {
        bandSensitivity.bind(nodeParameter(selectedNode, "Sens"), "SENS", " dB");
        bandBalance.bind(nodeParameter(selectedNode, "Balance"), "BALANCE", " %");
    }
    bandType.bind(nodeParameter(selectedNode, isCut ? "Slope" : "Type"), isCut ? "SLOPE" : "CURVE TYPE");
    bandEnabledAttachment.reset();
    bandEnabledAttachment = std::make_unique<StillToggleAttachment>(processor,
        nodeParameter(selectedNode, "Enabled"), bandEnabled);
    const auto nodeColour = nodeColours[static_cast<size_t>(selectedNode)];
    bandEnabled.setColour(juce::TextButton::buttonOnColourId, nodeColour);
    for (auto* control : { &bandFrequency, &bandQ, &bandSensitivity, &bandBalance })
        control->setAccent(nodeColour);
    for (size_t index = 0; index < bandTabs.size(); ++index)
        bandTabs[index].setToggleState(static_cast<int>(index) == selectedNode, juce::dontSendNotification);
    repaint();
}

void StillAudioProcessorEditor::timerCallback()
{
    const bool visible = isShowing();
    processor.displayVisible.store(visible, std::memory_order_relaxed);
    const auto stereo = processor.getMainBusNumInputChannels() > 1;
    stereoMode.setEnabled(stereo);
    stereoLink.setEnabled(stereo);
    balance.setEnabled(stereo);
    bandBalance.setEnabled(stereo);
    if (!visible) return;
    spectrum.refreshDisplay();
    const auto peakDb = juce::Decibels::gainToDecibels(processor.engine.getPeak(), -60.0f);
    const auto heldPeakDb = juce::Decibels::gainToDecibels(processor.heldOutputPeak(), -60.0f);
    const int pixels = juce::roundToInt(56.0f * juce::jlimit(0.0f, 1.0f, (peakDb + 60.0f) / 60.0f))
                     + (peakDb > 0.0f ? 57 : 0);
    const int heldPixels = juce::roundToInt(56.0f * juce::jlimit(0.0f, 1.0f, (heldPeakDb + 60.0f) / 60.0f))
                         + (heldPeakDb > 0.0f ? 57 : 0);
    const int reduction = juce::roundToInt(10.0f * processor.heldReduction());
    if (pixels != lastMeterPixels || heldPixels != lastHeldMeterPixels || reduction != lastReductionTenths)
    {
        lastMeterPixels = pixels;
        lastHeldMeterPixels = heldPixels;
        lastReductionTenths = reduction;
        repaint(getLocalBounds().getProportion(juce::Rectangle<float> { 0.74f, 0.0f, 0.26f, 0.07f }));
    }
    updateComparisonButtons();
}

void StillAudioProcessorEditor::changeListenerCallback(juce::ChangeBroadcaster*)
{
    updateHistoryButtons();
    updateComparisonButtons();
}

void StillAudioProcessorEditor::updateHistoryButtons()
{
    undo.setEnabled(processor.history.canUndo());
    redo.setEnabled(processor.history.canRedo());
    undo.setTooltip(undo.isEnabled() ? "Undo: " + processor.history.undoDescription() : "Nothing to undo.");
    redo.setTooltip(redo.isEnabled() ? "Redo: " + processor.history.redoDescription() : "Nothing to redo.");
}

void StillAudioProcessorEditor::updateComparisonButtons()
{
    const bool second = processor.activeComparisonSlot() == 1;
    slotA.setToggleState(!second, juce::dontSendNotification);
    slotB.setToggleState(second, juce::dontSendNotification);
    copySlot.setButtonText(second ? "B > A" : "A > B");
}

juce::Rectangle<int> StillAudioProcessorEditor::scaledLogicalRect(float x, float y, float w, float h) const
{
    const auto scale = juce::AffineTransform::scale(static_cast<float>(getWidth()) / 1120.0f,
                                                    static_cast<float>(getHeight()) / 760.0f);
    return juce::Rectangle<float>(x, y, w, h).transformedBy(scale).toNearestIntEdges();
}

bool StillAudioProcessorEditor::keyPressed(const juce::KeyPress& key)
{
    return adi::handleUndoRedoShortcut(key,
        [this] { processor.history.undo(); updateHistoryButtons(); },
        [this] { processor.history.redo(); updateHistoryButtons(); });
}

void StillAudioProcessorEditor::mouseDown(const juce::MouseEvent& event)
{
    if (adi::handlePeakReadoutClick(event,
            adi::peakReadoutZone(scaledLogicalRect(836.0f, 12.0f, 92.0f, 30.0f), [this] { processor.resetOutputPeakHold(); }),
            adi::peakReadoutZone(scaledLogicalRect(938.0f, 12.0f, 160.0f, 30.0f), [this] { processor.resetReductionHold(); })))
    {
        lastMeterPixels = -1;
        lastHeldMeterPixels = -1;
        lastReductionTenths = -1;
        repaint(getLocalBounds().getProportion(juce::Rectangle<float> { 0.74f, 0.0f, 0.26f, 0.07f }));
    }
}

void StillAudioProcessorEditor::refreshPresets(const juce::File& selected)
{
    presetFiles = StillPresetStore::userPresets();
    if (selected.existsAsFile() && !presetFiles.contains(selected))
        presetFiles.add(selected);
    presetBrowser.clear(juce::dontSendNotification);
    presetBrowser.addItem("Init", 1);
    presetBrowser.addSeparator();
    for (int index = 0; index < presetFiles.size(); ++index)
    {
        presetBrowser.addItem(presetFiles[index].getFileNameWithoutExtension(), index + 2);
        if (presetFiles[index] == selected)
            presetBrowser.setSelectedId(index + 2, juce::dontSendNotification);
    }
}

void StillAudioProcessorEditor::applyPreset(const StillPresetStore::Preset& preset)
{
    const auto validation = StillPresetStore::validate(processor, preset);
    if (validation.failed())
    {
        showPresetResult(validation, {});
        return;
    }
    std::vector<juce::RangedAudioParameter*> targets;
    for (const auto& value : preset.parameters)
        targets.push_back(processor.parameters.getParameter(value.id));
    {
        auto gesture = processor.history.begin("Preset: " + preset.name, targets);
        for (size_t index = 0; index < preset.parameters.size(); ++index)
            gesture->setValue(*targets[index], preset.parameters[index].value);
    }
    updateHistoryButtons();
    presetBrowser.setText("Loaded: " + preset.name, juce::dontSendNotification);
    showPresetResult(juce::Result::ok(), "Loaded " + preset.name);
}

void StillAudioProcessorEditor::showPresetResult(const juce::Result& result, const juce::String& success)
{
    const auto text = result.failed() ? "Preset: " + result.getErrorMessage() : success;
    presetStatus.setColour(juce::Label::textColourId, result.failed() ? coral : muted);
    presetStatus.setText(text, juce::dontSendNotification);
    presetStatus.setTooltip(text);
}

void StillAudioProcessorEditor::choosePresetFile(bool save)
{
    if (presetDialogActive)
        return;
    const auto directory = StillPresetStore::userPresetDirectory();
    const auto created = directory.createDirectory();
    if (created.failed())
    {
        showPresetResult(created, {});
        return;
    }
    presetDialogActive = true;
    savePreset.setEnabled(false);
    loadPreset.setEnabled(false);
    const auto initial = save ? directory.getNonexistentChildFile("Untitled", ".adistill") : directory;
    presetChooser = std::make_unique<juce::FileChooser>(save ? "Save ADI-Still preset" : "Load ADI-Still preset",
                                                       initial, "*.adistill");
    const auto chooserFlags = juce::FileBrowserComponent::canSelectFiles
        | (save ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                : juce::FileBrowserComponent::openMode);
    presetChooser->launchAsync(chooserFlags, [safe = juce::Component::SafePointer<StillAudioProcessorEditor>(this), save](const juce::FileChooser& chooser)
    {
        if (safe == nullptr)
            return;
        safe->presetDialogActive = false;
        safe->savePreset.setEnabled(true);
        safe->loadPreset.setEnabled(true);
        auto file = chooser.getResult();
        if (file == juce::File())
            return;
        if (save)
        {
            if (!file.hasFileExtension("adistill"))
            {
                safe->showPresetResult(juce::Result::fail("Use an .adistill filename when saving."), {});
                return;
            }
            const auto preset = StillPresetStore::capture(safe->processor, file.getFileNameWithoutExtension());
            const auto result = StillPresetStore::save(file, safe->processor, preset);
            if (result.wasOk())
            {
                safe->refreshPresets(file);
                safe->presetBrowser.setText("Saved: " + preset.name, juce::dontSendNotification);
            }
            safe->showPresetResult(result, "Saved " + preset.name);
        }
        else
        {
            StillPresetStore::Preset preset;
            const auto result = StillPresetStore::load(file, safe->processor, preset);
            if (result.wasOk())
            {
                safe->refreshPresets(file);
                safe->applyPreset(preset);
            }
            else
                safe->showPresetResult(result, {});
        }
    });
}

void StillAudioProcessorEditor::paint(juce::Graphics& graphics)
{
    graphics.fillAll(background);
    graphics.addTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / 1120.0f,
                                                      static_cast<float>(getHeight()) / 760.0f));
    graphics.setColour(panel);
    graphics.fillRect(0, 0, 1120, 52);
    graphics.setColour(ink);
    graphics.setFont(font(23.0f, true));
    graphics.drawText("ADI-Still", 46, 5, 150, 42, juce::Justification::centredLeft);
    const auto peakDb = juce::Decibels::gainToDecibels(processor.engine.getPeak(), -60.0f);
    const auto heldPeak = processor.heldOutputPeak();
    const auto heldPeakDb = juce::Decibels::gainToDecibels(heldPeak, -60.0f);
    const auto fill = juce::jlimit(0.0f, 1.0f, (peakDb + 60.0f) / 60.0f);
    const auto heldFill = juce::jlimit(0.0f, 1.0f, (heldPeakDb + 60.0f) / 60.0f);
    graphics.setColour(muted);
    graphics.setFont(font(10.0f, true));
    graphics.drawText("OUT", 836, 15, 27, 24, juce::Justification::centred);
    graphics.setColour(border);
    graphics.fillRoundedRectangle(866.0f, 24.0f, 56.0f, 5.0f, 2.5f);
    graphics.setColour((peakDb > 0.0f || heldPeakDb > 0.0f) ? coral : accentColour);
    graphics.fillRoundedRectangle(866.0f, 24.0f, 56.0f * fill, 5.0f, 2.5f);
    if (heldPeak > 1.0e-5f)
    {
        graphics.setColour(heldPeakDb > 0.0f ? coral : ink);
        graphics.fillRect(866.0f + juce::jlimit(0.0f, 54.0f, 56.0f * heldFill), 22.0f, 2.0f, 9.0f);
    }
    graphics.setColour(muted);
    graphics.drawText("Reduction", 938, 15, 66, 24, juce::Justification::centredLeft);
    graphics.setColour(coral);
    graphics.setFont(font(15.0f, true));
    graphics.drawText(juce::String(processor.heldReduction(), 1) + " dB", 1004, 15, 90, 24, juce::Justification::centredRight);
    drawPanel(graphics, { 16.0f, 64.0f, 1088.0f, 112.0f });
    drawPanel(graphics, { 16.0f, 524.0f, 1088.0f, 100.0f });
    drawPanel(graphics, { 16.0f, 636.0f, 1088.0f, 100.0f });
    graphics.setColour(border);
    graphics.drawVerticalLine(310, 78.0f, 162.0f);
    graphics.drawVerticalLine(866, 78.0f, 162.0f);
    graphics.drawVerticalLine(226, 536.0f, 612.0f);
    graphics.drawVerticalLine(588, 648.0f, 724.0f);
    graphics.setFont(font(12.0f, true));
    graphics.setColour(nodeColours[static_cast<size_t>(selectedNode)]);
    const auto selectedTitle = selectedNode == 0 ? "LOW CUT" : selectedNode == 5 ? "HIGH CUT" : "BAND " + juce::String(selectedNode);
    graphics.drawText(selectedTitle, 32, 569, 179, 18, juce::Justification::centredLeft);
}

void StillAudioProcessorEditor::resized()
{
    processor.editorSize = { getWidth(), getHeight() };
    power.setBounds(12, 12, 32, 30);
    presetBrowser.setBounds(204, 13, 218, 28);
    savePreset.setBounds(430, 13, 58, 28);
    loadPreset.setBounds(488, 13, 58, 28);
    slotA.setBounds(558, 13, 34, 28);
    slotB.setBounds(592, 13, 34, 28);
    copySlot.setBounds(632, 13, 72, 28);
    presetStatus.setBounds(326, 133, 332, 28);
    undo.setBounds(716, 13, 52, 28);
    redo.setBounds(768, 13, 52, 28);
    inputTrim.setBounds(24, 70, 90, 100);
    mix.setBounds(120, 70, 90, 100);
    trim.setBounds(216, 70, 90, 100);
    resolution.setBounds(326, 79, 176, 43);
    oversampling.setBounds(516, 79, 142, 43);
    mode.setBounds(676, 79, 174, 43);
    delta.setBounds(884, 82, 92, 30);
    bypass.setBounds(988, 82, 100, 30);
    sidechain.setBounds(884, 128, 204, 30);
    spectrum.setBounds(16, 188, 1088, 324);
    for (size_t index = 0; index < bandTabs.size(); ++index)
        bandTabs[index].setBounds(32 + static_cast<int>(index) * 31, 536, 27, 24);
    bandEnabled.setBounds(32, 592, 179, 23);
    bandFrequency.setBounds(246, 530, 128, 88);
    bandSensitivity.setBounds(390, 530, 128, 88);
    bandQ.setBounds(534, 530, 112, 88);
    bandBalance.setBounds(662, 530, 128, 88);
    bandType.setBounds(830, 551, 258, 49);
    depth.setBounds(24, 640, 116, 92);
    sharpness.setBounds(148, 640, 100, 92);
    selectivity.setBounds(256, 640, 100, 92);
    attack.setBounds(364, 640, 100, 92);
    release.setBounds(472, 640, 100, 92);
    stereoMode.setBounds(602, 656, 158, 52);
    stereoLink.setBounds(784, 640, 136, 92);
    balance.setBounds(944, 640, 136, 92);
    const auto scale = juce::AffineTransform::scale(static_cast<float>(getWidth()) / 1120.0f,
                                                   static_cast<float>(getHeight()) / 760.0f);
    for (auto* child : getChildren())
        if (dynamic_cast<juce::ResizableCornerComponent*>(child) == nullptr)
            child->setBounds(child->getBounds().toFloat().transformedBy(scale).toNearestIntEdges());
}
