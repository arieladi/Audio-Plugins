#include "Editor.h"
#include "../../../Shared/PeakReadoutReset.h"
#include "../../../Shared/UndoShortcut.h"
#include <cstdlib>
using namespace adiclip;
namespace
{
const juce::Colour background{0xff141518}, panel{0xff26272c}, accent{0xffffa93a}, muted{0xff9a9da6},
    ink{0xffeceef2}, signalBlue{0xff4fc3ea}, clippedRed{0xfff06468}, edge{0xff3c3d43};
const std::array<juce::Colour, 4> bandColours { juce::Colour(0xfff2c53d), juce::Colour(0xff62d36b),
                                                signalBlue, juce::Colour(0xffc479ff) };
}
// An editor-owned popup avoids host desktop clipping and keeps keyboard navigation
// independent of asynchronous ComboBox notifications and polling refreshes.
class ClipChoicePopup final : public juce::Component
{
  public:
    ClipChoicePopup(ClipChoice &box, juce::Component &host) : owner(&box)
    {
        setComponentID("choicePopup");
        setWantsKeyboardFocus(true);
        setTitle(box.getTooltip());
        setBounds(host.getLocalBounds());
        selected = juce::jmax(0, box.getSelectedItemIndex());
        const int count = box.getNumItems(), columns = count > 12 ? 2 : 1;
        const int rows = (count + columns - 1) / columns;
        const auto anchor = host.getLocalArea(&box, box.getLocalBounds());
        const int width = juce::jmax(170, box.getWidth()) * columns, height = rows * 24 + 8;
        const bool above = (bool)box.getProperties().getWithDefault("openAbove", false) ||
                           anchor.getBottom() + height > host.getHeight();
        panelBounds = juce::Rectangle<int>(anchor.getX(), above ? anchor.getY() - height : anchor.getBottom(),
                                           width, height)
                          .constrainedWithin(host.getLocalBounds().reduced(6));
        for (int i = 0; i < count; ++i)
        {
            auto button = std::make_unique<juce::TextButton>(box.getItemText(i));
            button->setWantsKeyboardFocus(false);
            button->setClickingTogglesState(false);
            button->setBounds(panelBounds.getX() + 4 + (i / rows) * (width - 8) / columns,
                              panelBounds.getY() + 4 + (i % rows) * 24, (width - 8) / columns, 24);
            button->onClick = [this, i] { complete(i); };
            addAndMakeVisible(*button);
            buttons.push_back(std::move(button));
        }
        highlight();
    }
    void paint(juce::Graphics &g) override
    {
        g.setColour(panel);
        g.fillRoundedRectangle(panelBounds.toFloat(), 4);
        g.setColour(accent);
        g.drawRoundedRectangle(panelBounds.toFloat(), 4, 1);
    }
    bool keyPressed(const juce::KeyPress &key) override
    {
        const int count = (int)buttons.size();
        if (key.isKeyCode(juce::KeyPress::downKey) || key.isKeyCode(juce::KeyPress::upKey))
        {
            selected = (selected + (key.isKeyCode(juce::KeyPress::downKey) ? 1 : count - 1)) % count;
            highlight();
        }
        else if (key.isKeyCode(juce::KeyPress::returnKey) || key.isKeyCode(juce::KeyPress::spaceKey))
            complete(selected);
        else if (key.isKeyCode(juce::KeyPress::escapeKey))
            complete(-1);
        else
            return false;
        return true;
    }
    void mouseDown(const juce::MouseEvent &e) override
    {
        if (!panelBounds.contains(e.getPosition()))
            complete(-1);
    }
    void inputAttemptWhenModal() override { complete(-1); }

  private:
    juce::Component::SafePointer<ClipChoice> owner;
    std::vector<std::unique_ptr<juce::TextButton>> buttons;
    juce::Rectangle<int> panelBounds;
    int selected = 0;
    void highlight()
    {
        for (int i = 0; i < (int)buttons.size(); ++i)
            buttons[(size_t)i]->setColour(juce::TextButton::buttonColourId,
                                          i == selected ? accent.interpolatedWith(panel, .70f) : panel);
    }
    void complete(int index)
    {
        setVisible(false);
        exitModalState(0);
        if (owner != nullptr)
        {
            owner->hidePopup();
            if (index >= 0)
                owner->setSelectedItemIndex(index, juce::sendNotificationSync);
            if (owner->getPeer() != nullptr)
                owner->grabKeyboardFocus();
        }
    }
};
ClipChoice::ClipChoice() = default;
ClipChoice::~ClipChoice() = default;
bool ClipChoice::editing() const
{
    return popup && popup->isVisible();
}
void ClipChoice::showPopup()
{
    if (!isEnabled() || editing())
        return;
    if (auto *host = findParentComponentOfClass<juce::AudioProcessorEditor>())
    {
        popup = std::make_unique<ClipChoicePopup>(*this, *host);
        host->addAndMakeVisible(*popup);
        popup->toFront(false);
        if (getPeer() != nullptr)
            popup->enterModalState(true, nullptr, false);
    }
}
bool ClipChoice::keyPressed(const juce::KeyPress &key)
{
    if (editing())
        return popup->keyPressed(key);
    if (key.isKeyCode(juce::KeyPress::upKey) || key.isKeyCode(juce::KeyPress::downKey))
    {
        setSelectedItemIndex(
            juce::jlimit(0, getNumItems() - 1,
                         getSelectedItemIndex() + (key.isKeyCode(juce::KeyPress::downKey) ? 1 : -1)),
            juce::sendNotificationSync);
        return true;
    }
    if (key.isKeyCode(juce::KeyPress::returnKey) || key.isKeyCode(juce::KeyPress::spaceKey))
    {
        showPopup();
        return true;
    }
    return juce::ComboBox::keyPressed(key);
}
class ClipValueLabel final : public juce::Label
{
  public:
    explicit ClipValueLabel(juce::Slider &s) : slider(s) {}
    void mouseDown(const juce::MouseEvent &e) override
    {
        if (adi::forwardCommandResetClick(slider, e))
            return;
        juce::Label::mouseDown(e);
    }
    void mouseDrag(const juce::MouseEvent &e) override
    {
        if (!isBeingEdited() && e.getDistanceFromDragStart() > 3)
        {
            const auto event = e.getEventRelativeTo(&slider);
            if (!dragging)
            {
                dragging = true;
                slider.mouseDown(event);
            }
            slider.mouseDrag(event);
        }
    }
    void mouseUp(const juce::MouseEvent &e) override
    {
        if (dragging)
        {
            dragging = false;
            slider.mouseUp(e.getEventRelativeTo(&slider));
        }
        else
            juce::Label::mouseUp(e);
    }
    void mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &wheel) override
    {
        if (!isBeingEdited())
            slider.mouseWheelMove(e.getEventRelativeTo(&slider), wheel);
    }

  private:
    juce::Slider &slider;
    bool dragging = false;
};
juce::Label *ClipLook::createSliderTextBox(juce::Slider &slider)
{
    std::unique_ptr<juce::Label> styled(juce::LookAndFeel_V4::createSliderTextBox(slider));
    auto *label = new ClipValueLabel(slider);
    styled->copyAllExplicitColoursTo(*label);
    label->setJustificationType(juce::Justification::centred);
    label->setKeyboardType(juce::TextInputTarget::decimalKeyboard);
    label->setFont(juce::FontOptions(11.f));
    return label;
}
juce::Slider::SliderLayout ClipLook::getSliderLayout(juce::Slider& slider)
{
    auto layout = juce::LookAndFeel_V4::getSliderLayout(slider);
    if (slider.isRotary() && slider.getWidth() >= 80 && slider.getHeight() >= 76)
    {
        layout.sliderBounds = slider.getLocalBounds();
        layout.textBoxBounds = layout.sliderBounds.withSizeKeepingCentre(64, 18);
    }
    return layout;
}

void ClipLook::drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float position,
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
    g.setColour(edge); g.strokePath(track, stroke);
    g.setColour(colour); g.strokePath(value, stroke);
    g.drawLine(centre.x + std::sin(angle) * radius * .55f, centre.y - std::cos(angle) * radius * .55f,
               centre.x + std::sin(angle) * radius * .76f, centre.y - std::cos(angle) * radius * .76f, 1.8f);
}

void ClipLook::drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& fill,
                                    bool over, bool down)
{
    const auto bounds = button.getLocalBounds().toFloat().reduced(.5f);
    const bool left = !button.isConnectedOnLeft(), right = !button.isConnectedOnRight();
    juce::Path pill;
    const auto r = bounds.getHeight() * .5f;
    pill.addRoundedRectangle(bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight(), r, r, left, right, left, right);
    g.setColour(fill.brighter(down ? .12f : over ? .06f : 0.f));
    g.fillPath(pill);
    g.setColour(edge);
    g.strokePath(pill, juce::PathStrokeType(1.f));
}

void ClipLook::drawToggleButton(juce::Graphics& g, juce::ToggleButton& button, bool over, bool down)
{
    drawButtonBackground(g, button, button.getToggleState() ? accent : background, over, down);
    g.setColour((button.getToggleState() ? background : ink).withMultipliedAlpha(button.isEnabled() ? 1.f : .45f));
    g.setFont(juce::FontOptions(12.f));
    g.drawFittedText(button.getButtonText(), button.getLocalBounds().reduced(3, 0), juce::Justification::centred, 1);
}

void ClipLook::drawComboBox(juce::Graphics& g, int w, int h, bool down, int, int, int, int, juce::ComboBox& box)
{
    const auto bounds = box.getLocalBounds().toFloat().reduced(.5f);
    g.setColour(down ? panel.brighter(.1f) : background); g.fillRoundedRectangle(bounds, 4.f);
    g.setColour(box.hasKeyboardFocus(true) ? accent : edge); g.drawRoundedRectangle(bounds, 4.f, 1.f);
    const float cx = static_cast<float>(w) - 12.f, cy = .5f * static_cast<float>(h);
    juce::Path arrow;
    arrow.startNewSubPath(cx - 3.5f, cy - 2.f); arrow.lineTo(cx, cy + 1.5f); arrow.lineTo(cx + 3.5f, cy - 2.f);
    g.setColour(muted); g.strokePath(arrow, juce::PathStrokeType(1.4f));
}

ClipControl::ClipControl(ClipProcessor &p, int i) : processor(p), index(i)
{
    const auto &d = descriptors()[i];
    setComponentID(d.id);
    setTitle(d.name);
    previous = p.values()[i];
    if (!d.choices.isEmpty() || i == target)
    {
        addAndMakeVisible(choice);
        if (i == target)
            for (int id = 1; id <= 22; ++id)
                choice.addItem(juce::String(ClipProcessor::targetLufs((float)id), 0) + " LUFS", id);
        else
            choice.addItemList(d.choices, 1);
        choice.setTooltip(d.name);
        choice.setWantsKeyboardFocus(true);
        choice.getProperties().set("openAbove", i == online || i == offline || i == target);
        if (i == mode || (i >= bandMode && i < bandMode + 4))
        {
            addAndMakeVisible(previousMode);
            addAndMakeVisible(nextMode);
            previousMode.setTooltip("Previous mode");
            nextMode.setTooltip("Next mode");
            previousMode.onClick = [this]
            { choice.setSelectedId(juce::jmax(1, choice.getSelectedId() - 1), juce::sendNotificationSync); };
            nextMode.onClick = [this]
            { choice.setSelectedId(juce::jmin(8, choice.getSelectedId() + 1), juce::sendNotificationSync); };
        }
        choice.onChange = [this]
        {
            const int id = choice.getSelectedId();
            syncedChoiceId = id;
            const float value = (float)(id - (index == target ? 0 : 1));
            if (id != 0 && value != processor.values()[index])
            {
                begin();
                changed(value);
                finish();
            }
        };
    }
    else if (d.min == 0 && d.max == 1)
    {
        addAndMakeVisible(toggle);
        toggle.setButtonText(i >= bandLink ? (i < solo         ? "Link"
                                              : i < bandBypass ? "Solo"
                                                               : "Bypass")
                                           : d.name);
        toggle.setTooltip(d.name);
        toggle.onClick = [this]
        {
            begin();
            changed(toggle.getToggleState() ? 1.f : 0.f);
            finish();
        };
    }
    else
    {
        addAndMakeVisible(slider);
        slider.setRange(d.min, d.max, d.step);
        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        const auto pi = juce::MathConstants<float>::pi;
        slider.setRotaryParameters(pi * (2.f - 138.f / 180.f), pi * (2.f + 138.f / 180.f), true);
        slider.setBufferedToImage(true);
        if (i >= bandInput && i < bandMode) slider.setColour(juce::Slider::rotarySliderFillColourId, bandColours[(i - bandInput) % 4]);
        slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 95, 22);
        slider.setTooltip(d.name);
        adi::enableCommandClickReset(slider, d.initial);
        slider.setScrollWheelEnabled(true);
        slider.setVelocityModeParameters(1, 0, 0.0, false);
        const bool bandGain = (i >= bandInput && i < bandMix);
        slider.coarsePerPixel = (d.max - d.min) / (d.unit == "dB" ? (bandGain ? 606. : 500.) : 296.);
        slider.finePerPixel = d.unit == "dB" ? .00625 : d.unit == "%" ? .0125 : (d.max - d.min) / 16000.;
        slider.textFromValueFunction = [d](double v)
        { return juce::String(v, d.step < 1 ? 1 : 0) + (d.unit.isEmpty() ? "" : " " + d.unit); };
        slider.valueFromTextFunction = [this, d](const juce::String &s)
        {
            auto text = s.trim().toLowerCase();
            const auto bytes = text.toStdString();
            char *end = nullptr;
            const double v = std::strtod(bytes.c_str(), &end);
            if (end == bytes.c_str() || !std::isfinite(v))
                return slider.getValue();
            auto unit = juce::String(end).trim();
            double scale = 1;
            if (unit == "k" || unit == "khz")
            {
                if (d.unit != "Hz")
                    return slider.getValue();
                scale = 1000;
            }
            else if (unit.isNotEmpty() && unit != d.unit.toLowerCase())
                return slider.getValue();
            // Decimal entry rounds halfway toward the higher value, including negatives.
            const double step = std::round((double)d.step * 1000000.) / 1000000.;
            const double snapped = d.min + step * std::floor((v * scale - d.min) / step + .5 + 1e-9);
            return juce::jlimit((double)d.min, (double)d.max, snapped);
        };
        slider.onDragStart = [this] { begin(); };
        slider.onDragEnd = [this] { finish(); };
        slider.onValueChange = [this] { changed((float)slider.getValue()); };
    }
    if (index == target || index == zoom || (index >= low && index <= high))
        slider.setSliderStyle(juce::Slider::LinearHorizontal);
    sync();
    slider.updateText();
}
ClipControl::~ClipControl()
{
    finish();
}
void ClipControl::begin()
{
    if (active)
        return;
    active = true;
    expires = 0;
    processor.beginControlEdit(index, slider.wheelInProgress);
    processor.parameter(index).beginChangeGesture();
    previous = processor.values()[index];
    companion = -1;
    auto v = processor.values();
    if (v[adiclip::link] > .5f && (index == input || index == output))
        companion = index == input ? output : input;
    for (int b = 0; b < 4; ++b)
        if (v[bandLink + b] > .5f && (index == bandInput + b || index == bandOutput + b))
            companion = index == bandInput + b ? bandOutput + b : bandInput + b;
    if (companion >= 0)
        processor.parameter(companion).beginChangeGesture();
}
void ClipControl::changed(float v)
{
    begin();
    processor.setValue(index, v);
    if (companion >= 0)
    {
        const auto &d = descriptors()[companion];
        processor.setValue(companion,
                           juce::jlimit(d.min, d.max, processor.values()[companion] - (v - previous)));
    }
    previous = v;
    expires = juce::Time::getMillisecondCounterHiRes() + 500;
}
void ClipControl::finish()
{
    if (!active)
        return;
    processor.parameter(index).endChangeGesture();
    if (companion >= 0)
        processor.parameter(companion).endChangeGesture();
    processor.state.copyState();
    active = false;
    expires = 0;
    companion = -1;
}
bool ClipControl::textEditing() const
{
    for (int i = 0; i < slider.getNumChildComponents(); ++i)
        if (auto *l = dynamic_cast<juce::Label *>(slider.getChildComponent(i)))
            if (l->isBeingEdited())
                return true;
    return false;
}
void ClipControl::sync(float v)
{
    if (active && expires > 0 && juce::Time::getMillisecondCounterHiRes() >= expires &&
        !slider.pointerDragging)
        finish();
    if (active || textEditing())
        return;
    previous = v;
    slider.setValue(v, juce::dontSendNotification);
    if (!choice.editing() && choice.getSelectedId() == syncedChoiceId)
    {
        syncedChoiceId = (int)v + (index == target ? 0 : 1);
        choice.setSelectedId(syncedChoiceId, juce::dontSendNotification);
    }
    previousMode.setEnabled(v > 0);
    nextMode.setEnabled(v < 7);
    toggle.setToggleState(v > .5f, juce::dontSendNotification);
}
void ClipControl::paint(juce::Graphics &g)
{
    if (toggle.isVisible())
        return;
    if (index >= low && index <= high) return;
    g.setColour(isEnabled() ? muted : muted.withAlpha(.35f));
    g.setFont(juce::FontOptions(small ? 11.f : 12.f));
    if (inlineField())
    {
        const char *title = index < bandOutput   ? "IN"
                            : index < bandMix    ? "OUT"
                            : index < bandSoften ? "MIX"
                                                 : "SOFT";
        g.setFont(juce::FontOptions(9.f));
        g.drawText(title, getLocalBounds().removeFromLeft(27), juce::Justification::centredLeft);
        return;
    }
    auto label = descriptors()[index].name;
    for (auto prefix : {"Multi InGain", "Multi OutGain", "Multi Soften", "Multi Mix", "Multi Soft Mode"})
        if (label.startsWith(prefix))
            label = juce::String(prefix)
                        .fromFirstOccurrenceOf("Multi ", false, false)
                        .upToLastOccurrenceOf(" ", false, false);
    if (index >= bandInput && index < bandMode + 4)
    {
        if (index < bandOutput)
            label = "INPUT";
        else if (index < bandMix)
            label = "OUTPUT";
        else if (index < bandSoften)
            label = "MIX";
        else if (index < bandMode)
            label = "SOFTEN";
        else
            label = "STYLE";
    }
    if (index == mode)
        label = "STYLE";
    if (index == zoom)
        label = "ZOOM";
    g.drawText(label.toUpperCase(), getLocalBounds().removeFromTop(17), juce::Justification::centred);
}
void ClipControl::resized()
{
    auto r = getLocalBounds();
    if (index >= low && index <= high)
    {
        slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, r.getWidth(), r.getHeight());
        slider.setBounds(r);
        return;
    }
    if (inlineField())
    {
        r.removeFromLeft(27);
        slider.setBounds(r);
        slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, r.getWidth(),
                               juce::jmin(22, r.getHeight()));
        return;
    }
    if (toggle.isVisible())
    {
        toggle.setBounds(r);
        return;
    }
    r.removeFromTop(18);
    choice.setBounds(r.withSizeKeepingCentre(r.getWidth(), 27));
    if (previousMode.isVisible())
    {
        auto row = r.withSizeKeepingCentre(r.getWidth(), juce::jmin(24, r.getHeight()));
        previousMode.setBounds(row.removeFromLeft(20));
        nextMode.setBounds(row.removeFromRight(20));
        choice.setBounds(row.reduced(2, 0));
    }
    slider.setBounds(r);
    slider.setTextBoxStyle(r.getHeight() < 30 ? juce::Slider::TextBoxRight : juce::Slider::TextBoxBelow,
                           false, r.getHeight() < 30 ? 72 : juce::jmax(24, r.getWidth() - 6),
                           juce::jmin(20, r.getHeight()));
}
ClipCrossovers::ClipCrossovers(const std::array<std::unique_ptr<ClipControl>, count>& controls)
    : fields{ controls[low].get(), controls[mid].get(), controls[high].get() }
{
    setComponentID("crossoverStrip");
    setTitle("Band crossovers");
    setDescription("Drag a handle or edit its frequency underneath");
}

ClipCrossovers::~ClipCrossovers() { finish(); }

float ClipCrossovers::xFor(double hz) const
{
    return static_cast<float>(getWidth() * std::log(hz / 20.) / std::log(1000.));
}

void ClipCrossovers::placeFields(juce::Rectangle<int> area)
{
    stripArea = area;
    auto track = area;
    const auto labels = track.removeFromBottom(juce::jmin(18, area.getHeight() / 2));
    setBounds(track);
    std::array<int, 3> order{0, 1, 2};
    for (size_t i = 0; i < fields.size(); ++i)
        lastHz[i] = fields[i]->slider.getValue();
    std::sort(order.begin(), order.end(), [this](int a, int b) {
        return lastHz[a] < lastHz[b] || (lastHz[a] == lastHz[b] && a < b);
    });
    constexpr int fieldWidth = 72, gap = 2;
    int availableLeft = labels.getX();
    for (int rank = 0; rank < 3; ++rank)
    {
        const int id = order[rank];
        const int preferred = labels.getX() + juce::roundToInt(xFor(lastHz[id])) - fieldWidth / 2;
        const int rightLimit = labels.getRight() - fieldWidth - (2 - rank) * (fieldWidth + gap);
        const int x = juce::jlimit(availableLeft, rightLimit, preferred);
        fields[id]->setBounds(x, labels.getY(), fieldWidth, labels.getHeight());
        availableLeft = x + fieldWidth + gap;
    }
    repaint();
}

void ClipCrossovers::refresh()
{
    if (isVisible())
        for (size_t i = 0; i < fields.size(); ++i)
            if (lastHz[i] != fields[i]->slider.getValue()) { placeFields(stripArea); return; }
}

void ClipCrossovers::paint(juce::Graphics& g)
{
    const auto rect = getLocalBounds().toFloat();
    g.setColour(background);
    g.fillRect(rect);
    std::array<float, 5> x{0, xFor(lastHz[0]), xFor(lastHz[1]), xFor(lastHz[2]), rect.getWidth()};
    for (int i = 0; i < 4; ++i)
    {
        if (x[i + 1] <= x[i]) continue;
        const auto band = rect.withLeft(x[i]).withRight(x[i + 1]);
        g.setColour(bandColours[i].withAlpha(.13f)); g.fillRect(band);
        if (band.getWidth() > 100)
        {
            g.setColour(bandColours[i]); g.setFont(juce::FontOptions(10.f));
            g.drawText("BAND " + juce::String(i + 1), band, juce::Justification::centred);
        }
    }
    for (double hz : {50., 100., 200., 500., 1000., 2000., 5000., 10000.})
    {
        g.setColour(juce::Colours::white.withAlpha(.07f));
        g.drawVerticalLine(juce::roundToInt(xFor(hz)), 0, rect.getHeight());
    }
    for (int i = 0; i < 3; ++i)
    {
        const auto at = x[i + 1];
        g.setColour(ink); g.drawLine(at, 0, at, rect.getHeight(), 1.5f);
        g.fillRoundedRectangle(at - 5.f, 2.f, 10.f, juce::jmin(20.f, rect.getHeight() - 4.f), 3.f);
    }
}

void ClipCrossovers::mouseDown(const juce::MouseEvent& event)
{
    finish();
    float distance = 12.f;
    for (int n = 1; n <= 3; ++n)
    {
        const int i = (lastHandle + n) % 3;
        const auto delta = std::abs(event.position.x - xFor(lastHz[i]));
        if (delta < distance) { activeHandle = i; distance = delta; }
    }
    if (activeHandle < 0) return;
    lastHandle = activeHandle;
    dragOffset = event.position.x - xFor(lastHz[activeHandle]);
    fields[activeHandle]->slider.pointerDragging = true;
    fields[activeHandle]->begin();
}

void ClipCrossovers::mouseDrag(const juce::MouseEvent& event)
{
    if (activeHandle < 0 || getWidth() == 0) return;
    const auto fraction = juce::jlimit(0., 1., static_cast<double>(event.position.x - dragOffset) / getWidth());
    fields[activeHandle]->slider.setValue(20. * std::exp(std::log(1000.) * fraction), juce::sendNotificationSync);
    refresh();
}

void ClipCrossovers::finish()
{
    if (activeHandle < 0) return;
    fields[activeHandle]->slider.pointerDragging = false;
    fields[activeHandle]->finish();
    activeHandle = -1;
}

ClipEditor::ClipEditor(ClipProcessor &p) : AudioProcessorEditor(p), processor(p)
{
    const auto restoredSize = p.editorSize;
    four = p.values()[multi] > .5f;
    look.setColour(juce::ResizableWindow::backgroundColourId, background);
    look.setColour(juce::Slider::rotarySliderFillColourId, accent);
    look.setColour(juce::Slider::rotarySliderOutlineColourId, edge);
    look.setColour(juce::Slider::textBoxTextColourId, ink);
    look.setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    look.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    look.setColour(juce::ComboBox::backgroundColourId, panel);
    look.setColour(juce::ComboBox::textColourId, ink);
    look.setColour(juce::ComboBox::outlineColourId, edge);
    look.setColour(juce::PopupMenu::backgroundColourId, panel);
    look.setColour(juce::PopupMenu::textColourId, ink);
    look.setColour(juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha(.25f));
    look.setColour(juce::TextButton::buttonColourId, panel);
    look.setColour(juce::TextButton::textColourOffId, ink);
    look.setColour(juce::ToggleButton::textColourId, ink);
    look.setColour(juce::ToggleButton::tickColourId, accent);
    setLookAndFeel(&look);
    setOpaque(true);
    setWantsKeyboardFocus(true);
    for (int i = 0; i < count; ++i)
    {
        controls[i] = std::make_unique<ClipControl>(p, i);
        addAndMakeVisible(*controls[i]);
    }
    for (auto *b : {&init, &undo, &redo, &ab, &copy, &save, &load, &settings, &applyTarget})
        addAndMakeVisible(b);
    crossovers = std::make_unique<ClipCrossovers>(controls);
    addChildComponent(*crossovers);
    for (auto* first : {&undo, &save}) first->setConnectedEdges(juce::Button::ConnectedOnRight);
    for (auto* last : {&redo, &load}) last->setConnectedEdges(juce::Button::ConnectedOnLeft);
    settings.onClick = [this] { displaySettings(); };
    applyTarget.onClick = [this] { processor.applyLoudnessTarget(); };
    applyTarget.setTooltip(
        "Set the ceiling from measured integrated LUFS. Requires Clip Guard for audible effect.");
    init.onClick = [this] { processor.apply(defaults(), "Init"); };
    undo.onClick = [this]
    {
        for (auto &c : controls)
            c->finish();
        processor.undo.undo();
    };
    redo.onClick = [this]
    {
        for (auto &c : controls)
            c->finish();
        processor.undo.redo();
    };
    ab.onClick = [this] { processor.comparison(!processor.comparisonB()); };
    copy.onClick = [this] { processor.copyComparison(); };
    save.onClick = [this] { choosePreset(true); };
    load.onClick = [this] { choosePreset(false); };
    setResizable(true, true);
    setResizeLimits(780, 428, 2000, 1400);
    setSize(restoredSize.x, juce::jmax(428, restoredSize.y));
    initialising = false;
    resized();
    waveformFrames.reserve(2048);
    processor.displayTelemetry->enable(true);
    waveform.reset(0,float(graph.getWidth()));
    startTimerHz(30);
}
ClipEditor::~ClipEditor()
{
    processor.displayTelemetry->enable(false);
    stopTimer();
    for (auto &c : controls)
        c->finish();
    setLookAndFeel(nullptr);
}
void ClipEditor::resized()
{
    if (!initialising)
        processor.editorSize = {getWidth(), getHeight()};
    four = processor.values()[multi] > .5f;
    const int h = getHeight(), w = getWidth();
    const float stretch = juce::jlimit(0.f, 1.f, (h - 428.f) / 292.f);
    auto height = [stretch](int small, int large)
    { return juce::roundToInt(small + (large - small) * stretch); };
    auto top = juce::Rectangle<int>(165, 12, w - 180, height(26, 32));
    const int buttonWidth = top.getWidth() / 8;
    for (auto *b : {&init, &undo, &redo, &ab, &copy, &save, &load, &settings})
    {
        auto bounds = top.removeFromLeft(buttonWidth);
        if (!b->isConnectedOnLeft()) bounds.removeFromLeft(3);
        if (!b->isConnectedOnRight()) bounds.removeFromRight(3);
        b->setBounds(bounds);
    }
    const int gap = height(4, 8), footerHeight = height(44, 64);
    footerTop = h - footerHeight;
    const int bandHeight = four ? height(146, 232) : 0;
    const int masterHeight = four ? height(80, 162) : height(104, 162);
    const int graphTop = height(52, 76);
    const int masterY = footerTop - gap - bandHeight - (four ? gap : 0) - masterHeight;
    graph = {18, graphTop, w - 220, masterY - gap - graphTop};
    meterTop = graphTop;
    meterRow = juce::jmin(28, graph.getHeight() / 5);
    master = {18, masterY, w - 36, masterHeight};
    const int flagsHeight = height(22, 30);
    const int knobsHeight = masterHeight - flagsHeight - gap;
    const int indices[] = {input, output, soften, threshold, ceiling, mix, midSide};
    const int knobWidth = (master.getWidth() - (four ? 0 : 170)) / (four ? 6 : 7);
    int column = 0;
    for (int i : indices)
    {
        controls[i]->setVisible(i != soften || !four);
        controls[i]->setEnabled(i != threshold || !four);
        if (i == soften && four)
            continue;
        controls[i]->setBounds(master.getX() + column++ * knobWidth, masterY, knobWidth - 6, knobsHeight);
    }
    controls[mode]->setVisible(!four);
    controls[mode]->setBounds(master.getRight() - 165, masterY, 165, knobsHeight);
    for (int k = 0; k < 5; ++k)
    {
        const int flags[] = {adiclip::link, guard, bypass, delta, multi};
        controls[flags[k]]->setBounds(master.getX() + k * master.getWidth() / 5,
                                      master.getBottom() - flagsHeight, master.getWidth() / 5, flagsHeight);
    }
    bandArea = {18, master.getBottom() + gap, w - 36, bandHeight};
    const int crossHeight = height(34, 62), modeHeight = height(34, 46);
    const int switchHeight = height(22, 27);
    const int bandKnobHeight = bandHeight - crossHeight - modeHeight - switchHeight - 6;
    for (int k = low; k <= high; ++k)
    {
        controls[k]->setVisible(four);
        controls[k]->compact(true);
    }
    crossovers->setVisible(four);
    if (four) crossovers->placeFields(bandArea.withHeight(crossHeight).reduced(4, 2));
    const int bw = bandArea.getWidth() / 4;
    for (int b = 0; b < 4; ++b)
    {
        const int x = bandArea.getX() + b * bw;
        for (int group : {bandInput, bandOutput, bandMix, bandSoften, bandMode, bandLink, solo, bandBypass})
            controls[group + b]->setVisible(four);
        controls[bandMode + b]->setBounds(x + 3, bandArea.getY() + crossHeight, bw - 6, modeHeight);
        const int groups[] = {bandInput, bandOutput, bandSoften, bandMix};
        for (int k = 0; k < 4; ++k)
        {
            controls[groups[k] + b]->compact(true);
            if (w < 1000 || h < 620)
                controls[groups[k] + b]->setBounds(x + (k % 2) * bw / 2,
                                                   bandArea.getY() + crossHeight + modeHeight +
                                                       (k / 2) * bandKnobHeight / 2,
                                                   bw / 2 - 3, bandKnobHeight / 2);
            else
                controls[groups[k] + b]->setBounds(x + k * bw / 4, bandArea.getY() + crossHeight + modeHeight,
                                                   bw / 4 - 3, bandKnobHeight);
        }
        const int y = bandArea.getBottom() - switchHeight;
        controls[solo + b]->setBounds(x, y, bw / 3, switchHeight);
        controls[bandBypass + b]->setBounds(x + bw / 3, y, bw / 3, switchHeight);
        controls[bandLink + b]->setBounds(x + 2 * bw / 3, y, bw / 3, switchHeight);
    }
    const int footerY = h - height(42, 56), footerControlHeight = height(38, 48);
    controls[online]->setBounds(18, footerY, 135, footerControlHeight);
    controls[offline]->setBounds(165, footerY, 155, footerControlHeight);
    controls[target]->setBounds(332, footerY, 112, footerControlHeight);
    applyTarget.setBounds(450, h - 30, 86, 22);
    controls[zoom]->setBounds(485, footerY, 95, footerControlHeight);
    controls[zoom]->setVisible(false); // Replaced by the Display scale menu; retain the host parameter for compatibility.
    repaint();
}
void ClipEditor::timerCallback()
{
    const auto values = processor.values();
    const bool now = values[multi] > .5f;
    if (now != four)
    {
        four = now;
        resized();
    }
    for (int i = 0; i < count; ++i) controls[i]->sync(values[i]);
    crossovers->refresh();
    ab.setButtonText(processor.comparisonB() ? "A / B: B" : "A / B: A");
    copy.setButtonText(processor.comparisonB() ? "B > A" : "A > B");
    undo.setEnabled(processor.undo.canUndo());
    redo.setEnabled(processor.undo.canRedo());
    applyTarget.setEnabled(processor.integrated.load() >= -70.f);
    if (processor.tipsEnabled.load() && !tips)
        tips = std::make_unique<juce::TooltipWindow>(this, 650);
    if (!processor.tipsEnabled.load())
        tips.reset();
    // Only the history, meters and status animate; static controls repaint on value changes.
    const double wallNow=juce::Time::getMillisecondCounterHiRes()*.001;
    const double elapsed=lastTick>0?juce::jlimit(0.0,.1,wallNow-lastTick):0;lastTick=wallNow;
    const bool wasMoving=waveformMoving;waveformMoving=false;
    waveform.setMode(static_cast<adil::display::Mode>(processor.historyEnabled.load()?processor.displayMode.load():4));
    auto& frames=waveformFrames;frames.clear();adil::DisplayFrame frame;
    currentReduction = 0;
    while(processor.displayTelemetry->pop(frame)){frames.push_back(frame);waveformMoving |= frame.inputPeak>1.e-8f || frame.outputPeak>1.e-5f; currentReduction = juce::jmax(currentReduction, frame.gainReduction);}
    if(waveformMoving && !frames.empty())
    {
        waveformTime+=elapsed;
        const auto end=double(frames.back().samplePosition)/frames.back().sampleRate;
        for(const auto& f:frames){const auto db=[](float v){return juce::Decibels::gainToDecibels(v,-160.f);};waveform.push(waveformTime+double(f.samplePosition)/f.sampleRate-end,{db(f.inputPeak),db(f.outputPeak),f.gainReduction,f.rms,f.shortTermLUFS,true});}
        waveform.advance(waveformTime,float(graph.getWidth()));
    }
    if(waveformMoving || wasMoving) repaint(graph);
    const int interval=waveformMoving?33:100;
    if(getTimerInterval()!=interval) startTimer(interval);
    const std::array<float, 8> meterValues{ processor.meters[2].load(), processor.meters[3].load(),
        processor.peakHold[0].load(), processor.peakHold[1].load(), processor.clipped.load(),
        processor.integrated.load(), processor.momentary.load(), currentReduction };
    if (meterValues != lastMeterValues)
    {
        lastMeterValues = meterValues;
        repaint(getWidth() - 198, meterTop, 190, graph.getHeight());
    }
    const int latency = processor.getLatencySamples();
    const bool exporting = processor.exporting();
    const int factor = processor.effectiveFactor();
    if (lastLatency != latency || lastExport != exporting || lastFactor != factor)
    {
        lastFactor = factor;
        lastLatency = latency;
        lastExport = exporting;
        repaint(595, footerTop, getWidth() - 600, getHeight() - footerTop);
    }
}
void ClipEditor::paint(juce::Graphics &g)
{
    g.fillAll(background);
    g.setColour(panel);
    g.fillRect(0, 0, getWidth(), graph.getY() - 8);
    g.setColour(ink);
    g.setFont(juce::FontOptions(24.f, juce::Font::bold));
    g.drawText("ADI-Clip", 22, 8, 138, 34, juce::Justification::centredLeft);
    g.setColour(panel);
    g.fillRoundedRectangle(graph.toFloat(), 8);
    g.fillRoundedRectangle(master.toFloat().expanded(3, 4), 8);
    const auto scale=static_cast<adil::display::Scale>(processor.displayScale.load());
    auto y=[&](float db){return graph.getY()+adil::display::levelY(db,scale)*graph.getHeight();};
    if (lastScale != static_cast<int>(scale))
    {
        ticks = adil::display::grid(scale);
        lastScale = static_cast<int>(scale);
    }
    for(const auto& tick:ticks)
    {
        const float yy=graph.getY()+tick.y*graph.getHeight();g.setColour(juce::Colour(0xff33434b));g.drawHorizontalLine(int(yy),float(graph.getX()),float(graph.getRight()));g.setColour(muted);g.setFont(juce::FontOptions(10.f));g.drawText(juce::String(tick.label,0),graph.getRight()-40,int(yy)-13,36,13,juce::Justification::right);
    }
    if (processor.displayMode.load()!=4 && processor.historyEnabled.load() && g.clipRegionIntersects(graph))
    {
        juce::Graphics::ScopedSaveState historyClip(g);
        g.reduceClipRegion(graph);
        waveform.render(waveformColumns,graph.getWidth());
        for(int layer=0;layer<3;++layer)
        {
            auto& path=waveformPaths[layer];path.clear();bool open=false;float lastX=0;
            const float base=layer==2?y(0.f):float(graph.getBottom());
            for(const auto& c:waveformColumns)
            {
                if(!c.valid){if(open){path.lineTo(lastX,base);path.closeSubPath();}open=false;continue;}
                const float xx=graph.getX()+c.x;
                const float db=layer==0?c.inputDb:layer==1?c.outputDb:-c.reductionDb;
                if(!open){path.startNewSubPath(xx,base);open=true;}
                path.lineTo(xx,y(db));lastX=xx;
            }
            if(open){path.lineTo(lastX,base);path.closeSubPath();}
            g.setColour(layer==0?ink.withAlpha(.22f):layer==1?signalBlue.withAlpha(.55f):clippedRed.withAlpha(.55f));
            g.fillPath(path);
        }
        auto& rms=waveformPaths[3];rms.clear();bool started=false;for(const auto& col:waveformColumns){if(!col.valid){started=false;continue;}const auto xx=graph.getX()+col.x,yy=y(col.rmsDb);if(!started){rms.startNewSubPath(xx,yy);started=true;}else rms.lineTo(xx,yy);}g.setColour(ink.withAlpha(.75f));g.strokePath(rms,juce::PathStrokeType(1.f));
        if(waveformMoving && waveform.headVisible()){g.setColour(ink.withAlpha(.5f));g.drawVerticalLine(graph.getX()+int(waveform.headX()),float(graph.getY()),float(graph.getBottom()));}
        waveform.labels(waveformLabels);
        for(const auto& tag:waveformLabels){auto box=juce::Rectangle<float>(graph.getX()+tag.x,y(-tag.reductionDb)+5,43,19);g.setColour(juce::Colour(0xffffba6b).withAlpha(tag.alpha));g.fillRoundedRectangle(box,3);g.setColour(background);g.setFont(juce::FontOptions(10.f));g.drawText("-"+juce::String(tag.reductionDb,1)+" dB",box,juce::Justification::centred);}
    }
    g.setFont(juce::FontOptions(12.f));
    g.setColour(muted);
    g.drawText("INPUT / OUTPUT HISTORY", graph.reduced(10).removeFromTop(18), juce::Justification::left);
    const auto bottom = static_cast<float>(graph.getBottom());
    const auto meterX = static_cast<float>(getWidth() - 196);
    for (int ch = 0; ch < 2; ++ch)
    {
        const float x = meterX + 9.f * static_cast<float>(ch);
        const float level = y(juce::Decibels::gainToDecibels(processor.meters[2 + ch].load(), -160.f));
        const float hold = juce::jlimit(static_cast<float>(graph.getY()), bottom - 1.f,
            y(juce::Decibels::gainToDecibels(processor.peakHold[ch].load(), -160.f)));
        g.setColour(background); g.fillRect(x, static_cast<float>(graph.getY()), 7.f, static_cast<float>(graph.getHeight()));
        g.setColour(signalBlue); g.fillRect(x, level, 7.f, juce::jmax(0.f, bottom - level));
        g.setColour(ink); g.drawHorizontalLine(juce::roundToInt(hold), x, x + 7.f);
    }
    if (currentReduction > 0.f)
    {
        g.setColour(clippedRed);
        g.fillRect(meterX + 21.f, static_cast<float>(graph.getY()), 4.f, y(-currentReduction) - graph.getY());
    }
    const char *labels[] = {"OUTPUT L  /  PEAK HOLD", "OUTPUT R  /  PEAK HOLD", "CLIPPED", "INTEGRATED LUFS",
                            "MOMENTARY LUFS"};
    for (int i = 0; i < 5; ++i)
    {
        const float db = i < 2    ? juce::Decibels::gainToDecibels(processor.peakHold[i].load(), -100.f)
                         : i == 2 ? processor.clipped.load()
                         : i == 3 ? processor.integrated.load()
                                  : processor.momentary.load();
        const int yy = meterTop + i * meterRow;
        g.setColour(muted);
        g.setFont(juce::FontOptions(meterRow < 24 ? 9.f : 10.f));
        g.drawText(labels[i], getWidth() - 160, yy, 142, meterRow < 24 ? 8 : 12, juce::Justification::left);
        g.setColour(i >= 3 ? signalBlue : ink);
        g.setFont(juce::FontOptions(meterRow < 24 ? 10.f : 15.f));
        juce::String text = db <= -100 ? (i >= 3 ? "N/A LU" : "-100.0") : juce::String(db, 1);
        if (i < 2)
        {
            const float instant = juce::Decibels::gainToDecibels(processor.meters[i + 2].load(), -100.f);
            text = (instant <= -100 ? juce::String("-100.0") : juce::String(instant, 1)) + " / " + text;
        }
        if (i < 3)
            text += " dB";
        g.drawText(text, getWidth() - 160, yy + (meterRow < 24 ? 8 : 11), 142, meterRow < 24 ? 10 : 17,
                   juce::Justification::left);
    }
    g.setColour(muted);
    g.setFont(juce::FontOptions(11.f));
    g.drawText(juce::String(JucePlugin_VersionString) + " | " + juce::String(processor.getLatencySamples()) + " smp | " +
                   (processor.exporting() ? "EXPORT " : "LIVE ") + juce::String(processor.effectiveFactor()) + "x",
               595, getHeight() - 34, getWidth() - 610, 25, juce::Justification::right);
}
void ClipEditor::mouseDown(const juce::MouseEvent &e)
{
    const auto rowBox = [&](int row) {
        return juce::Rectangle<int>(getWidth() - 164, meterTop + row * meterRow, 148, meterRow);
    };
    if (adi::handlePeakReadoutClick(e,
            adi::peakReadoutZone(rowBox(0).getUnion(rowBox(1)), [this] { processor.resetMeters(6u); }),
            adi::peakReadoutZone(rowBox(2), [this] { processor.resetMeters(9u); }),
            adi::peakReadoutZone(rowBox(3).getUnion(rowBox(4)), [this] { processor.resetMeters(1u); })))
        repaint(getWidth() - 198, meterTop, 190, graph.getHeight());
}
void ClipEditor::displaySettings()
{
    juce::PopupMenu menu;
    menu.addItem(1, "Waveform history", true, processor.historyEnabled.load());
    menu.addItem(2, "Tooltips", true, processor.tipsEnabled.load());
    menu.addItem(3, "Reset all meters");
    menu.addItem(5, "Limit playback oversampling at high sample rates", true, processor.automaticPlayback());
    juce::PopupMenu modes,scales;
    const char* modeNames[]={"Slow Down","Fast","Slow","Infinite","Off"};
    const char* scaleNames[]={"16 dB","32 dB","48 dB","K-12","K-14","K-20","Loudness"};
    for(int i=0;i<5;++i)modes.addItem(10+i,modeNames[i],true,processor.displayMode.load()==i);
    for(int i=0;i<7;++i)scales.addItem(20+i,scaleNames[i],true,processor.displayScale.load()==i);
    menu.addSubMenu("History mode",modes);menu.addSubMenu("Display scale",scales);
    menu.addSeparator();
    menu.addItem(4, "Audio CPU: " + juce::String(processor.cpuLoad.getLoadAsPercentage(), 1) + "%", false);
    const juce::Component::SafePointer<ClipEditor> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(settings),
                       [safe](int id)
                       {
                           if (!safe)
                               return;
                           if(id>=10 && id<15) safe->processor.displayMode=id-10;
                           if(id>=20 && id<27) safe->processor.displayScale=id-20;
                           safe->repaint();
                           if (id == 1)
                               safe->processor.historyEnabled = !safe->processor.historyEnabled.load();
                           if (id == 2)
                               safe->processor.tipsEnabled = !safe->processor.tipsEnabled.load();
                           if (id == 5)
                               safe->processor.setPlaybackCeiling(!safe->processor.automaticPlayback());
                           if (id == 3)
                               safe->processor.resetMeters();
                       });
}
bool ClipEditor::keyPressed(const juce::KeyPress &k)
{
    return adi::handleUndoRedoShortcut(k,
        [this]
        {
            for (auto &c : controls)
                c->finish();
            processor.state.copyState();
            processor.undo.undo();
        },
        [this]
        {
            for (auto &c : controls)
                c->finish();
            processor.undo.redo();
        });
}
void ClipEditor::choosePreset(bool writing)
{
    auto directory = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                         .getChildFile("ADI Presets/ADI-Clip");
    directory.createDirectory();
    chooser = std::make_unique<juce::FileChooser>(writing ? "Save ADI-Clip preset" : "Load ADI-Clip preset",
                                                  directory, "*.adiclip");
    auto safe = juce::Component::SafePointer<ClipEditor>(this);
    const int flags =
        writing ? (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                   juce::FileBrowserComponent::warnAboutOverwriting)
                : (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles);
    chooser->launchAsync(flags,
                         [safe, writing](const juce::FileChooser &c)
                         {
                             if (!safe)
                                 return;
                             auto f = c.getResult();
                             if (f == juce::File())
                                 return;
                             if (writing)
                                 safe->processor.savePreset(f.withFileExtension("adiclip"));
                             else
                                 safe->processor.loadPreset(f);
                         });
}
