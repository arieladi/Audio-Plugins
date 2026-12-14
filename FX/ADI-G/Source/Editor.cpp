#include "Editor.h"
#include "WindowLayout.h"
#include <algorithm>
#include <cmath>

namespace adig
{
namespace
{
namespace L = layout;
using Tree = juce::AudioProcessorValueTreeState;
using Box = juce::Rectangle<int>;
using Plot = juce::Rectangle<float>;
const juce::Colour windowColour{0xff131316}, barColour{0xff1c1c21}, panelColour{0xff202027}, raised{0xff2a2a33},
    well{0xff141418}, edge{0xff3f3f4b}, textColour{0xffd9d9de}, dim{0xff9696a1}, faint{0xff62626d},
    amber{0xffffb13b}, blue{0xff5ec8ff}, green{0xff62d36b}, red{0xffff625c}, neutral{0xffb4b4be};
const char* const styleNames[]{"Classic", "Clean", "Vocal", "Guitar", "Upward", "Ducking"};
constexpr float pi = juce::MathConstants<float>::pi;

juce::Font font(float px, bool bold = false)
{
    return juce::Font(bold ? juce::FontOptions(px).withStyle("Bold") : juce::FontOptions(px));
}
void textAt(juce::Graphics& g, const juce::String& s, Box box, float px, juce::Colour ink,
            juce::Justification align = juce::Justification::centred, bool bold = false)
{
    g.setColour(ink);
    g.setFont(font(px, bold));
    g.drawText(s, box, align, false);
}
// Text centred on a point.
void textAround(juce::Graphics& g, const juce::String& s, int x, int y, float px, juce::Colour ink, bool bold = false)
{
    textAt(g, s, Box(x - 60, y - 8, 120, 16), px, ink, juce::Justification::centred, bold);
}
float levelY(float db) { return L::zeroY - L::pixelsPerDb * db; }
float transferX(float db)
{
    return L::transferLeft + (L::transferRight - L::transferLeft) * (db + 60.f) / 60.f;
}
float toDb(float amplitude) { return juce::Decibels::gainToDecibels(amplitude, -100.f); }
juce::String shortDb(float db)
{
    if (db <= -99.f) return "-inf dB";
    const float rounded = std::round(db * 10.f) / 10.f;
    return (std::abs(rounded - std::round(rounded)) < .05f ? juce::String(juce::roundToInt(rounded))
                                                          : juce::String(rounded, 1)) + " dB";
}
// A typed value, as a normalised position. Besides what the parameter itself reads ("1k", "250 ms",
// "-inf"): a percentage puts the control at that part of its travel ("50%" is the middle), a
// factor ending in "x" is a level ratio for the decibel and level controls ("2x" is +6 dB), and a
// note name with an optional cents offset is a frequency for the key filter ("A4", "C#3+13").
float noteFrequency(const juce::String& t)
{
    const int length = t.length();
    if (length < 2 || t[0] < 'a' || t[0] > 'g') return 0.f;
    static constexpr std::array<int, 7> semitones{{9, 11, 0, 2, 4, 5, 7}};
    int semitone = semitones[static_cast<std::size_t>(t[0] - 'a')], i = 1;
    if (t[i] == '#') { ++semitone; ++i; }
    else if (t[i] == 'b') { --semitone; ++i; }
    int sign = 1;
    if (i + 1 < length && t[i] == '-' && juce::CharacterFunctions::isDigit(t[i + 1])) { sign = -1; ++i; }
    if (i >= length || !juce::CharacterFunctions::isDigit(t[i])) return 0.f;
    int octave = 0;
    while (i < length && juce::CharacterFunctions::isDigit(t[i])) octave = octave * 10 + static_cast<int>(t[i++] - '0');
    float cents = 0.f;
    if (i < length)
    {
        const auto rest = t.substring(i);
        if ((rest[0] != '+' && rest[0] != '-') || !rest.substring(1).containsOnly("0123456789.")) return 0.f;
        cents = rest.getFloatValue();
    }
    const float note = 12.f * static_cast<float>(sign * octave + 1) + static_cast<float>(semitone) + cents / 100.f;
    return 440.f * std::pow(2.f, (note - 69.f) / 12.f);
}
float typedValue(juce::RangedAudioParameter& p, Control id, const juce::String& typed)
{
    const auto t = typed.trim().toLowerCase().removeCharacters(" ");
    const auto& limits = p.getNormalisableRange();
    auto at = [&](float physical) { return p.convertTo0to1(std::clamp(physical, limits.start, limits.end)); };
    if (t.endsWithChar('%') && t.length() > 1)
        return std::clamp(t.dropLastCharacters(1).getFloatValue() / 100.f, 0.f, 1.f);
    const bool level = id == wet || id == dry || id == input || id == output;
    const bool decibels = id == threshold || id == upwardThreshold || id == range || id == knee ||
                          id == keyLevelL || id == keyLevelR;
    if ((level || decibels) && t.endsWithChar('x') && t.length() > 1)
    {
        const float factor = t.dropLastCharacters(1).getFloatValue();
        if (level) return at(std::max(0.f, factor));
        return factor > 0.f ? at(20.f * std::log10(factor)) : 0.f;
    }
    if (id == highPass || id == lowPass)
        if (const float hz = noteFrequency(t); hz > 0.f) return at(hz);
    return p.getValueForText(typed);
}
juce::String frequencyText(float hz)
{
    return hz < 1000.f ? juce::String(juce::roundToInt(hz)) + " Hz" : juce::String(hz / 1000.f, 1) + " kHz";
}
juce::File library()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("ADI Audio").getChildFile("Presets").getChildFile("ADI-G");
}
Box dialBox(const L::Dial& d) { return Box(d.x - d.radius - 3, d.y - d.radius - 3, 2 * d.radius + 6, 2 * d.radius + 6); }
// A small light, lit or not.
void light(juce::Graphics& g, juce::Point<float> c, bool lit, juce::Colour ink)
{
    g.setColour(lit ? ink : well);
    g.fillEllipse(c.x - 3.5f, c.y - 3.5f, 7.f, 7.f);
    g.setColour(lit ? ink.brighter(.4f) : edge.brighter(.2f));
    g.drawEllipse(c.x - 3.5f, c.y - 3.5f, 7.f, 7.f, 1.f);
}
void raisedButton(juce::Graphics& g, Plot r, bool hover, bool down, float corner = 5.f)
{
    g.setColour(down ? panelColour : (hover ? raised.brighter(.12f) : raised));
    g.fillRoundedRectangle(r.reduced(.5f), corner);
    g.setColour(edge.brighter(hover ? .25f : 0.f));
    g.drawRoundedRectangle(r.reduced(.5f), corner, 1.f);
}
} // namespace

//==============================================================================
struct Editor::Theme final : juce::LookAndFeel_V4
{
    Theme()
    {
        setColour(juce::PopupMenu::backgroundColourId, panelColour);
        setColour(juce::PopupMenu::textColourId, textColour);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, raised.brighter(.2f));
        setColour(juce::PopupMenu::highlightedTextColourId, textColour);
        setColour(juce::PopupMenu::headerTextColourId, dim);
        setColour(juce::BubbleComponent::backgroundColourId, raised);
        setColour(juce::BubbleComponent::outlineColourId, edge);
        setColour(juce::TooltipWindow::textColourId, textColour);
        setColour(juce::TextEditor::backgroundColourId, well);
        setColour(juce::TextEditor::textColourId, textColour);
        setColour(juce::TextEditor::outlineColourId, edge);
        setColour(juce::TextEditor::focusedOutlineColourId, amber);
        setColour(juce::TextEditor::highlightColourId, amber.withAlpha(.35f));
        setColour(juce::CaretComponent::caretColourId, amber);
    }
    // Three kinds of dial: "knob" (a disk with an arc around it), "ring" (the outer pan or mix
    // ring of a combined control) and "inner" (the level knob inside such a ring).
    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float progress, float start, float finish,
                          juce::Slider& slider) override
    {
        const auto bounds = Plot(static_cast<float>(x), static_cast<float>(y), static_cast<float>(w),
                                 static_cast<float>(h));
        const auto c = bounds.getCentre();
        const float outer = std::min(bounds.getWidth(), bounds.getHeight()) * .5f - 1.f;
        if (outer < 4.f) return;
        const auto kind = slider.getProperties()["kind"].toString();
        const bool bipolar = static_cast<bool>(slider.getProperties()["bipolar"]);
        auto ink = slider.findColour(juce::Slider::rotarySliderFillColourId);
        // "dimmed": drawn faint but still turnable (the look-ahead dial while look-ahead is off).
        const bool dimmed = !slider.isEnabled() || static_cast<bool>(slider.getProperties()["dimmed"]);
        if (dimmed) ink = faint;
        const float angle = start + (finish - start) * progress, origin = bipolar ? .5f * (start + finish) : start;
        const bool lit = slider.isMouseOverOrDragging() && slider.isEnabled();
        auto arc = [&](float radius, float from, float to, float thickness, juce::Colour colour)
        {
            if (to - from < .001f) return;
            juce::Path p;
            p.addCentredArc(c.x, c.y, radius, radius, 0.f, from, to, true);
            g.setColour(colour);
            g.strokePath(p, juce::PathStrokeType(thickness, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::rounded));
        };
        if (kind == "ring")
        {
            const float inner = outer * .62f, middle = .5f * (outer + inner), thickness = (outer - inner) * .42f;
            g.setColour(well);
            g.fillEllipse(Plot(2.f * outer, 2.f * outer).withCentre(c));
            g.setColour(edge);
            g.drawEllipse(Plot(2.f * outer, 2.f * outer).withCentre(c).reduced(.5f), 1.f);
            arc(middle, start, finish, thickness, panelColour.brighter(.15f));
            arc(middle, std::min(origin, angle), std::max(origin, angle), thickness, ink.withAlpha(lit ? 1.f : .85f));
            const juce::Point<float> mark(c.x + std::sin(angle) * middle, c.y - std::cos(angle) * middle);
            g.setColour(textColour);
            g.fillEllipse(mark.x - 2.6f, mark.y - 2.6f, 5.2f, 5.2f);
            return;
        }
        const float thickness = std::max(2.f, outer * (kind == "inner" ? .11f : .075f));
        const float track = outer - .5f * thickness;
        arc(track, start, finish, thickness, edge);
        if (static_cast<bool>(slider.getProperties()["meter"]))
        {
            // The threshold dial's ring shows the live detector level on the dial's own scale
            // (green low, through amber, to red at the top); dark while no signal comes in. The
            // pointer alone shows the setting.
            const float level = std::clamp(static_cast<float>(static_cast<double>(slider.getProperties()["level"])), 0.f, 1.f);
            constexpr float steps = 60.f;
            for (int i = 0; i < 60; ++i)
            {
                const float a = static_cast<float>(i) / steps;
                if (a >= level) break;
                const float b = std::min(level, static_cast<float>(i + 1) / steps);
                const float m = .5f * (a + b);
                const auto colour = m < .7f ? green.interpolatedWith(amber, m / .7f)
                                            : amber.interpolatedWith(red, (m - .7f) / .3f);
                juce::Path p;
                p.addCentredArc(c.x, c.y, track, track, 0.f, start + (finish - start) * a,
                                start + (finish - start) * b + .004f, true);
                g.setColour(colour);
                g.strokePath(p, juce::PathStrokeType(thickness, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
            }
        }
        else
            arc(track, std::min(origin, angle), std::max(origin, angle), thickness, ink);
        const float disk = outer - thickness - (kind == "inner" ? 1.5f : 3.f);
        const auto face = Plot(2.f * disk, 2.f * disk).withCentre(c);
        g.setColour(lit ? raised.brighter(.15f) : raised);
        g.fillEllipse(face);
        g.setColour(edge.brighter(.2f));
        g.drawEllipse(face.reduced(.5f), 1.f);
        g.setColour(dimmed ? dim : textColour);
        g.drawLine(c.x + std::sin(angle) * disk * .3f, c.y - std::cos(angle) * disk * .3f,
                   c.x + std::sin(angle) * disk * .82f, c.y - std::cos(angle) * disk * .82f,
                   std::max(1.6f, disk * .07f));
    }
    juce::Font getSliderPopupFont(juce::Slider&) override { return font(12.f); }
    int getSliderPopupPlacement(juce::Slider&) override { return juce::BubbleComponent::above; }
    juce::Font getPopupMenuFont() override { return font(13.f); }
};

//==============================================================================
struct Editor::Knob final : juce::Slider
{
    Knob(Editor& owner, Control id, const char* kind, juce::Colour ink, bool bipolar)
        : ui(owner), control(id), ring(juce::String(kind) == "ring")
    {
        auto* p = ui.parameter(id);
        setName(p->getName(64));
        setComponentID(ids[id]);
        setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        setRotaryParameters(pi * 1.25f, pi * 2.75f, true);
        getProperties().set("kind", kind);
        getProperties().set("bipolar", bipolar);
        setColour(juce::Slider::rotarySliderFillColourId, ink);
        attachment = std::make_unique<Tree::SliderAttachment>(ui.proc.state, ids[id], *this);
        // The hover and drag pop-up shows the name and the value.
        textFromValueFunction = [p](double v)
        { return p->getName(64) + ":  " + p->getText(p->convertTo0to1(static_cast<float>(v)), 32); };
        setPopupDisplayEnabled(true, true, &owner, 1500);
        // Ctrl-click (Cmd-click) returns to the default; a double click types a value.
        setDoubleClickReturnValue(true, static_cast<double>(p->convertFrom0to1(p->getDefaultValue())),
                                  juce::ModifierKeys::commandModifier);
        setScrollWheelEnabled(true);
        setVelocityModeParameters(1.0, 1, 0.0, false); // no modifier switches the drag mode: Alt links
    }
    bool hitTest(int x, int y) override
    {
        const auto c = getLocalBounds().toFloat().getCentre();
        const float r = static_cast<float>(std::min(getWidth(), getHeight())) * .5f;
        const float d = c.getDistanceFrom({static_cast<float>(x), static_cast<float>(y)});
        return ring ? d <= r && d >= r * .62f : d <= r;
    }
    void mouseDoubleClick(const juce::MouseEvent&) override { ui.typeValue(*this, control); }

    // Dragging. Up/down (or right/left) changes the value; a press on the pointer turns the knob
    // by its pointer instead, finer the further the mouse is from the knob. Shift gives fine
    // steps; Alt moves the paired control (the other GAIN or MIX, the other pan, the other level)
    // by the same amount in the opposite direction.
    juce::Point<float> centre() const { return getLocalBounds().toFloat().getCentre(); }
    float radius() const { return static_cast<float>(std::min(getWidth(), getHeight())) * .5f; }
    float angleOf(juce::Point<float> p) const
    {
        const auto c = centre();
        return std::atan2(p.x - c.x, c.y - p.y);
    }
    static float wrap(float a)
    {
        while (a > pi) a -= 2.f * pi;
        while (a < -pi) a += 2.f * pi;
        return a;
    }
    float proportion() { return static_cast<float>(valueToProportionOfLength(getValue())); }
    void moveTo(float p) { setValue(proportionOfLengthToValue(std::clamp(static_cast<double>(p), 0.0, 1.0)), juce::sendNotificationSync); }
    void mouseDown(const juce::MouseEvent& e) override
    {
        if (isEnabled() && e.mods.isLeftButtonDown()) ui.proc.undo.beginNewTransaction(getName());
        juce::Slider::mouseDown(e);
        dragging = isEnabled() && !e.mods.isCommandDown() && !e.mods.isPopupMenu() && e.mods.isLeftButtonDown();
        partner = nullptr;
        if (!dragging) return;
        last = e.position;
        held = proportion();
        const auto& rotary = getRotaryParameters();
        const float pointer = wrap(rotary.startAngleRadians + (rotary.endAngleRadians - rotary.startAngleRadians) * held);
        const float distance = centre().getDistanceFrom(e.position);
        rotating = distance > radius() * .3f && std::abs(wrap(angleOf(e.position) - pointer)) < .4f;
        if (e.mods.isAltDown()) partner = ui.partnerOf(control);
        if (partner != nullptr && !partner->isEnabled()) partner = nullptr;
        if (partner != nullptr)
        {
            partnerHeld = partner->proportion();
            ui.parameter(partner->control)->beginChangeGesture();
        }
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (!dragging) return;
        float delta = 0.f;
        if (rotating)
        {
            const float distance = centre().getDistanceFrom(e.position);
            const auto& rotary = getRotaryParameters();
            if (distance > 3.f)
                delta = wrap(angleOf(e.position) - angleOf(last)) / (rotary.endAngleRadians - rotary.startAngleRadians) *
                        std::min(1.f, radius() / distance);
        }
        else
            delta = ((e.position.x - last.x) - (e.position.y - last.y)) / 250.f;
        if (e.mods.isShiftDown()) delta *= .1f;
        last = e.position;
        held = std::clamp(held + delta, 0.f, 1.f);
        moveTo(held);
        if (partner != nullptr)
        {
            partnerHeld = std::clamp(partnerHeld - delta, 0.f, 1.f);
            partner->moveTo(partnerHeld);
        }
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        juce::Slider::mouseUp(e);
        if (partner != nullptr) ui.parameter(partner->control)->endChangeGesture();
        partner = nullptr;
        dragging = false;
    }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (!isEnabled() || dragging) return;
        float amount = std::abs(wheel.deltaY) >= std::abs(wheel.deltaX) ? wheel.deltaY : -wheel.deltaX;
        if (wheel.isReversed) amount = -amount;
        amount *= e.mods.isShiftDown() ? .015f : .15f;
        if (amount == 0.f) return;
        auto* p = ui.parameter(control);
        p->beginChangeGesture();
        moveTo(proportion() + amount);
        p->endChangeGesture();
    }
    Editor& ui;
    Control control;
    bool ring, dragging = false, rotating = false;
    Knob* partner = nullptr;
    juce::Point<float> last;
    float held = 0.f, partnerHeld = 0.f;
    std::unique_ptr<Tree::SliderAttachment> attachment;
};

//==============================================================================
struct Editor::Hot final : juce::Button
{
    using Painter = std::function<void(juce::Graphics&, Hot&, Plot)>;
    Hot(const juce::String& name, Painter p) : juce::Button(name), painter(std::move(p))
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }
    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        hover = over;
        pressed = down;
        painter(g, *this, getLocalBounds().toFloat());
    }
    bool hover = false, pressed = false;
    Painter painter;
};

//==============================================================================
// The level display: the scrolling input and output levels, the transfer curve, the threshold,
// the level scale and the meter with its peak read-out. It paints in window coordinates.
struct Editor::Display final : juce::Component
{
    explicit Display(Editor& owner) : ui(owner) { setName("Level display"); }
    ~Display() override { endDrag(); }
    juce::Point<float> toWindow(juce::Point<float> p) const { return p + getPosition().toFloat(); }
    float thresholdDb() const { return ui.read(ui.upward ? upwardThreshold : threshold); }
    bool update()
    {
        std::array<float, controlCount> next;
        for (std::size_t i = 0; i < next.size(); ++i) next[i] = ui.read(static_cast<Control>(i));
        const unsigned sequence = ui.proc.published.load(std::memory_order_acquire);
        if (sequence < epoch) epoch = 0;
        const unsigned count = std::min(sequence - epoch, Processor::columns);
        for (unsigned i = 0; i < count; ++i)
            peak = std::max(peak, ui.proc.history[(sequence - count + i) % Processor::columns].out.load());
        const bool redraw = dirty || settings != next || count > 0;
        dirty |= settings != next;
        settings = next;
        epoch = sequence;
        if (redraw) repaint();
        return redraw;
    }
    void paint(juce::Graphics& g) override
    {
        g.addTransform(juce::AffineTransform::translation(static_cast<float>(-getX()), static_cast<float>(-getY())));
        const Plot area(static_cast<float>(L::displayX), static_cast<float>(L::displayY),
                        static_cast<float>(L::displayRight - L::displayX),
                        static_cast<float>(L::displayBottom - L::displayY));
        // No frame: a slightly darker field that fades in from the left, under the level dials.
        const float left = static_cast<float>(L::historyLeft), right = static_cast<float>(L::historyRight);
        const float fadeEnd = left + static_cast<float>(L::historyFade);
        const float floorY = area.getBottom() - 3.f;
        auto fading = [&](juce::Colour ink)
        { return juce::ColourGradient(ink.withAlpha(0.f), left, 0.f, ink, fadeEnd, 0.f, false); };
        g.setGradientFill(fading(well));
        g.fillRect(area.withRight(static_cast<float>(L::displayRight)));
        g.setGradientFill(fading(edge.withAlpha(.35f)));
        for (int d = 0; d >= -60; d -= 12)
            g.fillRect(Plot(left, static_cast<float>(juce::roundToInt(levelY(static_cast<float>(d)))), L::transferRight - left, 1.f));

        // The scrolling levels: input behind, output in front.
        const auto end = ui.proc.published.load(std::memory_order_acquire);
        if (ui.displayOn && end > 0)
        {
            const auto available = std::min(end, Processor::columns);
            const float dx = (right - left) / static_cast<float>(Processor::columns - 1);
            std::array<juce::Path, 2> paths;
            float firstX = 0.f, lastX = 0.f;
            for (unsigned i = 0; i < available; ++i)
            {
                const auto& c = ui.proc.history[(end - available + i) % Processor::columns];
                const float x = left + static_cast<float>(Processor::columns - available + i) * dx;
                const std::array<float, 2> levels{{toDb(c.in.load(std::memory_order_relaxed)),
                                                   toDb(c.out.load(std::memory_order_relaxed))}};
                for (std::size_t k = 0; k < paths.size(); ++k)
                {
                    const float y = std::clamp(levelY(levels[k]), area.getY() + 2.f, floorY);
                    if (i == 0) paths[k].startNewSubPath(x, y);
                    else paths[k].lineTo(x, y);
                }
                if (i == 0) firstX = x;
                lastX = x;
            }
            if (available > 1)
            {
                auto fill = [&](const juce::Path& p, juce::Colour ink)
                {
                    auto shape = p;
                    shape.lineTo(lastX, floorY);
                    shape.lineTo(firstX, floorY);
                    shape.closeSubPath();
                    g.setGradientFill(fading(ink));
                    g.fillPath(shape);
                };
                fill(paths[0], dim.withAlpha(.16f));
                fill(paths[1], blue.withAlpha(.22f));
                g.setGradientFill(fading(blue.withAlpha(.55f)));
                g.strokePath(paths[1], juce::PathStrokeType(1.f));
            }
        }

        // The threshold: a line from the threshold knob, dashed lines across the display.
        const float t = thresholdDb(), ty = levelY(t), tx = transferX(t);
        {
            juce::Path link;
            const float sx = static_cast<float>(L::thresholdDial.x + L::thresholdDial.radius + 2);
            const float sy = static_cast<float>(L::thresholdDial.y);
            link.startNewSubPath(sx, sy);
            link.cubicTo(sx + 50.f, sy, 222.f, ty, 272.f, ty);
            g.setColour(textColour.withAlpha(.28f));
            g.strokePath(link, juce::PathStrokeType(1.f));
            const float dashes[]{4.f, 3.f};
            g.setColour(textColour.withAlpha(.42f));
            g.drawDashedLine({272.f, ty, L::transferRight, ty}, dashes, 2, 1.f);
            g.drawDashedLine({tx, area.getY() + 4.f, tx, levelY(-60.f)}, dashes, 2, 1.f);
        }

        // The transfer curve.
        if (dirty)
        {
            curve.clear();
            closing.clear();
            for (int i = 0; i <= 144; ++i)
            {
                const float level = -72.f + .5f * static_cast<float>(i), x = transferX(level);
                const float y1 = levelY(ui.proc.staticOutputDb(level, false));
                const float y2 = levelY(ui.proc.staticOutputDb(level, true));
                if (i == 0) { curve.startNewSubPath(x, y1); closing.startNewSubPath(x, y2); }
                else { curve.lineTo(x, y1); closing.lineTo(x, y2); }
            }
            dirty = false;
        }
        {
            juce::Graphics::ScopedSaveState clip(g);
            g.reduceClipRegion(Box(juce::roundToInt(transferX(-72.f)), L::displayY + 2,
                                   juce::roundToInt(L::transferRight - transferX(-72.f)) + 3,
                                   juce::roundToInt(levelY(-61.f)) - L::displayY - 2));
            g.setColour(amber.withAlpha(.45f));
            g.strokePath(closing, juce::PathStrokeType(1.2f));
            g.setColour(amber);
            g.strokePath(curve, juce::PathStrokeType(2.f));
        }
        const float nodeY = levelY(ui.proc.staticOutputDb(t, true));
        g.setColour(green);
        g.fillEllipse(tx - 3.5f, nodeY - 3.5f, 7.f, 7.f);

        // Input scale under the curve, level scale beside the meter.
        for (int d = -60; d <= -10; d += 10)
            textAround(g, juce::String(d), juce::roundToInt(transferX(static_cast<float>(d))), L::axisLabelY, 10.5f, dim);
        for (int d = 0; d >= -60; d -= 6)
            textAt(g, juce::String(d), Box(L::scaleRight - 30, juce::roundToInt(levelY(static_cast<float>(d))) - 7, 30, 14),
                   10.5f, dim, juce::Justification::centredRight);

        drawMeter(g, end);
        // The range dial's labels sit where the levels fade in: write them again over the levels
        // (the window draws them in the same place underneath).
        {
            const auto& d = L::rangeDial;
            textAround(g, "100 dB", d.x + d.radius * 6 / 10 + 4, d.labelY, 10.5f, faint.brighter(.2f));
            textAround(g, "RANGE", d.x, d.nameY, 12.5f, textColour, true);
        }
        if (ui.bypassed)
        {
            g.setColour(windowColour.withAlpha(.55f));
            g.fillRect(area.withLeft(fadeEnd));
            g.setGradientFill(fading(windowColour.withAlpha(.55f)));
            g.fillRect(area.withRight(fadeEnd));
        }
    }
    void drawMeter(juce::Graphics& g, unsigned end) const
    {
        std::array<float, 4> levels{{-100.f, -100.f, -100.f, -100.f}};
        if (ui.displayOn && end > 0)
        {
            const auto& c = ui.proc.history[(end - 1) % Processor::columns];
            levels = {{toDb(c.inputL.load()), toDb(c.inputR.load()), toDb(c.outputL.load()), toDb(c.outputR.load())}};
        }
        const int columnW = (L::meterW - 3) / 2;
        for (int ch = 0; ch < 2; ++ch)
        {
            const int x = L::meterX + ch * (columnW + 3);
            for (int y = L::meterBottom; y - 3 >= L::meterTop; y -= 4)
            {
                const float level = (L::zeroY - static_cast<float>(y) + 1.5f) / L::pixelsPerDb;
                const bool out = levels[static_cast<std::size_t>(2 + ch)] >= level;
                const bool in = levels[static_cast<std::size_t>(ch)] >= level;
                const bool over = level > 0.f;
                g.setColour(out ? (over ? red : blue) : (in ? dim.withAlpha(.55f) : (over ? red.withAlpha(.12f) : panelColour)));
                g.fillRect(x, y - 3, columnW, 3);
            }
        }
        const float peakDb = toDb(peak);
        textAround(g, peakDb <= -80.f ? juce::String("-80") : juce::String(peakDb, 1), L::meterX + L::meterW / 2,
                   L::peakY, 10.5f, peakDb > 0.f ? red : dim);
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        endDrag();
        const auto p = toWindow(e.position);
        if (p.x >= static_cast<float>(L::meterX - 4) && p.y <= static_cast<float>(L::meterBottom))
        {
            peak = 0.f; // a click on the meter or its read-out clears the peak
            repaint();
            return;
        }
        const float t = thresholdDb();
        const bool node = juce::Point<float>(transferX(t), levelY(ui.proc.staticOutputDb(t, true))).getDistanceFrom(p) <= 10.f;
        const bool line = p.x >= 272.f && p.x <= L::transferRight && std::abs(p.y - levelY(t)) <= 6.f;
        if (!node && !line) return;
        fromCurve = node;
        gesture = ui.parameter(ui.upward ? upwardThreshold : threshold);
        ui.proc.undo.beginNewTransaction("Threshold");
        gesture->beginChangeGesture();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (gesture == nullptr) return;
        const auto p = toWindow(e.position);
        const float value = fromCurve ? -60.f + 60.f * (p.x - L::transferLeft) / (L::transferRight - L::transferLeft)
                                      : (L::zeroY - p.y) / L::pixelsPerDb;
        const auto& limits = gesture->getNormalisableRange();
        gesture->setValueNotifyingHost(gesture->convertTo0to1(std::clamp(value, limits.start, limits.end)));
        update();
    }
    void mouseUp(const juce::MouseEvent&) override { endDrag(); }
    void endDrag()
    {
        if (gesture != nullptr) gesture->endChangeGesture();
        gesture = nullptr;
    }
    Editor& ui;
    juce::Path curve, closing;
    std::array<float, controlCount> settings{};
    bool dirty = true, fromCurve = false;
    unsigned epoch = 0;
    float peak = 0.f;
    juce::RangedAudioParameter* gesture = nullptr;
};

//==============================================================================
// The key filter bar of the expert panel: the high-pass end at the left, the low-pass end at the
// right; drag an end, drag the lit stretch between them (or Alt-drag) to move both.
struct Editor::KeyBar final : juce::Component
{
    explicit KeyBar(Editor& owner) : ui(owner)
    {
        setName("Key filter");
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
    }
    ~KeyBar() override { endDrag(); }
    Plot bar() const
    {
        return Plot(static_cast<float>(L::keyBarLeft - getX()), 6.f,
                    static_cast<float>(L::keyBarRight - L::keyBarLeft), static_cast<float>(L::keyBarBottom - L::keyBarTop));
    }
    float span() const { return bar().getWidth() - 26.f; }
    float markX(Control id) const { return bar().getX() + 13.f + ui.parameter(id)->getValue() * span(); }
    void paint(juce::Graphics& g) override
    {
        const auto r = bar();
        g.setColour(well);
        g.fillRoundedRectangle(r, 3.f);
        const float hp = markX(highPass), lp = markX(lowPass);
        g.setColour(raised.brighter(.08f));
        g.fillRect(Plot(std::min(hp, lp), r.getY() + 1.f, std::abs(lp - hp), r.getHeight() - 2.f));
        g.setColour(edge.withAlpha(.8f));
        for (float f : {20.f, 50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f, 20000.f})
        {
            const float x = r.getX() + 13.f + std::log(f / 5.f) / std::log(6000.f) * span();
            g.drawVerticalLine(juce::roundToInt(x), r.getY() + 2.f, r.getBottom() - 2.f);
        }
        g.setColour(edge.brighter(.2f));
        g.drawRoundedRectangle(r.reduced(.5f), 3.f, 1.f);
        juce::Path hpEnd, lpEnd;
        hpEnd.addTriangle(hp - 13.f, r.getY() + 1.f, hp - 13.f, r.getBottom() - 1.f, hp + 13.f, r.getBottom() - 1.f);
        lpEnd.addTriangle(lp - 13.f, r.getY() + 1.f, lp + 13.f, r.getY() + 1.f, lp + 13.f, r.getBottom() - 1.f);
        g.setColour(neutral.withAlpha(dragging == highPass || dragging == controlCount ? 1.f : .75f));
        g.fillPath(hpEnd);
        g.setColour(neutral.withAlpha(dragging == lowPass || dragging == controlCount ? 1.f : .75f));
        g.fillPath(lpEnd);
        const float hz = ui.read(highPass), lz = ui.read(lowPass);
        const int labelY = L::keyLabelY - L::keyBarTop + 6 - 8;
        textAt(g, hz <= 5.01f ? juce::String("Off") : frequencyText(hz), Box(juce::roundToInt(r.getX()), labelY, 90, 16),
               12.f, amber, juce::Justification::centredLeft);
        textAt(g, lz >= 29999.f ? juce::String("Off") : frequencyText(lz),
               Box(juce::roundToInt(r.getRight()) - 90, labelY, 90, 16), 12.f, amber, juce::Justification::centredRight);
    }
    bool hitTest(int x, int y) override { return bar().expanded(2.f).contains(static_cast<float>(x), static_cast<float>(y)); }
    Control nearer(float x) const
    {
        return std::abs(x - markX(highPass)) <= std::abs(x - markX(lowPass)) ? highPass : lowPass;
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        endDrag();
        const float x = e.position.x, hp = markX(highPass), lp = markX(lowPass);
        const bool between = x > std::min(hp, lp) + 13.f && x < std::max(hp, lp) - 13.f;
        dragging = e.mods.isAltDown() || between ? controlCount : nearer(x);
        startX = x;
        start = {ui.parameter(highPass)->getValue(), ui.parameter(lowPass)->getValue()};
        ui.proc.undo.beginNewTransaction("Key filter");
        for (auto id : {highPass, lowPass})
            if (dragging == controlCount || dragging == id) ui.parameter(id)->beginChangeGesture();
        repaint();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (dragging == threshold) return; // nothing held
        const float delta = (e.position.x - startX) / span();
        if (dragging == controlCount)
        {
            const float shift = std::clamp(delta, -std::min(start[0], start[1]), 1.f - std::max(start[0], start[1]));
            ui.parameter(highPass)->setValueNotifyingHost(start[0] + shift);
            ui.parameter(lowPass)->setValueNotifyingHost(start[1] + shift);
        }
        else
            ui.parameter(dragging)->setValueNotifyingHost(std::clamp(start[dragging == highPass ? 0 : 1] + delta, 0.f, 1.f));
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override { endDrag(); }
    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        endDrag();
        ui.typeValue(*this, nearer(e.position.x));
    }
    void endDrag()
    {
        for (auto id : {highPass, lowPass})
            if (dragging == controlCount || dragging == id) ui.parameter(id)->endChangeGesture();
        dragging = threshold;
        repaint();
    }
    Editor& ui;
    Control dragging = threshold; // threshold: nothing; controlCount: both ends
    float startX = 0.f;
    std::array<float, 2> start{};
};

//==============================================================================
// "In: 0 dB" and "Out: 0 dB" in the bottom strip: drag up or down to change the level, click to
// open the level and pan knobs, double-click to type a level.
struct Editor::BarLevel final : juce::Component
{
    BarLevel(Editor& owner, int which) : ui(owner), index(which), control(which == 0 ? input : output)
    {
        setName(which == 0 ? "Input level" : "Output level");
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    }
    void paint(juce::Graphics& g) override
    {
        const auto text = juce::String(index == 0 ? "In: " : "Out: ") + shortDb(toDb(ui.read(control)));
        textAt(g, text, getLocalBounds().withTrimmedLeft(10), 12.5f,
               isMouseOver() || ui.openPanel == index ? textColour.brighter(.3f) : textColour,
               juce::Justification::centredLeft);
    }
    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }
    void mouseDown(const juce::MouseEvent&) override
    {
        dragged = false;
        startValue = ui.parameter(control)->getValue();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (!dragged && std::abs(e.getDistanceFromDragStartY()) < 3) return;
        auto* p = ui.parameter(control);
        if (!dragged)
        {
            dragged = true;
            ui.proc.undo.beginNewTransaction(p->getName(64));
            p->beginChangeGesture();
        }
        const float scale = e.mods.isShiftDown() ? .0008f : .004f;
        p->setValueNotifyingHost(std::clamp(startValue - scale * static_cast<float>(e.getDistanceFromDragStartY()), 0.f, 1.f));
        repaint();
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (dragged) ui.parameter(control)->endChangeGesture();
        else if (e.getNumberOfClicks() == 1) ui.togglePanel(index);
        dragged = false;
    }
    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (ui.openPanel == index) ui.togglePanel(index);
        ui.typeValue(*this, control);
    }
    Editor& ui;
    int index;
    Control control;
    bool dragged = false;
    float startValue = 0.f;
};

//==============================================================================
// The pop-up with the input (or output) level knob and its pan ring.
struct Editor::LevelPanel final : juce::Component
{
    LevelPanel(Editor& owner, int which) : ui(owner), index(which) { setName(which == 0 ? "Input" : "Output"); }
    void paint(juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        g.setColour(panelColour);
        g.fillRoundedRectangle(r.reduced(.5f), 6.f);
        g.setColour(edge.brighter(.2f));
        g.drawRoundedRectangle(r.reduced(.5f), 6.f, 1.f);
        const int cx = getWidth() / 2;
        textAround(g, index == 0 ? "INPUT" : "OUTPUT", cx, 12, 11.f, dim, true);
        textAround(g, "0 dB", cx, 26, 10.5f, dim);
        textAt(g, "L", Box(cx - 58, 112, 14, 12), 10.5f, amber);
        textAt(g, "OFF", Box(cx - 46, 112, 30, 12), 10.5f, dim);
        textAt(g, "+36 dB", Box(cx + 6, 112, 40, 12), 10.5f, dim);
        textAt(g, "R", Box(cx + 44, 112, 14, 12), 10.5f, amber);
        textAt(g, "LEVEL", Box(cx - 50, 124, 46, 14), 11.f, textColour, juce::Justification::centredRight, true);
        g.setColour(dim);
        g.fillEllipse(static_cast<float>(cx) - 1.5f, 129.5f, 3.f, 3.f);
        textAt(g, "PAN", Box(cx + 5, 124, 40, 14), 11.f, amber, juce::Justification::centredLeft, true);
    }
    Editor& ui;
    int index;
};

//==============================================================================
// MIDI learn mode: the window dims, every control a MIDI controller can move is marked and shows
// the controller it already has ("CC 7"). Click a control, then move a controller; the mode stays
// on so that one control after another can be assigned. MIDI Learn (bottom left) or Close (top
// right) leaves it.
struct Editor::LearnLayer final : juce::Component
{
    explicit LearnLayer(Editor& owner) : ui(owner) { setName("MIDI learn"); }
    juce::Rectangle<int> areaOf(juce::Component& c) const
    {
        return getLocalArea(c.getParentComponent(), c.getBounds());
    }
    static bool visibleIn(juce::Component& c, juce::Component& top)
    {
        for (auto* p = &c; p != nullptr && p != &top; p = p->getParentComponent())
            if (!p->isVisible()) return false;
        return true;
    }
    static Box closeBox() { return Box(L::helpX - 26, 12, 52, 24); }
    void tag(juce::Graphics& g, int cc, juce::Point<int> at) const
    {
        const auto text = "CC " + juce::String(cc);
        g.setFont(font(11.f, true));
        const int w = juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), text) + 8;
        const auto box = Box(w, 15).withCentre(at).constrainedWithin(getLocalBounds());
        g.setColour(amber);
        g.fillRoundedRectangle(box.toFloat(), 3.f);
        textAt(g, text, box, 11.f, windowColour, juce::Justification::centred, true);
    }
    void paint(juce::Graphics& g) override
    {
        g.setColour(juce::Colours::black.withAlpha(.5f));
        g.fillAll();
        const int armed = ui.proc.pendingMidiLearn();
        std::array<bool, controlCount> tagged{};
        for (auto& [c, id] : ui.learnables)
        {
            if (!visibleIn(*c, ui)) continue;
            const auto area = areaOf(*c);
            const bool bar = c == ui.keyBar.get();
            const auto outline = bar ? Box(L::keyBarLeft, area.getY() + 6, L::keyBarRight - L::keyBarLeft,
                                           L::keyBarBottom - L::keyBarTop)
                                     : area;
            const bool isArmed = armed == id || (bar && armed == lowPass);
            if (isArmed)
            {
                g.setColour(amber.withAlpha(.25f));
                g.fillRoundedRectangle(outline.toFloat().reduced(1.f), 4.f);
            }
            g.setColour(amber.withAlpha(isArmed ? 1.f : .7f));
            g.drawRoundedRectangle(outline.toFloat().reduced(1.f), 4.f, isArmed ? 2.f : 1.f);
            // The controller numbers, once per control (both halves of the side-chain switch
            // share one); the key bar carries both of its ends.
            auto show = [&](Control which, juce::Point<int> at)
            {
                const int cc = ui.proc.midiControllerFor(which);
                if (cc < 0 || tagged[static_cast<std::size_t>(which)]) return;
                tagged[static_cast<std::size_t>(which)] = true;
                tag(g, cc, at);
            };
            if (bar)
            {
                show(highPass, {outline.getX() + 24, outline.getCentreY()});
                show(lowPass, {outline.getRight() - 24, outline.getCentreY()});
            }
            else
                show(id, {area.getCentreX(), area.getY() + 2});
        }
        // Close, at the top right.
        const auto close = closeBox();
        raisedButton(g, close.toFloat(), false, false);
        textAt(g, "Close", close, 13.f, textColour);
        // What to do next, in the preset name's place.
        const auto name = Box(L::nameLeft, 12, L::nameRight - L::nameLeft, 24);
        g.setColour(barColour);
        g.fillRect(name);
        g.setColour(amber);
        g.setFont(font(12.5f));
        g.drawFittedText(ui.statusMessage, name, juce::Justification::centred, 1, .75f);
    }
    bool hitTest(int x, int y) override
    {
        const auto learnArea = Box(L::learnLeft, ui.barTop(), L::learnRight - L::learnLeft, L::bottomBar);
        return !learnArea.contains(x, y);
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        if (closeBox().contains(e.getPosition()))
        {
            ui.toggleMidiLearn();
            return;
        }
        for (auto it = ui.learnables.rbegin(); it != ui.learnables.rend(); ++it)
        {
            auto& c = *it->first;
            if (!visibleIn(c, ui)) continue;
            const auto local = c.getLocalPoint(this, e.getPosition());
            if (!c.getLocalBounds().contains(local) || !c.hitTest(local.x, local.y)) continue;
            auto id = it->second;
            if (&c == ui.keyBar.get()) id = ui.keyBar->nearer(static_cast<float>(local.x));
            ui.armLearn(id);
            return;
        }
    }
    Editor& ui;
};

//==============================================================================
Editor::Editor(Processor& p) : AudioProcessorEditor(p), proc(p), theme(std::make_unique<Theme>())
{
    setLookAndFeel(theme.get());
    setOpaque(true);
    display = std::make_unique<Display>(*this);
    addAndMakeVisible(*display);

    // Left and right of the display.
    addKnob(threshold, "knob", green, false).getProperties().set("meter", true);
    addKnob(upwardThreshold, "knob", green, false).getProperties().set("meter", true);
    addKnob(ratio, "knob", neutral, false);
    addKnob(upwardRatio, "knob", neutral, false);
    addKnob(range, "knob", neutral, false);
    addKnob(attack, "knob", neutral, false);
    addKnob(release, "knob", neutral, false);
    addKnob(hold, "knob", neutral, false);
    addKnob(knee, "knob", neutral, false);
    addKnob(ahead, "knob", neutral, false);

    auto plainText = [](juce::String text, float px = 12.5f)
    {
        return [text, px](juce::Graphics& g, Hot& b, Plot r)
        {
            const auto ink = !b.isEnabled() ? faint : (b.hover ? textColour.brighter(.3f) : textColour);
            textAt(g, text, r.toNearestInt(), px, ink);
        };
    };
    // Top strip.
    undoButton = &addHot("Undo", [](juce::Graphics& g, Hot& b, Plot r)
    {
        juce::Path p;
        const auto c = r.getCentre();
        p.addCentredArc(c.x, c.y + 1.f, 5.5f, 5.5f, 0.f, -pi * .55f, pi * .6f, true);
        g.setColour(!b.isEnabled() ? faint : (b.hover ? textColour.brighter(.3f) : textColour));
        g.strokePath(p, juce::PathStrokeType(1.5f));
        juce::Path head;
        head.addTriangle(c.x - 8.f, c.y - 4.f, c.x - 3.f, c.y - 7.5f, c.x - 2.5f, c.y - .5f);
        g.fillPath(head);
    }, [this] { proc.undo.undo(); syncToParameters(); });
    redoButton = &addHot("Redo", [](juce::Graphics& g, Hot& b, Plot r)
    {
        juce::Path p;
        const auto c = r.getCentre();
        p.addCentredArc(c.x, c.y + 1.f, 5.5f, 5.5f, 0.f, -pi * .6f, pi * .55f, true);
        g.setColour(!b.isEnabled() ? faint : (b.hover ? textColour.brighter(.3f) : textColour));
        g.strokePath(p, juce::PathStrokeType(1.5f));
        juce::Path head;
        head.addTriangle(c.x + 8.f, c.y - 4.f, c.x + 3.f, c.y - 7.5f, c.x + 2.5f, c.y - .5f);
        g.fillPath(head);
    }, [this] { proc.undo.redo(); syncToParameters(); });
    addHot("A/B", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        const auto on = b.hover ? textColour.brighter(.3f) : textColour;
        auto box = r.toNearestInt();
        g.setFont(font(13.f));
        const int a = juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), "A");
        const int slash = juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), "/");
        const int bw = juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), "B");
        auto row = box.withSizeKeepingCentre(a + slash + bw, box.getHeight());
        textAt(g, "A", row.removeFromLeft(a), 13.f, selectedSlot == 0 ? on : faint);
        textAt(g, "/", row.removeFromLeft(slash), 13.f, faint);
        textAt(g, "B", row, 13.f, selectedSlot == 1 ? on : faint);
    }, [this] { chooseSlot(1 - selectedSlot); });
    addHot("Copy", plainText("Copy", 13.f), [this]
    {
        proc.getStateInformation(snapshots[static_cast<std::size_t>(1 - selectedSlot)]);
        setStatus(selectedSlot == 0 ? "A copied to B" : "B copied to A");
    });
    addHot("Previous preset", [](juce::Graphics& g, Hot& b, Plot r)
    {
        juce::Path p;
        const auto c = r.getCentre();
        p.addTriangle(c.x + 3.f, c.y - 5.f, c.x + 3.f, c.y + 5.f, c.x - 4.f, c.y);
        g.setColour(b.hover ? textColour.brighter(.3f) : textColour);
        g.fillPath(p);
    }, [this] { stepPreset(-1); });
    addHot("Preset", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        const bool status = statusMessage.isNotEmpty();
        textAt(g, status ? statusMessage : presetName, r.toNearestInt(), 13.f,
               status ? amber : (b.hover ? textColour.brighter(.3f) : textColour));
    }, [this] { showPresetMenu(); });
    addHot("Next preset", [](juce::Graphics& g, Hot& b, Plot r)
    {
        juce::Path p;
        const auto c = r.getCentre();
        p.addTriangle(c.x - 3.f, c.y - 5.f, c.x - 3.f, c.y + 5.f, c.x + 4.f, c.y);
        g.setColour(b.hover ? textColour.brighter(.3f) : textColour);
        g.fillPath(p);
    }, [this] { stepPreset(1); });
    addHot("Help", plainText("Help", 13.f), [this] { showHelpMenu(); });

    // Style, the look-ahead switch, the display switch, the expert tab.
    styleButton = &addHot("Style", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        raisedButton(g, r, b.hover, b.pressed);
        textAt(g, styleNames[std::clamp(static_cast<int>(read(style)), 0, 5)], r.toNearestInt(), 13.f, textColour);
    }, [this] { showStyleMenu(); });
    learnable(*styleButton, style);
    auto& aheadSwitch = addHot("Enable Lookahead", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        const bool on = read(aheadOn) > .5f;
        g.setColour(b.hover ? raised.brighter(.15f) : raised);
        g.fillEllipse(r.reduced(.5f));
        g.setColour(on ? blue : edge.brighter(.3f));
        g.drawEllipse(r.reduced(.5f), 1.f);
        const auto c = r.getCentre();
        juce::Path p;
        p.addCentredArc(c.x, c.y + .5f, 4.f, 4.f, 0.f, pi * .25f, pi * 1.75f, true);
        g.strokePath(p, juce::PathStrokeType(1.4f));
        g.drawLine(c.x, c.y - 5.f, c.x, c.y, 1.4f);
    }, [this] { write(aheadOn, read(aheadOn) > .5f ? 0.f : 1.f); syncToParameters(); });
    learnable(aheadSwitch, aheadOn);
    displaySwitch = &addHot("Show Display", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        const auto ink = read(adig::display) > .5f ? (b.hover ? textColour : dim) : (b.hover ? dim : faint);
        g.setColour(ink);
        const auto c = r.getCentre();
        for (int i = 0; i < 4; ++i)
        {
            const float h = std::array<float, 4>{{5.f, 9.f, 6.f, 3.f}}[static_cast<std::size_t>(i)];
            g.fillRect(c.x - 7.f + 3.5f * static_cast<float>(i), c.y + 5.f - h, 2.5f, h);
        }
        g.fillRect(c.x - 8.f, c.y + 5.5f, 16.f, 1.f);
    }, [this] { write(adig::display, read(adig::display) > .5f ? 0.f : 1.f); syncToParameters(); });
    expertTab = &addHot("Expert", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        juce::Path tab;
        tab.addRoundedRectangle(r.getX(), r.getY(), r.getWidth(), r.getHeight() + 6.f, 6.f);
        g.setColour(b.hover ? raised.brighter(.12f) : raised);
        g.fillPath(tab);
        g.setColour(edge.brighter(.15f));
        g.strokePath(tab, juce::PathStrokeType(1.f));
        const auto ink = advanced ? amber : (b.hover ? textColour.brighter(.3f) : textColour);
        g.setColour(dim);
        const float x = r.getX() + 18.f, y = r.getCentreY();
        for (float k : {-2.5f, 2.5f})
        {
            const float d = advanced ? -1.f : 1.f;
            g.drawLine(x - 4.f, y + k - 2.f * d, x, y + k + 2.f * d, 1.3f);
            g.drawLine(x, y + k + 2.f * d, x + 4.f, y + k - 2.f * d, 1.3f);
        }
        textAt(g, "EXPERT", r.toNearestInt().withTrimmedLeft(18), 12.f, ink, juce::Justification::centred, true);
    }, [this] { write(expert, read(expert) > .5f ? 0.f : 1.f); syncToParameters(); });
    learnable(*expertTab, expert);

    // The expert panel.
    addKnob(keyMixL, "ring", neutral, true);
    addKnob(keyLevelL, "inner", neutral, true);
    addKnob(keyMixR, "ring", neutral, true);
    addKnob(keyLevelR, "inner", neutral, true);
    addKnob(wetPan, "ring", neutral, true);
    addKnob(wet, "inner", neutral, false);
    addKnob(dryPan, "ring", neutral, true);
    addKnob(dry, "inner", neutral, false);
    for (int side = 0; side < 2; ++side)
    {
        auto& half = addHot(side == 0 ? "Side chain In" : "Side chain Ext", [this, side](juce::Graphics& g, Hot& b, Plot r)
        {
            const bool on = (read(external) > .5f) == (side == 1);
            juce::Path shape;
            const float rc = 6.f;
            shape.addRoundedRectangle(r.getX() + .5f, r.getY() + .5f, r.getWidth() - 1.f, r.getHeight() - 1.f, rc, rc,
                                      side == 0, side == 1, side == 0, side == 1);
            g.setColour(on ? raised.brighter(.18f) : (b.hover ? raised.brighter(.08f) : panelColour));
            g.fillPath(shape);
            g.setColour(edge.brighter(.25f));
            g.strokePath(shape, juce::PathStrokeType(1.f));
            const auto box = r.toNearestInt();
            if (side == 0)
            {
                light(g, {r.getX() + 12.f, r.getCentreY()}, on, blue);
                textAt(g, "In", box.withTrimmedLeft(16), 13.f, on ? textColour.brighter(.3f) : dim);
            }
            else
            {
                light(g, {r.getRight() - 12.f, r.getCentreY()}, on, blue);
                textAt(g, "Ext", box.withTrimmedRight(16), 13.f, on ? textColour.brighter(.3f) : dim);
            }
        }, [this, side] { write(external, side == 1 ? 1.f : 0.f); syncToParameters(); });
        learnable(half, external);
    }
    keyBar = std::make_unique<KeyBar>(*this);
    addChildComponent(*keyBar);
    learnable(*keyBar, highPass);
    auto& audition = addHot("Audition", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        const bool on = read(listen) > .5f;
        raisedButton(g, r, b.hover, b.pressed, 6.f);
        light(g, {r.getX() + 13.f, r.getCentreY()}, on, amber);
        textAt(g, "Audition", r.toNearestInt().withTrimmedLeft(16), 13.f, on ? textColour.brighter(.3f) : textColour);
    }, [this] { write(listen, read(listen) > .5f ? 0.f : 1.f); syncToParameters(); });
    learnable(audition, listen);

    // Bottom strip.
    midiLearnButton = &addHot("MIDI Learn", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        const bool on = selectingMidiTarget;
        light(g, {r.getX() + static_cast<float>(L::learnLight - L::learnLeft), r.getCentreY()}, on, amber);
        textAt(g, "MIDI Learn", r.toNearestInt().withTrimmedLeft(24), 12.5f,
               b.hover ? textColour.brighter(.3f) : textColour, juce::Justification::centredLeft);
    }, [this] { toggleMidiLearn(); });
    addHot("MIDI Learn menu", [](juce::Graphics& g, Hot& b, Plot r)
    {
        juce::Path p;
        const auto c = r.getCentre();
        p.addTriangle(c.x - 4.5f, c.y - 2.5f, c.x + 4.5f, c.y - 2.5f, c.x, c.y + 3.f);
        g.setColour(b.hover ? textColour : dim);
        g.fillPath(p);
    }, [this] { showMidiMenu(); });
    auto caption = [](juce::String name, int valueX, std::function<juce::String()> value)
    {
        return [name, valueX, value](juce::Graphics& g, Hot& b, Plot r)
        {
            auto box = r.toNearestInt();
            textAt(g, name, box.withTrimmedLeft(3), 12.5f, b.hover ? textColour : dim, juce::Justification::centredLeft);
            textAt(g, value(), box.withTrimmedLeft(valueX - b.getX()), 12.5f, b.hover ? textColour.brighter(.3f) : textColour,
                   juce::Justification::centredLeft);
        };
    };
    auto& quality = addHot("Oversampling", caption("Oversampling:", L::qualityValue, [this]
    {
        return juce::String(std::array<const char*, 3>{{"Off", "2x", "4x"}}[static_cast<std::size_t>(
            std::clamp(static_cast<int>(read(adig::quality)), 0, 2))]);
    }), [this] { showQualityMenu(); });
    learnable(quality, adig::quality);
    auto& channel = addHot("Channel Mode", caption("Channel Mode:", L::channelValue, [this]
    { return juce::String(read(midSide) > .5f ? "Mid/Side" : "Left/Right"); }), [this] { showChannelMenu(); });
    learnable(channel, midSide);
    addHot("Bypass", [this](juce::Graphics& g, Hot& b, Plot r)
    {
        light(g, {r.getX() + 11.f, r.getCentreY()}, bypassed, red);
        const auto ink = b.hover ? textColour : dim;
        g.setColour(ink);
        const float x = r.getX() + 22.f, y = r.getCentreY();
        g.drawRect(x, y - 1.f, 10.f, 6.f, 1.f);
        g.drawLine(x, y - 4.5f, x + 10.f, y - 4.5f, 1.f);
    }, [this] { write(bypass, read(bypass) > .5f ? 0.f : 1.f); syncToParameters(); });
    for (int i = 0; i < 2; ++i)
    {
        barLevels[static_cast<std::size_t>(i)] = std::make_unique<BarLevel>(*this, i);
        addAndMakeVisible(*barLevels[static_cast<std::size_t>(i)]);
        learnable(*barLevels[static_cast<std::size_t>(i)], i == 0 ? input : output);
        auto& panel = levelPanels[static_cast<std::size_t>(i)];
        panel = std::make_unique<LevelPanel>(*this, i);
        addChildComponent(*panel);
        addKnob(i == 0 ? inputPan : outputPan, "ring", neutral, true, panel.get());
        addKnob(i == 0 ? input : output, "inner", neutral, false, panel.get());
    }

    learnLayer = std::make_unique<LearnLayer>(*this);
    addChildComponent(*learnLayer);
    addMouseListener(this, true);

    proc.getStateInformation(snapshots[0]);
    snapshots[1] = snapshots[0];
    refreshPresets();
    setSize(L::width, L::height);
    syncToParameters();
    startTimerHz(25);
}

Editor::~Editor()
{
    stopTimer();
    removeMouseListener(this);
    display->endDrag();
    keyBar->endDrag();
    entry.reset();
    proc.watchMeters.store(false);
    proc.cancelMidiLearn();
    proc.saveEditedMidiMappings();
    setLookAndFeel(nullptr);
}

Editor::Knob& Editor::addKnob(Control id, const char* kind, juce::Colour ink, bool bipolar, juce::Component* parent)
{
    knobs.push_back(std::make_unique<Knob>(*this, id, kind, ink, bipolar));
    auto& k = *knobs.back();
    (parent != nullptr ? parent : this)->addChildComponent(k);
    knobFor[static_cast<std::size_t>(id)] = &k;
    learnable(k, id);
    return k;
}

Editor::Hot& Editor::addHot(const juce::String& name, std::function<void(juce::Graphics&, Hot&, Plot)> painter,
                            std::function<void()> onClick, juce::Component* parent)
{
    hots.push_back(std::make_unique<Hot>(name, std::move(painter)));
    auto& h = *hots.back();
    h.onClick = std::move(onClick);
    (parent != nullptr ? parent : this)->addAndMakeVisible(h);
    return h;
}

void Editor::learnable(juce::Component& c, Control id) { learnables.emplace_back(&c, id); }

juce::RangedAudioParameter* Editor::parameter(Control id) const { return proc.state.getParameter(ids[id]); }
float Editor::read(Control id) const { return proc.state.getRawParameterValue(ids[id])->load(std::memory_order_relaxed); }
void Editor::write(Control id, float physical) { writeNormalised(id, parameter(id)->convertTo0to1(physical)); }
void Editor::writeNormalised(Control id, float normalised)
{
    auto* p = parameter(id);
    if (normalised == p->getValue()) return;
    proc.undo.beginNewTransaction(p->getName(96));
    p->beginChangeGesture();
    p->setValueNotifyingHost(normalised);
    p->endChangeGesture();
}

int Editor::barTop() const { return L::mainBottom + (advanced ? L::expertHeight : 0); }

void Editor::resized()
{
    for (auto& k : knobs) if (k->getParentComponent() == this) k->setVisible(false);
    auto place = [this](Control id, Box b)
    {
        auto* k = knobFor[static_cast<std::size_t>(id)];
        k->setBounds(b);
        k->setVisible(true);
    };
    place(upward ? upwardThreshold : threshold, dialBox(L::thresholdDial));
    place(upward ? upwardRatio : ratio, dialBox(L::ratioDial));
    place(range, dialBox(L::rangeDial));
    place(attack, dialBox(L::attackDial));
    place(release, dialBox(L::releaseDial));
    place(hold, dialBox(L::holdDial));
    place(knee, dialBox(L::kneeDial));
    place(ahead, dialBox(L::aheadDial));
    display->setBounds(Box(L::displayX, L::topBar, L::displayRight - L::displayX, L::mainBottom - L::topBar));

    auto hot = [this](const char* name) -> Hot&
    {
        for (auto& h : hots) if (h->getName() == name) return *h;
        jassertfalse;
        return *hots.front();
    };
    const int topY = 12, topH = 24;
    hot("Undo").setBounds(L::undoX - 11, topY, 22, topH);
    hot("Redo").setBounds(L::redoX - 11, topY, 22, topH);
    hot("A/B").setBounds(L::abX - 15, topY, 30, topH);
    hot("Copy").setBounds(L::copyX - 20, topY, 40, topH);
    hot("Previous preset").setBounds(L::previousX - 9, topY, 18, topH);
    hot("Preset").setBounds(L::nameLeft, topY, L::nameRight - L::nameLeft, topH);
    hot("Next preset").setBounds(L::nextX - 9, topY, 18, topH);
    hot("Help").setBounds(L::helpX - 18, topY, 36, topH);
    styleButton->setBounds(L::styleX, L::styleY, L::styleW, L::styleH);
    hot("Enable Lookahead").setBounds(L::aheadSwitchX - L::aheadSwitchR, L::aheadSwitchY - L::aheadSwitchR,
                                      2 * L::aheadSwitchR, 2 * L::aheadSwitchR);
    displaySwitch->setBounds(L::displaySwitchX - 10, L::displaySwitchY - 9, 20, 18);
    expertTab->setBounds(L::expertX, L::expertY, L::expertW, L::expertH);

    // Expert panel.
    const int py = L::mainBottom;
    const std::array<std::pair<Control, Control>, 4> combined{
        {{keyMixL, keyLevelL}, {keyMixR, keyLevelR}, {wetPan, wet}, {dryPan, dry}}};
    const std::array<int, 4> xs{{L::gainLeftX, L::gainRightX, L::wetX, L::dryX}};
    for (std::size_t i = 0; i < combined.size(); ++i)
    {
        const juce::Point<int> c(xs[i], py + L::sideKnobY);
        place(combined[i].first, Box(2 * L::sideRing + 2, 2 * L::sideRing + 2).withCentre(c));
        place(combined[i].second, Box(2 * L::sideDisk, 2 * L::sideDisk).withCentre(c));
        knobFor[static_cast<std::size_t>(combined[i].first)]->setVisible(advanced);
        knobFor[static_cast<std::size_t>(combined[i].second)]->setVisible(advanced);
    }
    auto& sideIn = hot("Side chain In");
    auto& sideExt = hot("Side chain Ext");
    sideIn.setBounds(L::switchLeft, py + L::switchTop, L::switchMiddle - L::switchLeft, L::switchBottom - L::switchTop);
    sideExt.setBounds(L::switchMiddle, py + L::switchTop, L::switchRight - L::switchMiddle, L::switchBottom - L::switchTop);
    keyBar->setBounds(L::keyBarLeft - 16, py + L::keyBarTop - 6, L::keyBarRight - L::keyBarLeft + 32,
                      L::keyLabelY + 9 - (L::keyBarTop - 6));
    auto& audition = hot("Audition");
    audition.setBounds(L::auditionLeft, py + L::auditionTop, L::auditionRight - L::auditionLeft,
                       L::auditionBottom - L::auditionTop);
    for (juce::Component* c : {static_cast<juce::Component*>(&sideIn), static_cast<juce::Component*>(&sideExt),
                               static_cast<juce::Component*>(keyBar.get()), static_cast<juce::Component*>(&audition)})
        c->setVisible(advanced);

    // Bottom strip.
    const int by = barTop(), bh = L::bottomBar;
    midiLearnButton->setBounds(L::learnLeft, by, L::learnRight - L::learnLeft, bh);
    hot("MIDI Learn menu").setBounds(L::learnMenuLeft, by, L::learnMenuRight - L::learnMenuLeft, bh);
    hot("Oversampling").setBounds(L::qualityLeft, by, L::qualityRight - L::qualityLeft, bh);
    hot("Channel Mode").setBounds(L::channelLeft, by, L::channelRight - L::channelLeft, bh);
    hot("Bypass").setBounds(L::bypassLeft, by, L::bypassRight - L::bypassLeft, bh);
    barLevels[0]->setBounds(L::inputLeft, by + 3, L::inputRight - L::inputLeft, bh - 6);
    barLevels[1]->setBounds(L::outputLeft, by + 3, L::outputRight - L::outputLeft, bh - 6);
    for (int i = 0; i < 2; ++i)
    {
        auto& panel = *levelPanels[static_cast<std::size_t>(i)];
        const int centre = i == 0 ? (L::inputLeft + L::inputRight) / 2 : (L::outputLeft + L::outputRight) / 2;
        const int x = std::clamp(centre - L::panelW / 2, 4, L::width - 4 - L::panelW);
        panel.setBounds(x, by - L::panelH - 2, L::panelW, L::panelH);
        const juce::Point<int> c(L::panelW / 2, 70);
        knobFor[static_cast<std::size_t>(i == 0 ? inputPan : outputPan)]->setBounds(
            Box(2 * L::sideRing + 2, 2 * L::sideRing + 2).withCentre(c));
        knobFor[static_cast<std::size_t>(i == 0 ? input : output)]->setBounds(Box(2 * L::sideDisk, 2 * L::sideDisk).withCentre(c));
        knobFor[static_cast<std::size_t>(i == 0 ? inputPan : outputPan)]->setVisible(true);
        knobFor[static_cast<std::size_t>(i == 0 ? input : output)]->setVisible(true);
        panel.setVisible(openPanel == i);
    }
    learnLayer->setBounds(getLocalBounds());
    learnLayer->toFront(false);
    repaint();
}

void Editor::paint(juce::Graphics& g)
{
    g.fillAll(windowColour);
    // Top strip.
    g.setColour(barColour);
    g.fillRect(0, 0, getWidth(), L::topBar);
    g.setColour(edge);
    g.drawHorizontalLine(L::topBar - 1, 0.f, static_cast<float>(getWidth()));
    textAt(g, "ADI-G", Box(18, 8, 120, 30), 24.f, textColour, juce::Justification::centredLeft, true);
    textAt(g, "GATE / EXPANDER", Box(112, 8, 160, 30), 11.f, dim, juce::Justification::centredLeft);

    // Names and range ends under the dials.
    auto dial = [&](const L::Dial& d, const juce::String& low, const juce::String& high, const juce::String& name,
                    bool enabled = true)
    {
        const int off = d.radius * 6 / 10 + 4;
        textAround(g, low, d.x - off, d.labelY, 10.5f, faint.brighter(.2f));
        textAround(g, high, d.x + off, d.labelY, 10.5f, faint.brighter(.2f));
        textAround(g, name, d.x, d.nameY, 12.5f, enabled ? textColour : dim, true);
    };
    dial(L::thresholdDial, upward ? "-30 dB" : "-60 dB", "0 dB", "THRESHOLD");
    dial(L::ratioDial, "1:1", upward ? juce::String("3:1") : juce::String(juce::CharPointer_UTF8("\xe2\x88\x9e:1")), "RATIO");
    dial(L::rangeDial, "0 dB", "100 dB", "RANGE");
    dial(L::attackDial, "0 ms", "1 s", "ATTACK");
    dial(L::releaseDial, "0 ms", "5 s", "RELEASE");
    dial(L::holdDial, "0 ms", "250 ms", "HOLD");
    dial(L::kneeDial, "0 dB", "30 dB", "KNEE");
    dial(L::aheadDial, "0 ms", "10 ms", "LOOKAHEAD", read(aheadOn) > .5f);

    if (advanced)
    {
        const int py = L::mainBottom;
        g.setColour(panelColour);
        g.fillRect(0, py, getWidth(), L::expertHeight);
        g.setColour(edge);
        g.drawHorizontalLine(py, 0.f, static_cast<float>(getWidth()));
        textAt(g, "SIDE CHAIN", Box(L::sideLabelLeft, py + L::sideLabelY - 8, L::sideLabelRight - L::sideLabelLeft, 16),
               12.5f, textColour, juce::Justification::centredLeft, true);
        auto combined = [&](int x, const char* left, const char* right, const char* name, const char* ring,
                            const char* circled)
        {
            // An open In/Out pop-up covers the label just above it.
            const auto label = Box(x - 16, py + L::sideTopLabelY - 8, 32, 16);
            const bool covered = openPanel >= 0 &&
                                 levelPanels[static_cast<std::size_t>(openPanel)]->getBounds().expanded(0, 10).intersects(label);
            if (!covered) textAround(g, "0 dB", x, py + L::sideTopLabelY, 10.5f, faint.brighter(.2f));
            const int ends = py + L::sideEndsY;
            textAt(g, "L", Box(x - 52, ends - 7, 12, 14), 10.5f, amber);
            textAt(g, left, Box(x - 37, ends - 7, 32, 14), 10.5f, faint.brighter(.2f), juce::Justification::centredLeft);
            textAt(g, right, Box(x - 1, ends - 7, 38, 14), 10.5f, faint.brighter(.2f), juce::Justification::centredRight);
            textAt(g, "R", Box(x + 40, ends - 7, 12, 14), 10.5f, amber);
            const int names = py + L::sideNameY;
            if (circled != nullptr)
            {
                textAt(g, name, Box(x - 52, names - 8, 40, 16), 12.5f, textColour, juce::Justification::centredRight, true);
                g.setColour(well);
                g.fillEllipse(static_cast<float>(x) - 10.f, static_cast<float>(names) - 10.f, 20.f, 20.f);
                g.setColour(edge);
                g.drawEllipse(static_cast<float>(x) - 10.f, static_cast<float>(names) - 10.f, 20.f, 20.f, 1.f);
                textAround(g, circled, x, names, 12.f, amber, true);
                textAt(g, ring, Box(x + 12, names - 8, 40, 16), 12.5f, amber, juce::Justification::centredLeft, true);
            }
            else
            {
                textAt(g, name, Box(x - 50, names - 8, 44, 16), 12.5f, textColour, juce::Justification::centredRight, true);
                g.setColour(dim);
                g.fillEllipse(static_cast<float>(x) - 1.5f, static_cast<float>(names) - 1.5f, 3.f, 3.f);
                textAt(g, ring, Box(x + 6, names - 8, 44, 16), 12.5f, amber, juce::Justification::centredLeft, true);
            }
        };
        combined(L::gainLeftX, "-36", "+36", "GAIN", "MIX", "L");
        combined(L::gainRightX, "-36", "+36", "GAIN", "MIX", "R");
        combined(L::wetX, "OFF", "+36 dB", "WET", "PAN", nullptr);
        combined(L::dryX, "OFF", "+36 dB", "DRY", "PAN", nullptr);
    }

    // Bottom strip.
    const int by = barTop();
    g.setColour(barColour);
    g.fillRect(0, by, getWidth(), L::bottomBar);
    g.setColour(edge);
    g.drawHorizontalLine(by, 0.f, static_cast<float>(getWidth()));
}

void Editor::visibilityChanged()
{
    if (!isShowing())
    {
        display->endDrag();
        keyBar->endDrag();
        proc.watchMeters.store(false);
    }
    else
        syncToParameters();
}

void Editor::mouseDown(const juce::MouseEvent& e)
{
    // A click anywhere outside an open level pop-up (and outside its "In:"/"Out:" button) closes it.
    if (openPanel < 0) return;
    auto* panel = levelPanels[static_cast<std::size_t>(openPanel)].get();
    auto* button = barLevels[static_cast<std::size_t>(openPanel)].get();
    auto* c = e.originalComponent;
    if (c == panel || panel->isParentOf(c) || c == button) return;
    togglePanel(openPanel);
}

void Editor::togglePanel(int which)
{
    openPanel = openPanel == which ? -1 : which;
    for (int i = 0; i < 2; ++i) levelPanels[static_cast<std::size_t>(i)]->setVisible(openPanel == i);
    if (openPanel >= 0) levelPanels[static_cast<std::size_t>(openPanel)]->toFront(false);
    learnLayer->toFront(false);
    repaint();
}

void Editor::typeValue(juce::Component& near, Control id)
{
    closeEntry();
    auto* p = parameter(id);
    entry = std::make_unique<juce::TextEditor>(p->getName(64));
    addAndMakeVisible(*entry);
    const auto area = getLocalArea(near.getParentComponent(), near.getBounds());
    entry->setBounds(Box(90, 22).withCentre(area.getCentre()).constrainedWithin(getLocalBounds()));
    entry->setFont(font(13.f));
    entry->setJustification(juce::Justification::centred);
    entry->setText(p->getCurrentValueAsText(), false);
    entry->selectAll();
    const auto safe = juce::Component::SafePointer<Editor>(this);
    entry->onReturnKey = [safe, id]
    {
        if (safe == nullptr || safe->entry == nullptr) return;
        auto* parameter = safe->parameter(id);
        safe->writeNormalised(id, typedValue(*parameter, id, safe->entry->getText()));
        juce::MessageManager::callAsync([safe] { if (safe != nullptr) safe->closeEntry(); });
    };
    entry->onEscapeKey = entry->onFocusLost = [safe]
    { juce::MessageManager::callAsync([safe] { if (safe != nullptr) safe->closeEntry(); }); };
    entry->grabKeyboardFocus();
}

void Editor::closeEntry()
{
    if (entry == nullptr) return;
    removeChildComponent(entry.get());
    entry.reset();
}

void Editor::chooseSlot(int target)
{
    if (target == selectedSlot) return;
    proc.getStateInformation(snapshots[static_cast<std::size_t>(selectedSlot)]);
    const auto& other = snapshots[static_cast<std::size_t>(target)];
    if (proc.restoreState(other.getData(), static_cast<int>(other.getSize())))
    {
        selectedSlot = target;
        syncToParameters();
        repaint();
    }
}

void Editor::refreshPresets()
{
    presetFiles = library().findChildFiles(juce::File::findFiles, false, "*.adig");
    presetFiles.sort();
}

void Editor::showPresetMenu()
{
    refreshPresets();
    juce::PopupMenu menu;
    menu.addItem(1, "Default Setting", true, presetIndex == 0);
    for (int i = 0; i < presetFiles.size(); ++i)
        menu.addItem(2 + i, presetFiles.getReference(i).getFileNameWithoutExtension(), true, presetIndex == 1 + i);
    menu.addSeparator();
    menu.addItem(100000, "Save As...");
    menu.addItem(100001, "Open preset file...");
    const auto safe = juce::Component::SafePointer<Editor>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withParentComponent(this).withTargetComponent(
                           [this]() -> juce::Component* { for (auto& h : hots) if (h->getName() == "Preset") return h.get(); return nullptr; }()),
                       [safe](int chosen)
                       {
                           if (safe == nullptr || chosen < 1) return;
                           if (chosen == 100000) safe->browsePreset(true);
                           else if (chosen == 100001) safe->browsePreset(false);
                           else safe->choosePreset(chosen - 1);
                       });
}

void Editor::stepPreset(int direction)
{
    refreshPresets();
    const int count = presetFiles.size() + 1;
    choosePreset(((presetIndex + direction) % count + count) % count);
}

void Editor::choosePreset(int index)
{
    if (index == 0)
    {
        proc.undo.beginNewTransaction("Default Setting");
        for (auto* p : proc.getParameters())
            if (p->getValue() != p->getDefaultValue())
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost(p->getDefaultValue());
                p->endChangeGesture();
            }
        presetName = "Default Setting";
    }
    else if (index >= 1 && index <= presetFiles.size())
    {
        juce::MemoryBlock data;
        const auto file = presetFiles[index - 1];
        if (file.getSize() > 262144 || !file.loadFileAsData(data) ||
            !proc.restoreState(data.getData(), static_cast<int>(data.getSize())))
        {
            setStatus("Could not load " + file.getFileName());
            return;
        }
        presetName = file.getFileNameWithoutExtension();
    }
    else
        return;
    presetIndex = index;
    syncToParameters();
    repaint();
}

void Editor::browsePreset(bool saving)
{
    const auto folder = library();
    if (saving && folder.createDirectory().failed())
    {
        setStatus("Could not create the preset folder");
        return;
    }
    chooser = std::make_unique<juce::FileChooser>(saving ? "Save gate preset" : "Open gate preset", folder, "*.adig");
    const auto safe = juce::Component::SafePointer<Editor>(this);
    const int mode = saving ? (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting)
                             : juce::FileBrowserComponent::openMode;
    chooser->launchAsync(mode | juce::FileBrowserComponent::canSelectFiles, [safe, saving](const juce::FileChooser& dialog)
    {
        if (safe == nullptr) return;
        auto file = dialog.getResult();
        if (file == juce::File()) return;
        juce::MemoryBlock data;
        bool ok = false;
        if (saving)
        {
            file = file.withFileExtension("adig");
            safe->proc.getStateInformation(data);
            ok = file.replaceWithData(data.getData(), data.getSize());
        }
        else
            ok = file.getSize() <= 262144 && file.loadFileAsData(data) &&
                 safe->proc.restoreState(data.getData(), static_cast<int>(data.getSize()));
        if (!ok)
        {
            safe->setStatus((saving ? "Could not save " : "Could not load ") + file.getFileName());
            return;
        }
        safe->refreshPresets();
        safe->presetName = file.getFileNameWithoutExtension();
        safe->presetIndex = 1 + safe->presetFiles.indexOf(file);
        safe->syncToParameters();
        safe->repaint();
    });
}

void Editor::showStyleMenu()
{
    juce::PopupMenu menu;
    const int current = static_cast<int>(read(style));
    for (int i = 0; i < 6; ++i) menu.addItem(1 + i, styleNames[i], true, i == current);
    const auto safe = juce::Component::SafePointer<Editor>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withParentComponent(this).withTargetComponent(styleButton),
                       [safe](int chosen)
                       {
                           if (safe == nullptr || chosen < 1) return;
                           safe->write(style, static_cast<float>(chosen - 1));
                           safe->syncToParameters();
                       });
}

void Editor::showQualityMenu()
{
    juce::PopupMenu menu;
    const int current = static_cast<int>(read(quality));
    const char* const names[]{"Off", "2x", "4x"};
    for (int i = 0; i < 3; ++i) menu.addItem(1 + i, names[i], true, i == current);
    const auto safe = juce::Component::SafePointer<Editor>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withParentComponent(this), [safe](int chosen)
    {
        if (safe == nullptr || chosen < 1) return;
        safe->write(quality, static_cast<float>(chosen - 1));
        safe->syncToParameters();
    });
}

void Editor::showChannelMenu()
{
    juce::PopupMenu menu;
    const bool ms = read(midSide) > .5f;
    menu.addItem(1, "Left/Right", true, !ms);
    menu.addItem(2, "Mid/Side", true, ms);
    const auto safe = juce::Component::SafePointer<Editor>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withParentComponent(this), [safe](int chosen)
    {
        if (safe == nullptr || chosen < 1) return;
        safe->write(midSide, chosen == 2 ? 1.f : 0.f);
        safe->syncToParameters();
    });
}

void Editor::showMidiMenu()
{
    juce::PopupMenu menu, clear;
    menu.addItem(1, "Enable MIDI", true, read(midi) > .5f);
    bool mapped = false;
    for (int i = 0; i < controlCount; ++i)
    {
        const int cc = proc.midiControllerFor(i);
        if (cc < 0) continue;
        mapped = true;
        clear.addItem(100 + i, parameter(static_cast<Control>(i))->getName(64) + " (CC " + juce::String(cc) + ")");
    }
    if (mapped) clear.addSeparator();
    clear.addItem(2, "Clear all", mapped);
    menu.addSubMenu("Clear", clear, mapped);
    menu.addItem(3, "Revert");
    menu.addItem(4, "Save");
    const auto safe = juce::Component::SafePointer<Editor>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withParentComponent(this), [safe](int chosen)
    {
        if (safe == nullptr || chosen < 1) return;
        if (chosen >= 100 && chosen < 100 + controlCount) safe->proc.clearMidiMapping(chosen - 100);
        else if (chosen == 1)
        {
            safe->proc.cancelMidiLearn();
            safe->selectingMidiTarget = false;
            safe->learnLayer->setVisible(false);
            safe->write(midi, safe->read(midi) > .5f ? 0.f : 1.f);
        }
        else if (chosen == 2) safe->proc.clearMidiMappings();
        else if (chosen == 3)
            safe->setStatus(safe->proc.revertMidiMappings() ? "MIDI mapping restored" : "Could not read the saved MIDI mapping");
        else if (chosen == 4)
            safe->setStatus(safe->proc.saveMidiMappings() ? "MIDI mapping saved" : "Could not save the MIDI mapping");
        safe->syncToParameters();
    });
}

void Editor::showHelpMenu()
{
    // The plug-in's read-outs that have no place of their own in the window live here.
    juce::PopupMenu menu;
    menu.addSectionHeader(juce::String("ADI-G ") + JucePlugin_VersionString);
    const auto rate = proc.getSampleRate();
    menu.addItem(1, (rate > 0 ? juce::String(rate / 1000., rate >= 100000 ? 1 : 2) + " kHz, " : juce::String()) +
                        (proc.getMainBusNumOutputChannels() == 1 ? "mono" : "stereo"), false, false);
    menu.addItem(2, "Latency: " + juce::String(proc.getLatencySamples()) + " samples", false, false);
    const auto end = proc.published.load(std::memory_order_acquire);
    if (displayOn && end > 0)
    {
        const auto& c = proc.history[(end - 1) % Processor::columns];
        const float gain = toDb(upward ? c.gainMax.load() : c.gainMin.load());
        menu.addItem(3, juce::String(gain < -.05f ? "Attenuating " : gain > .05f ? "Expanding " : "Open ") +
                            juce::String(gain, 1) + " dB", false, false);
    }
    menu.addItem(4, "Input level read-out " + shortDb(toDb(read(input))) + ", output " + shortDb(toDb(read(output))),
                 false, false);
    menu.showMenuAsync(juce::PopupMenu::Options().withParentComponent(this));
}

void Editor::toggleMidiLearn()
{
    const bool learning = selectingMidiTarget;
    proc.cancelMidiLearn();
    if (!learning && read(midi) < .5f)
    {
        setStatus("MIDI is off: Enable MIDI in the MIDI Learn menu");
        return;
    }
    selectingMidiTarget = !learning;
    learnLayer->setVisible(selectingMidiTarget);
    learnLayer->toFront(false);
    setStatus({});
    updateLearnStatus();
    repaint();
}

void Editor::armLearn(Control id)
{
    proc.armMidiLearn(id);
    updateLearnStatus();
    learnLayer->repaint();
}

void Editor::updateLearnStatus()
{
    if (!selectingMidiTarget) return;
    const int armed = proc.pendingMidiLearn();
    const auto want = armed >= 0 ? "Move a MIDI controller for " + parameter(static_cast<Control>(armed))->getName(50)
                                 : juce::String("Click a control to assign a MIDI controller");
    if (statusMessage != want)
    {
        statusMessage = want;
        statusUntil = 0;
        repaint();
    }
}

Editor::Knob* Editor::partnerOf(Control id) const
{
    static constexpr std::array<std::pair<Control, Control>, 6> pairs{
        {{keyMixL, keyMixR}, {keyLevelL, keyLevelR}, {wetPan, dryPan}, {wet, dry}, {inputPan, outputPan}, {input, output}}};
    for (const auto& [a, b] : pairs)
    {
        if (id == a) return knobFor[static_cast<std::size_t>(b)];
        if (id == b) return knobFor[static_cast<std::size_t>(a)];
    }
    return nullptr;
}

void Editor::setStatus(const juce::String& message)
{
    statusMessage = message;
    statusUntil = message.isEmpty() ? 0 : juce::Time::getMillisecondCounter() + 2500;
    repaint();
}

void Editor::syncToParameters()
{
    const bool newExpert = read(expert) > .5f, newUpward = static_cast<int>(read(style)) == 4;
    displayOn = read(adig::display) > .5f;
    bypassed = read(bypass) > .5f;
    if (newExpert != advanced || newUpward != upward)
    {
        display->endDrag();
        keyBar->endDrag();
        closeEntry();
        const bool resize = newExpert != advanced;
        advanced = newExpert;
        upward = newUpward;
        if (resize) setSize(L::width, L::height + (advanced ? L::expertHeight : 0));
        resized();
    }
    undoButton->setEnabled(proc.undo.canUndo());
    redoButton->setEnabled(proc.undo.canRedo());
    {
        auto& dial = *knobFor[ahead];
        const bool off = read(aheadOn) < .5f;
        if (static_cast<bool>(dial.getProperties()["dimmed"]) != off)
        {
            dial.getProperties().set("dimmed", off);
            dial.repaint();
        }
    }
    updateLevelRing();
    std::array<float, controlCount> now;
    for (std::size_t i = 0; i < now.size(); ++i) now[i] = read(static_cast<Control>(i));
    if (now != shown)
    {
        shown = now;
        repaint();
    }
    const bool watching = isShowing(); // the threshold ring needs the levels even with the display off
    proc.watchMeters.store(watching, std::memory_order_relaxed);
    display->update();
}

void Editor::updateLevelRing()
{
    // The detector level (the key signal, or the input without a key) of the last 100 ms, on the
    // threshold dial's scale; nothing new for 300 ms (the host stopped calling) counts as silence.
    const auto end = proc.published.load(std::memory_order_acquire);
    const auto now = juce::Time::getMillisecondCounter();
    if (end != ringSeen)
    {
        ringSeen = end;
        ringTime = now;
    }
    float peak = 0.f;
    if (end > 0 && now - ringTime < 300)
        for (unsigned k = 1; k <= std::min(end, 12u); ++k)
            peak = std::max(peak, proc.history[(end - k) % Processor::columns].key.load(std::memory_order_relaxed));
    const float low = upward ? -30.f : -60.f;
    const float position = peak > 0.f ? std::clamp((toDb(peak) - low) / -low, 0.f, 1.f) : 0.f;
    for (auto id : {threshold, upwardThreshold})
    {
        auto& dial = *knobFor[static_cast<std::size_t>(id)];
        if (std::abs(static_cast<float>(static_cast<double>(dial.getProperties()["level"])) - position) > .002f)
        {
            dial.getProperties().set("level", position);
            dial.repaint();
        }
    }
}

void Editor::timerCallback()
{
    if (selectingMidiTarget)
    {
        updateLearnStatus();
        learnLayer->repaint();
    }
    else if (statusUntil == 0 && (statusMessage.startsWith("Move a MIDI controller") ||
                                  statusMessage.startsWith("Click a control")))
        setStatus({});
    if (statusUntil != 0 && juce::Time::getMillisecondCounter() > statusUntil) setStatus({});
    midiLearnButton->repaint();
    syncToParameters();
}
} // namespace adig
