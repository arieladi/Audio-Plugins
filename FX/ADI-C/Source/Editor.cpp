#include "Editor.h"
#include "../../../Shared/KnobReset.h"
#include "../../../Shared/PeakReadoutReset.h"
#include "../../../Shared/UndoShortcut.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace adic {
namespace {
using Box = juce::Rectangle<int>;
using Plot = juce::Rectangle<float>;
using Tree = juce::AudioProcessorValueTreeState;
const juce::Colour background{0xff1c1d21}, bar{0xff2c2d32}, panel{0xff26272c},
    well{0xff101216};
const juce::Colour edge{0xff41434a}, ink{0xffd8dbe2}, dim{0xff979ba7},
    blue{0xff65baff}, amber{0xffffb449}, red{0xffef6c76};

void caption(juce::Graphics &g, const juce::String &text, Box bounds,
             float height, juce::Colour colour,
             juce::Justification alignment = juce::Justification::centred) {
  g.setColour(colour);
  g.setFont(juce::FontOptions(height));
  g.drawText(text, bounds, alignment, true);
}

float levelDb(float value) {
  return juce::Decibels::gainToDecibels(value, -100.f);
}
float unit(float value) { return std::clamp(value, 0.f, 1.f); }
float levelY(Plot box, float value, float span) {
  return box.getY() + unit(-value / span) * box.getHeight();
}
juce::File library() {
  return juce::File::getSpecialLocation(
             juce::File::userApplicationDataDirectory)
      .getChildFile("ADI Audio")
      .getChildFile("Presets")
      .getChildFile("ADI-C");
}
} // namespace

struct Editor::Theme final : juce::LookAndFeel_V4 {
  Theme() {
    setColour(juce::TextButton::buttonColourId, panel);
    setColour(juce::TextButton::buttonOnColourId, amber);
    setColour(juce::TextButton::textColourOffId, ink);
    setColour(juce::TextButton::textColourOnId, well);
    setColour(juce::ComboBox::backgroundColourId, panel);
    setColour(juce::ComboBox::outlineColourId, edge);
    setColour(juce::ComboBox::textColourId, ink);
    setColour(juce::PopupMenu::backgroundColourId, panel);
    setColour(juce::PopupMenu::textColourId, ink);
    setColour(juce::Slider::textBoxTextColourId, ink);
    setColour(juce::Slider::textBoxBackgroundColourId,
              juce::Colours::transparentBlack);
    setColour(juce::Slider::textBoxOutlineColourId,
              juce::Colours::transparentBlack);
  }

  void drawRotarySlider(juce::Graphics &g, int x, int y, int width, int height,
                        float amount, float start, float end,
                        juce::Slider &slider) override {
    const float diameter = static_cast<float>(std::min(width, height)) - 5.f;
    if (diameter <= 4.f)
      return;
    const auto centre = Box(x, y, width, height).toFloat().getCentre();
    const float radius = diameter * .5f - 2.f;
    const float angle = start + amount * (end - start);
    auto arc = [&](float stop, juce::Colour colour) {
      juce::Path path;
      path.addCentredArc(centre.x, centre.y, radius, radius, 0.f, start, stop,
                         true);
      g.setColour(colour);
      g.strokePath(path, juce::PathStrokeType(std::min(4.f, diameter * .055f),
                                              juce::PathStrokeType::curved,
                                              juce::PathStrokeType::rounded));
    };
    g.setColour(well);
    g.fillEllipse(Plot(diameter, diameter).withCentre(centre));
    arc(end, edge);
    arc(angle, slider.findColour(juce::Slider::rotarySliderFillColourId));
    g.setColour(ink);
    g.drawLine(centre.x + .48f * radius * std::sin(angle),
               centre.y - .48f * radius * std::cos(angle),
               centre.x + .78f * radius * std::sin(angle),
               centre.y - .78f * radius * std::cos(angle), 2.f);
  }

  juce::Label *createSliderTextBox(juce::Slider &slider) override {
    return adi::createCommandResetSliderTextBox(*this, slider);
  }
};

struct Editor::Field final : juce::Component {
  Field(Editor &editor, Control control) : ui(editor), id(control) {
    auto *parameter = ui.proc.state.getParameter(ids[id]);
    setName(parameter->getName(72));
    const bool perBand = id >= firstBand && id < listenKey;
    label.setText(perBand ? getName()
                                .fromFirstOccurrenceOf(" ", false, false)
                                .fromFirstOccurrenceOf(" ", false, false)
                          : getName(),
                  juce::dontSendNotification);
    label.setJustificationType(juce::Justification::centred);
    label.setColour(juce::Label::textColourId, dim);
    if ((choice = dynamic_cast<juce::AudioParameterChoice *>(parameter)) !=
        nullptr) {
      addAndMakeVisible(label);
      addAndMakeVisible(menu);
      menu.setName(getName());
      syncChoices();
      menu.onChange = [this] {
        if (menu.getSelectedId() > 0)
          ui.write(id, float(menu.getSelectedId() - 1));
      };
    } else if (dynamic_cast<juce::AudioParameterBool *>(parameter)) {
      toggle.setButtonText(getName());
      toggle.setName(getName());
      toggle.setClickingTogglesState(true);
      addAndMakeVisible(toggle);
      toggleAttachment = std::make_unique<Tree::ButtonAttachment>(
          ui.proc.state, ids[id], toggle);
    } else {
      addAndMakeVisible(label);
      addAndMakeVisible(knob);
      knob.setName(getName());
      knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
      knob.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 82, 18);
      knob.setColour(juce::Slider::rotarySliderFillColourId,
                     (id >= firstBand && id < listenKey) || id == link ||
                             id == keyLevel
                         ? blue
                         : amber);
      sliderAttachment = std::make_unique<Tree::SliderAttachment>(
          ui.proc.state, ids[id], knob);
      adi::enableCommandClickReset(knob, *parameter);
      knob.textFromValueFunction = [this, parameter](double v) {
        if (id == ahead)
          return juce::String(std::min(v, double(maximumAhead())), 3) + " ms";
        return parameter->getText(parameter->convertTo0to1(float(v)), 40);
      };
      knob.valueFromTextFunction = [this, parameter](const juce::String &t) {
        if (id == ahead)
          return double(std::clamp(t.getFloatValue(), 0.f, maximumAhead()));
        return double(
            parameter->convertFrom0to1(parameter->getValueForText(t)));
      };
    }
    refresh();
  }
  void syncChoices() {
    if (!choice)
      return;
    std::uint32_t mask = 0;
    for (int i = 0; i < choice->choices.size(); ++i)
      if (ui.proc.isChoiceAvailable(id, i))
        mask |= std::uint32_t{1} << i;
    if (mask == visibleChoices)
      return;
    visibleChoices = mask;
    menu.clear(juce::dontSendNotification);
    for (int i = 0; i < choice->choices.size(); ++i)
      if (mask & (std::uint32_t{1} << i))
        menu.addItem(choice->choices[i], i + 1);
  }
  float maximumAhead() const {
    constexpr std::array values{0.f, 1.f, 2.f, 5.f, 10.f, 20.f};
    return values[static_cast<std::size_t>(
        std::clamp(int(ui.read(maxAhead)), 0, 5))];
  }
  void refresh() {
    if (menu.isVisible())
      menu.setSelectedId(1 + juce::roundToInt(ui.read(id)),
                         juce::dontSendNotification);
    if (id == ahead || id == release) {
      const auto current = id == ahead ? maximumAhead() : ui.read(autoRelease);
      if (current != context) {
        context = current;
        knob.updateText();
      }
    }
  }
  void resized() override {
    auto area = getLocalBounds().reduced(1);
    label.setFont(
        juce::FontOptions(std::clamp(float(getWidth()) * .15f, 9.f, 13.f)));
    if (toggleAttachment) {
      toggle.setBounds(area.withSizeKeepingCentre(
          area.getWidth(), std::min(area.getHeight(), 26)));
      return;
    }
    if (!sliderAttachment) {
      label.setBounds(area.removeFromTop(15));
      menu.setBounds(area.withSizeKeepingCentre(
          area.getWidth(), std::min(area.getHeight(), 28)));
      return;
    }
    label.setBounds(area.removeFromBottom(16));
    knob.setBounds(area);
  }
  Editor &ui;
  Control id;
  float context = -1.f;
  juce::AudioParameterChoice *choice = nullptr;
  std::uint32_t visibleChoices = 0;
  juce::Label label;
  juce::ComboBox menu;
  juce::TextButton toggle;
  juce::Slider knob;
  std::unique_ptr<Tree::ButtonAttachment> toggleAttachment;
  std::unique_ptr<Tree::SliderAttachment> sliderAttachment;
};
struct Editor::Graph final : juce::Component {
  Graph(Editor &owner, bool keyPart) : ui(owner), keyView(keyPart) {
    setOpaque(true);
    setName(keyView ? "Sidechain equalizer" : "Compression displays");
  }
  ~Graph() override { endDrag(); }
  struct Sample {
    std::array<float, 2> in{}, out{};
    float key = 0, minimum = 1, maximum = 1;
    bool operator==(const Sample &) const = default;
  };
  Sample load(unsigned seq) const {
    const auto &col = ui.proc.history[seq % Processor::columns];
    return {{{col.inputL.load(std::memory_order_relaxed),
              col.inputR.load(std::memory_order_relaxed)}},
            {{col.outputL.load(std::memory_order_relaxed),
              col.outputR.load(std::memory_order_relaxed)}},
            col.key.load(std::memory_order_relaxed),
            col.gainMin.load(std::memory_order_relaxed),
            col.gainMax.load(std::memory_order_relaxed)};
  }
  void tick() {
    bool changed = dirty;
    if (keyView) {
      for (int i = firstBand; i < listenKey; ++i) {
        auto &previous = cache[static_cast<std::size_t>(i)];
        const auto current = ui.read(static_cast<Control>(i));
        if (previous != current) {
          previous = current;
          changed = true;
        }
      }
      if (lastFs != ui.proc.getSampleRate()) {
        lastFs = ui.proc.getSampleRate();
        changed = true;
      }
      if (changed)
        buildKeyCurve();
    } else {
      bool transferChanged = dirty;
      for (const auto id : {style, threshold, knee, ratio, range, autoThreshold,
                            showKnee, meterScale, showInputMeter}) {
        auto &previous = cache[id];
        const auto current = ui.read(id);
        if (previous != current) {
          previous = current;
          transferChanged = true;
        }
      }
      if (transferChanged) {
        updateBounds();
        buildTransfer();
        changed = true;
      }
      const auto end = ui.proc.published.load(std::memory_order_acquire);
      const auto count = std::min<unsigned>(end - seen, Processor::columns);
      for (unsigned i = 0; i < count; ++i) {
        auto sample = load(end - count + i);
        if (sample == last) {
          if (equal < Processor::columns) {
            ++equal;
            changed = true;
          }
        } else {
          last = sample;
          equal = 0;
          changed = true;
        }
      }
      seen = end;
      syncPeaks();
    }
    dirty = false;
    if (changed)
      repaint();
  }
  void syncPeaks() {
    const auto end = ui.proc.published.load(std::memory_order_acquire);
    const auto count = std::min<unsigned>(end - peakSeen, Processor::columns);
    for (unsigned i = 0; i < count; ++i) {
      const auto s = load(end - count + i);
      peakHold[0] = std::max(peakHold[0], s.in[0]);
      peakHold[1] = std::max(peakHold[1], s.in[1]);
      peakHold[2] = std::max(peakHold[2], s.out[0]);
      peakHold[3] = std::max(peakHold[3], s.out[1]);
      peakHoldGainMin = std::min(peakHoldGainMin, s.minimum);
      peakHoldGainMax = std::max(peakHoldGainMax, s.maximum);
    }
    if (count > 0 && end != seen) {
      last = load(end - 1u);
      seen = end;
    }
    peakSeen = end;
  }
  struct MeterReadoutZones {
    Box grHeader, inputPeak, outputPeak, grPeak;
  };
  MeterReadoutZones meterReadoutZones() const {
    MeterReadoutZones z;
    if (meters.isEmpty())
      return z;
    const auto header = meters.reduced(9, 3).removeFromTop(18).toNearestInt();
    z.grHeader = header.withLeft(header.getX() + header.getWidth() / 2);
    const auto m = content(meters).withTrimmedBottom(14);
    const bool includeInput = ui.read(showInputMeter) > .5f;
    const int number = includeInput ? 5 : 3;
    const float cell = m.getWidth() / float(number);
    const int rowY = juce::roundToInt(m.getBottom() + 12.f);
    const int rowH = std::max(12, juce::roundToInt(meters.getBottom()) - rowY - 2);
    if (includeInput) {
      z.inputPeak = {juce::roundToInt(m.getX()), rowY, juce::roundToInt(cell * 2.f), rowH};
      z.outputPeak = {juce::roundToInt(m.getX() + cell * 2.f), rowY, juce::roundToInt(cell * 2.f), rowH};
      z.grPeak = {juce::roundToInt(m.getX() + cell * 4.f), rowY, juce::roundToInt(cell), rowH};
    } else {
      z.outputPeak = {juce::roundToInt(m.getX()), rowY, juce::roundToInt(cell * 2.f), rowH};
      z.grPeak = {juce::roundToInt(m.getX() + cell * 2.f), rowY, juce::roundToInt(cell), rowH};
    }
    return z;
  }
  void updateBounds() {
    auto area = getLocalBounds().toFloat();
    if (keyView) {
      keyBox = area.reduced(12, 18).withTrimmedTop(5);
      return;
    }
    auto take = [&](float size) {
      auto box = area.removeFromLeft(size);
      area.removeFromLeft(8);
      return box;
    };
    const float width = area.getWidth();
    transfer = ui.read(showKnee) > .5f ? take(width * .278f) : Plot{};
    const auto meterWidth =
        ui.read(showInputMeter) > .5f ? width * .22f : width * .16f;
    historyBox = take(std::max(1.f, area.getWidth() - meterWidth - 8.f));
    meters = area;
  }
  void resized() override {
    updateBounds();
    dirty = true;
  }
  float scale() const {
    constexpr std::array values{9.f, 18.f, 36.f, 72.f, 90.f};
    return values[static_cast<std::size_t>(
        std::clamp(int(ui.read(meterScale)), 0, 4))];
  }
  static Plot content(Plot b) {
    return b.reduced(10, 11).withTrimmedTop(15).withTrimmedBottom(7);
  }
  static float keyX(Plot b, float hz) {
    return b.getX() + b.getWidth() * unit(std::log(std::max(10.f, hz) / 10.f) /
                                          std::log(3000.f));
  }
  static float keyY(Plot b, float gain) {
    return b.getY() + b.getHeight() * unit((30.f - gain) / 60.f);
  }
  void buildTransfer() {
    curve.clear();
    if (transfer.isEmpty())
      return;
    auto b = content(transfer);
    for (int i = 0; i <= 96; ++i) {
      const float u = float(i) / 96;
      const float y = levelY(b, ui.proc.staticOutputDb((u - 1) * 60.f), 60);
      const float x = b.getX() + b.getWidth() * u;
      if (i == 0)
        curve.startNewSubPath(x, y);
      else
        curve.lineTo(x, y);
    }
  }
  void buildKeyCurve() {
    for (auto &p : keyCurves)
      p.clear();
    stereoBands.fill(false);
    stereoBands[0] = true;
    for (int i = 0; i < 6; ++i)
      if (ui.read(bandControl(i, BandField::used)) > .5f &&
          ui.read(bandControl(i, BandField::enabled)) > .5f)
        stereoBands[static_cast<std::size_t>(std::clamp(
            int(ui.read(bandControl(i, BandField::placement))), 0, 2))] = true;
    for (int p = 0; p < 3; ++p)
      if (stereoBands[static_cast<std::size_t>(p)]) {
        auto &path = keyCurves[static_cast<std::size_t>(p)];
        for (int i = 0; i <= 128; ++i) {
          const float u = float(i) / 128;
          const float x = keyBox.getX() + u * keyBox.getWidth();
          const float y = keyY(
              keyBox, ui.proc.keyResponseDb(10.f * std::pow(3000.f, u), p));
          if (i == 0)
            path.startNewSubPath(x, y);
          else
            path.lineTo(x, y);
        }
      }
  }
  void face(juce::Graphics &g, Plot b, const char *title) const {
    g.setColour(well);
    g.fillRoundedRectangle(b, 7);
    caption(g, title, b.reduced(9, 3).removeFromTop(18).toNearestInt(), 11.f,
            dim, juce::Justification::centredLeft);
  }
  void grid(juce::Graphics &g, Plot b, float span) const {
    const float step = span <= 18 ? 3.f : span <= 36 ? 6.f : 12.f;
    for (float db = 0; db >= -span; db -= step) {
      const float y = levelY(b, db, span);
      g.setColour(edge.withAlpha(.58f));
      g.drawHorizontalLine(juce::roundToInt(y), b.getX(), b.getRight());
    }
  }
  static void dot(juce::Graphics &g, float x, float y, juce::Colour c,
                  float radius) {
    g.setColour(c);
    g.fillEllipse(x - radius, y - radius, 2 * radius, 2 * radius);
  }
  void paint(juce::Graphics &g) override {
    g.fillAll(background);
    if (keyView) {
      face(g, getLocalBounds().toFloat(), "Sidechain filter response");
      for (float hz : {20.f, 100.f, 1000.f, 10000.f, 20000.f}) {
        const float x = keyX(keyBox, hz);
        g.setColour(edge);
        g.drawVerticalLine(juce::roundToInt(x), keyBox.getY(),
                           keyBox.getBottom());
        caption(g,
                hz >= 1000 ? juce::String(int(hz / 1000)) + "k"
                           : juce::String(int(hz)),
                {int(x) - 17, int(keyBox.getBottom()) + 1, 34, 13}, 10.f, dim);
      }
      for (float db : {-24.f, -12.f, 0.f, 12.f, 24.f}) {
        g.setColour(edge);
        g.drawHorizontalLine(juce::roundToInt(keyY(keyBox, db)), keyBox.getX(),
                             keyBox.getRight());
      }
      const std::array colours{blue, amber, red};
      for (std::size_t i = 0; i < keyCurves.size(); ++i)
        if (stereoBands[i]) {
          g.setColour(colours[i]);
          g.strokePath(keyCurves[i], juce::PathStrokeType(1.8f));
        }
      for (int b = 0; b < 6; ++b)
        if (ui.read(bandControl(b, BandField::used)) > .5f) {
          const float x = keyX(keyBox,
                               ui.read(bandControl(b, BandField::frequency))),
                      y = keyY(keyBox,
                               ui.read(bandControl(b, BandField::gain)));
          auto c = ui.read(bandControl(b, BandField::enabled)) > .5f
                       ? (b == ui.bandIndex ? amber : blue)
                       : dim;
          dot(g, x, y, c, 6);
          caption(g, juce::String(b + 1), {int(x) - 6, int(y) - 6, 12, 12}, 9.f,
                  well);
        }
      return;
    }
    syncPeaks();
    const auto peakIn = std::max(last.in[0], last.in[1]);
    if (!transfer.isEmpty()) {
      face(g, transfer, "Transfer");
      const auto b = content(transfer);
      grid(g, b, 60);
      g.setColour(edge);
      g.drawLine(b.getX(), b.getBottom(), b.getRight(), b.getY());
      const float x =
          b.getX() + b.getWidth() * unit((ui.read(threshold) + 60.f) / 60.f);
      const float half = ui.read(knee) * b.getWidth() / 120.f;
      g.setColour(amber.withAlpha(.08f));
      g.fillRect(Plot(x - half, b.getY(), 2.f * half, b.getHeight())
                     .getIntersection(b));
      g.setColour(amber);
      g.strokePath(curve, juce::PathStrokeType(2));
      dot(g, x, levelY(b, ui.proc.staticOutputDb(ui.read(threshold)), 60),
          amber, 4.5f);
      if (peakIn > 0) {
        const float db = levelDb(peakIn);
        dot(g, b.getX() + b.getWidth() * unit((db + 60) / 60),
            levelY(b, ui.proc.staticOutputDb(db), 60), blue, 3.f);
      }
    }
    face(g, historyBox, "Input / output / gain change");
    const auto b = content(historyBox);
    const float span = scale();
    grid(g, b, span);
    const auto available = std::min(seen, Processor::columns);
    for (auto &path : tracks)
      path.clear();
    float startX = b.getRight();
    for (unsigned i = 0; i < available; ++i) {
      auto s = load(seen - available + i);
      const float xpos = b.getRight() - b.getWidth() *
                                            float(available - 1u - i) /
                                            float(Processor::columns - 1u);
      const float att = std::max(-levelDb(std::max(1.e-7f, s.minimum)),
                                 levelDb(std::max(1.f, s.maximum)));
      const std::array ys{
          levelY(b, levelDb(std::max(s.in[0], s.in[1])), span),
          levelY(b, levelDb(std::max(s.out[0], s.out[1])), span),
          levelY(b, -att, 24)};
      if (i == 0)
        startX = xpos;
      for (std::size_t k = 0; k < 3; ++k) {
        if (i == 0)
          tracks[k].startNewSubPath(xpos, ys[k]);
        else
          tracks[k].lineTo(xpos, ys[k]);
      }
    }
    if (available > 1) {
      auto fill = tracks[0];
      fill.lineTo(b.getRight(), b.getBottom());
      fill.lineTo(startX, b.getBottom());
      fill.closeSubPath();
      g.setColour(dim.withAlpha(.28f));
      g.fillPath(fill);
      auto reduction = tracks[2];
      reduction.lineTo(b.getRight(), b.getY());
      reduction.lineTo(startX, b.getY());
      reduction.closeSubPath();
      g.setColour(red.withAlpha(.23f));
      g.fillPath(reduction);
      g.setColour(red);
      g.strokePath(tracks[2], juce::PathStrokeType(1.2f));
      g.setColour(blue);
      g.strokePath(tracks[1], juce::PathStrokeType(1.6f));
    }
    face(g, meters, "Meters");
    const auto zones = meterReadoutZones();
    const float heldReduction = levelDb(std::max(1.e-7f, peakHoldGainMin));
    const float heldBoost = levelDb(std::max(1.f, peakHoldGainMax));
    const float signedGain =
        heldBoost > std::abs(heldReduction) ? heldBoost : heldReduction;
    caption(g,
            (signedGain > 0 ? "+" : "") + juce::String(signedGain, 1) + " dB",
            zones.grHeader, 11.f, signedGain > 0 ? amber : red,
            juce::Justification::centredRight);
    auto m = content(meters).withTrimmedBottom(14);
    const bool includeInput = ui.read(showInputMeter) > .5f;
    const int number = includeInput ? 5 : 3;
    const float cell = m.getWidth() / float(number);
    const auto liveGain = std::max(-levelDb(std::max(1.e-7f, last.minimum)),
                                   levelDb(std::max(1.f, last.maximum)));
    const auto heldGainMag = std::max(-heldReduction, heldBoost);
    for (int i = 0; i < number; ++i) {
      const int ch = includeInput ? i : i + 2;
      const auto x = m.getX() + float(i) * cell;
      const auto barArea =
          Plot(x + cell * .17f, m.getY(), cell * .66f, m.getHeight());
      const float value =
          ch < 2   ? levelDb(last.in[static_cast<std::size_t>(ch)])
          : ch < 4 ? levelDb(last.out[static_cast<std::size_t>(ch - 2)])
                   : -liveGain;
      const float y = levelY(m, value, ch == 4 ? 24.f : span);
      g.setColour(panel);
      g.fillRect(barArea);
      g.setColour(ch == 4 ? red : ch < 2 ? dim : blue);
      g.fillRect(ch == 4 ? barArea.withBottom(y) : barArea.withTop(y));
      const float heldValue =
          ch < 4 ? levelDb(peakHold[static_cast<std::size_t>(ch)])
                 : -heldGainMag;
      if ((ch < 4 && peakHold[static_cast<std::size_t>(ch)] > 0.f) ||
          (ch == 4 && heldGainMag > 0.05f)) {
        const float holdY = levelY(m, heldValue, ch == 4 ? 24.f : span);
        g.setColour(ink);
        g.drawHorizontalLine(juce::roundToInt(holdY), barArea.getX(),
                             barArea.getRight());
      }
      constexpr std::array tags{"In L", "In R", "L", "R", "GR"};
      caption(g, tags[static_cast<std::size_t>(ch)],
              {int(x), int(m.getBottom() + 1), int(cell), 11}, 9.f, dim);
    }
    auto peakText = [](float linear) {
      const float d = levelDb(linear);
      return d <= -99.9f ? juce::String("-inf") : juce::String(d, 1);
    };
    if (includeInput)
      caption(g, peakText(std::max(peakHold[0], peakHold[1])), zones.inputPeak,
              9.5f, dim);
    caption(g, peakText(std::max(peakHold[2], peakHold[3])), zones.outputPeak,
            9.5f, ink);
    caption(g, (signedGain > 0 ? "+" : "") + juce::String(signedGain, 1),
            zones.grPeak, 9.5f, signedGain > 0 ? amber : red);
  }
  void endDrag() {
    for (auto &id : drag) {
      if (id != controlCount) {
        ui.proc.state.getParameter(ids[id])->endChangeGesture();
        id = controlCount;
      }
    }
  }
  void mouseDown(const juce::MouseEvent &e) override {
    endDrag();
    if (!keyView) {
      const auto zones = meterReadoutZones();
      auto clearGain = [this] {
        peakHoldGainMin = 1.f;
        peakHoldGainMax = 1.f;
        peakSeen = ui.proc.published.load(std::memory_order_acquire);
        repaint();
      };
      if (adi::handlePeakReadoutClick(
              e, adi::peakReadoutZone(zones.grHeader, clearGain),
              adi::peakReadoutZone(zones.grPeak, clearGain),
              adi::peakReadoutZone(zones.inputPeak,
                                   [this] {
                                     peakHold[0] = peakHold[1] = 0.f;
                                     peakSeen = ui.proc.published.load(
                                         std::memory_order_acquire);
                                     repaint();
                                   }),
              adi::peakReadoutZone(zones.outputPeak, [this] {
                peakHold[2] = peakHold[3] = 0.f;
                peakSeen = ui.proc.published.load(std::memory_order_acquire);
                repaint();
              })))
        return;
    }
    auto start = [this](Control id, std::size_t index) {
      if (ui.proc.isControlAvailable(id)) {
        drag[index] = id;
        ui.proc.state.getParameter(ids[id])->beginChangeGesture();
      }
    };
    if (keyView && keyBox.contains(e.position)) {
      float distance = 18.f;
      int band = -1;
      for (int b = 0; b < 6; ++b)
        if (ui.read(bandControl(b, BandField::used)) > .5f) {
          const auto p = juce::Point<float>{
              keyX(keyBox, ui.read(bandControl(b, BandField::frequency))),
              keyY(keyBox, ui.read(bandControl(b, BandField::gain)))};
          const auto d = p.getDistanceFrom(e.position);
          if (d < distance) {
            distance = d;
            band = b;
          }
        }
      if (band < 0)
        return;
      ui.selectBand(band);
      ui.proc.undo.beginNewTransaction("Move key EQ band");
      start(bandControl(band, BandField::frequency), 0);
      const auto shape = int(ui.read(bandControl(band, BandField::shape)));
      if (shape == 0 || shape == 1 || shape == 3 || shape == 7 || shape == 8)
        start(bandControl(band, BandField::gain), 1);
    } else if (!keyView && transfer.contains(e.position)) {
      ui.proc.undo.beginNewTransaction("Change threshold");
      start(threshold, 0);
    }
  }
  void mouseDrag(const juce::MouseEvent &e) override {
    if (drag[0] == controlCount)
      return;
    const auto b = keyView ? keyBox : content(transfer);
    const float nx = unit((e.position.x - b.getX()) / b.getWidth());
    const float y = unit((e.position.y - b.getY()) / b.getHeight());
    const std::array values{keyView ? 10.f * std::pow(3000.f, nx)
                                    : (nx - 1.f) * 60.f,
                            30.f - y * 60.f};
    for (std::size_t i = 0; i < drag.size(); ++i)
      if (drag[i] != controlCount) {
        auto *p = ui.proc.state.getParameter(ids[drag[i]]);
        p->setValueNotifyingHost(p->convertTo0to1(values[i]));
      }
    tick();
  }
  void mouseUp(const juce::MouseEvent &) override { endDrag(); }
  Editor &ui;
  bool keyView, dirty = true;
  Plot transfer, historyBox, meters, keyBox;
  juce::Path curve;
  std::array<juce::Path, 3> tracks;
  std::array<juce::Path, 3> keyCurves;
  std::array<bool, 3> stereoBands{};
  std::array<float, controlCount> cache{};
  double lastFs = 0.;
  Sample last{};
  std::array<float, 4> peakHold{};
  float peakHoldGainMin = 1.f, peakHoldGainMax = 1.f;
  unsigned equal = 0, seen = 0, peakSeen = 0;
  std::array<Control, 2> drag{controlCount, controlCount};
};

Editor::Editor(Processor &processor)
    : AudioProcessorEditor(processor), proc(processor),
      theme(std::make_unique<Theme>()),
      graph(std::make_unique<Graph>(*this, false)),
      keyGraph(std::make_unique<Graph>(*this, true)) {
  setLookAndFeel(theme.get());
  setOpaque(true);
  setWantsKeyboardFocus(true);
  for (auto *b : {&previous, &next, &save, &undoButton, &redoButton, &slotA,
                  &slotB, &copy, &options})
    addAndMakeVisible(*b);
  addAndMakeVisible(presets);
  addAndMakeVisible(*graph);
  addChildComponent(*keyGraph);
  constexpr std::array<const char *, 3> names{"Dynamics", "Levels", "Timing"};
  for (int i = 0; i < 3; ++i) {
    auto &b = pageButtons[static_cast<std::size_t>(i)];
    b.setButtonText(names[static_cast<std::size_t>(i)]);
    b.onClick = [this, i] {
      page = i;
      layoutControls();
    };
    addAndMakeVisible(b);
  }
  for (int i = 0; i < 6; ++i) {
    auto &b = bandButtons[static_cast<std::size_t>(i)];
    b.setButtonText(juce::String(i + 1));
    b.setName("Edit key EQ band " + juce::String(i + 1));
    b.onClick = [this, i] { selectBand(i); };
    addChildComponent(b);
  }
  keyOpen = read(showKey) > .5f && proc.isControlAvailable(firstBand);
  configuration.fill(-1);
  presets.setName("Compressor preset");
  previous.setName("Previous preset");
  next.setName("Next preset");
  previous.onClick = [this] {
    const int n = presetFiles.size() + 1;
    choosePreset(1 + (std::max(1, presets.getSelectedId()) - 2 + n) % n);
  };
  next.onClick = [this] {
    const int n = presetFiles.size() + 1;
    choosePreset(1 + std::max(1, presets.getSelectedId()) % n);
  };
  save.onClick = [this] { browsePreset(true); };
  presets.onChange = [this] { choosePreset(presets.getSelectedId()); };
  undoButton.onClick = [this] {
    graph->endDrag();
    keyGraph->endDrag();
    proc.state.copyState();
    proc.undo.undo();
    timerCallback();
  };
  redoButton.onClick = [this] {
    graph->endDrag();
    keyGraph->endDrag();
    proc.state.copyState();
    proc.undo.redo();
    timerCallback();
  };
  slotA.onClick = [this] { chooseSlot(0); };
  slotB.onClick = [this] { chooseSlot(1); };
  copy.onClick = [this] { proc.copyComparisonSlot(); };
  options.onClick = [this] { showOptions(); };
  updateSlots();
  refreshPresets();
  const auto initialWidth = std::clamp(
      int(proc.state.state.getProperty("editorWidth", 1100)), 825, 2200);
  const auto initialHeight = std::clamp(
      int(proc.state.state.getProperty("editorHeight", keyOpen ? 910 : 680)),
      keyOpen ? 683 : 510, keyOpen ? 1820 : 1360);
  setResizable(true, true);
  setResizeLimits(825, keyOpen ? 683 : 510, 2200, keyOpen ? 1820 : 1360);
  setSize(initialWidth, initialHeight);
  timerCallback();
  if (isShowing())
    startTimerHz(20);
}
Editor::~Editor() {
  stopTimer();
  graph->endDrag();
  keyGraph->endDrag();
  proc.watchMeters.store(false, std::memory_order_release);
  proc.cancelMidiLearn();
  proc.saveEditedMidiMappings();
  for (auto &f : fields)
    if (f)
      f->removeMouseListener(this);
  setLookAndFeel(nullptr);
}
void Editor::visibilityChanged() {
  if (!isShowing()) {
    stopTimer();
    graph->endDrag();
    keyGraph->endDrag();
    proc.watchMeters.store(false, std::memory_order_release);
    return;
  }
  timerCallback();
  startTimerHz(20);
}
bool Editor::keyPressed(const juce::KeyPress &key) {
  return adi::handleUndoRedoShortcut(
      key,
      [this] {
        graph->endDrag();
        keyGraph->endDrag();
        proc.state.copyState();
        proc.undo.undo();
        timerCallback();
      },
      [this] {
        graph->endDrag();
        keyGraph->endDrag();
        proc.state.copyState();
        proc.undo.redo();
        timerCallback();
      });
}
float Editor::read(Control id) const {
  return proc.state.getRawParameterValue(ids[id])->load(
      std::memory_order_relaxed);
}
void Editor::write(Control id, float value) {
  auto *p = proc.state.getParameter(ids[id]);
  const auto norm = p->convertTo0to1(value);
  if (p->getValue() == norm)
    return;
  proc.undo.beginNewTransaction(p->getName(96));
  p->beginChangeGesture();
  p->setValueNotifyingHost(norm);
  p->endChangeGesture();
}
void Editor::mouseDown(const juce::MouseEvent &e) {
  if (!selectingMidiTarget)
    return;
  auto *source = e.originalComponent;
  for (int i = 0; i < controlCount; ++i) {
    if (i == midi || i == showKnee || i == showKey || i == bypass ||
        !fields[static_cast<std::size_t>(i)])
      continue;
    auto &f = *fields[static_cast<std::size_t>(i)];
    if (&f == source || f.isParentOf(source)) {
      selectingMidiTarget = false;
      proc.armMidiLearn(i);
      statusMessage = "Move a MIDI controller for " +
                      proc.state.getParameter(ids[i])->getName(50);
      repaint(footerBounds);
      return;
    }
  }
}
void Editor::showOptions() {
  juce::PopupMenu menu, remove;
  juce::PopupMenu playback;
  playback.addItem(8, "Use selected quality", true, !proc.playbackQualityLimited());
  playback.addItem(9, "Limit playback to 1.536 MHz", true, proc.playbackQualityLimited());
  menu.addSubMenu("Playback oversampling", playback);
  menu.addItem(1, "Show transfer curve", true, read(showKnee) > .5f);
  menu.addItem(7, "Show input meters", true, read(showInputMeter) > .5f);
  menu.addItem(2, "Enable MIDI control", true, read(midi) > .5f);
  const bool learning = selectingMidiTarget || proc.pendingMidiLearn() >= 0;
  menu.addItem(3, learning ? "Cancel MIDI Learn" : "Learn MIDI controller...",
               read(midi) > .5f);
  bool any = false;
  for (int i = 0; i < controlCount; ++i) {
    const int cc = proc.midiControllerFor(i);
    if (cc < 0)
      continue;
    any = true;
    remove.addItem(100 + i, proc.state.getParameter(ids[i])->getName(64) +
                                " (CC " + juce::String(cc) + ")");
  }
  menu.addSubMenu("Remove MIDI mapping", remove, any);
  menu.addItem(4, "Clear all MIDI mappings", any);
  menu.addItem(5, "Save current MIDI mapping");
  menu.addItem(6, "Revert MIDI mapping");
  const auto safe = juce::Component::SafePointer<Editor>(this);
  menu.showMenuAsync(
      juce::PopupMenu::Options().withTargetComponent(&options),
      [safe, learning](int result) {
        if (!safe || result == 0)
          return;
        if (result == 8 || result == 9)
          safe->proc.setPlaybackQualityLimit(result == 9);
        else if (result == 1)
          safe->write(showKnee, safe->read(showKnee) > .5f ? 0.f : 1.f);
        else if (result == 7)
          safe->write(showInputMeter,
                      safe->read(showInputMeter) > .5f ? 0.f : 1.f);
        else if (result == 2) {
          safe->write(midi, safe->read(midi) > .5f ? 0.f : 1.f);
          safe->selectingMidiTarget = false;
          safe->proc.cancelMidiLearn();
        } else if (result == 3) {
          safe->selectingMidiTarget = !learning;
          safe->proc.cancelMidiLearn();
          safe->statusMessage =
              learning ? "" : "Touch a control, then move a MIDI controller";
        } else if (result == 4)
          safe->proc.clearMidiMappings();
        else if (result == 5)
          safe->statusMessage = safe->proc.saveMidiMappings()
                                    ? "MIDI mapping saved"
                                    : "Could not save the MIDI mapping";
        else if (result == 6)
          safe->statusMessage = safe->proc.revertMidiMappings()
                                    ? "MIDI mapping restored"
                                    : "Could not read the saved MIDI mapping";
        else if (result >= 100 && result < 100 + controlCount)
          safe->proc.clearMidiMapping(result - 100);
        safe->timerCallback();
        safe->repaint(safe->footerBounds);
      });
}

void Editor::updateSlots() {
  const int active = proc.activeComparisonSlot();
  slotA.setToggleState(active == 0, juce::dontSendNotification);
  slotB.setToggleState(active == 1, juce::dontSendNotification);
  copy.setButtonText(active == 0 ? "Copy A to B" : "Copy B to A");
}
void Editor::chooseSlot(int target) {
  graph->endDrag();
  keyGraph->endDrag();
  proc.selectComparisonSlot(target);
  updateSlots();
  timerCallback();
}
void Editor::refreshPresets(const juce::File &selected) {
  presetFiles =
      library().findChildFiles(juce::File::findFiles, false, "*.adic");
  presetFiles.sort();
  presets.clear(juce::dontSendNotification);
  presets.addItem("Default", 1);
  int current = 1;
  for (int i = 0; i < presetFiles.size(); ++i) {
    auto &f = presetFiles.getReference(i);
    presets.addItem(f.getFileNameWithoutExtension(), 2 + i);
    if (f == selected)
      current = 2 + i;
  }
  presets.addSeparator();
  presets.addItem("Open preset file...", 100000);
  presets.setSelectedId(current, juce::dontSendNotification);
  if (selected != juce::File() && current == 1)
    presets.setText(selected.getFileNameWithoutExtension(),
                    juce::dontSendNotification);
}
void Editor::choosePreset(int index) {
  if (index == 100000) {
    browsePreset(false);
    return;
  }
  if (index == 1) {
    proc.loadDefaultPreset();
  } else if (index >= 2 && index <= 1 + presetFiles.size()) {
    juce::MemoryBlock data;
    const auto file = presetFiles[index - 2];
    if (file.getSize() > 262144 || !file.loadFileAsData(data) ||
        !proc.loadUserPreset(data.getData(), static_cast<int>(data.getSize()))) {
      statusMessage = "Could not load " + file.getFileName();
      repaint(footerBounds);
      return;
    }
  } else
    return;
  statusMessage.clear();
  presets.setSelectedId(index, juce::dontSendNotification);
  timerCallback();
  repaint(footerBounds);
}
void Editor::browsePreset(bool saving) {
  const auto folder = library();
  if (saving && folder.createDirectory().failed()) {
    statusMessage = "Could not create preset folder";
    repaint(footerBounds);
    return;
  }
  chooser = std::make_unique<juce::FileChooser>(
      saving ? "Save compressor preset" : "Open compressor preset", folder,
      "*.adic");
  const auto safe = juce::Component::SafePointer<Editor>(this);
  const int flags = saving ? (juce::FileBrowserComponent::saveMode |
                              juce::FileBrowserComponent::warnAboutOverwriting)
                           : juce::FileBrowserComponent::openMode;
  chooser->launchAsync(
      flags | juce::FileBrowserComponent::canSelectFiles,
      [safe, saving](const juce::FileChooser &dialog) {
        if (!safe)
          return;
        auto file = dialog.getResult();
        if (file == juce::File())
          return;
        juce::MemoryBlock data;
        bool ok = false;
        if (saving) {
          file = file.withFileExtension("adic");
          safe->proc.getStateInformation(data);
          ok = file.replaceWithData(data.getData(), data.getSize());
        } else
          ok = file.getSize() <= 262144 && file.loadFileAsData(data) &&
               safe->proc.loadUserPreset(data.getData(),
                                       static_cast<int>(data.getSize()));
        safe->statusMessage =
            ok ? juce::String()
               : (saving ? "Could not save " : "Could not load ") +
                     file.getFileName();
        if (ok)
          safe->refreshPresets(file);
        safe->timerCallback();
        safe->repaint(safe->footerBounds);
      });
}

void Editor::selectBand(int band) {
  bandIndex = std::clamp(band, 0, 5);
  layoutControls();
  keyGraph->repaint();
}
void Editor::resized() {
  proc.state.state.setProperty("editorWidth", getWidth(), nullptr);
  proc.state.state.setProperty("editorHeight", getHeight(), nullptr);
  layoutControls();
}
void Editor::layoutControls() {
  for (auto &f : fields)
    if (f)
      f->setVisible(false);
  const float sx = float(getWidth()) / 1100.f,
              sy = float(getHeight()) / (keyOpen ? 910.f : 680.f);
  auto box = [=](int x, int y, int w, int h) {
    return Box(juce::roundToInt(x * sx), juce::roundToInt(y * sy),
               juce::roundToInt((x + w) * sx) - juce::roundToInt(x * sx),
               juce::roundToInt((y + h) * sy) - juce::roundToInt(y * sy));
  };
  auto place = [&](Control id, Box b) {
    auto &f = fields[id];
    if (!proc.isControlAvailable(id))
      return;
    if (!f) {
      f = std::make_unique<Field>(*this, id);
      addChildComponent(*f);
      f->addMouseListener(this, true);
    }
    f->syncChoices();
    f->setBounds(b.reduced(2, 0));
    f->setVisible(true);
    f->refresh();
  };
  auto row = [&](Box b, std::initializer_list<Control> list) {
    int n = 0;
    for (auto id : list)
      if (proc.isControlAvailable(id))
        ++n;
    for (auto id : list)
      if (proc.isControlAvailable(id))
        place(id, b.removeFromLeft(b.getWidth() / n--));
  };
  auto head = box(12, 4, 1076, 33);
  auto take = [&](int width) {
    return head.removeFromLeft(int(float(width) * sx)).reduced(1, 2);
  };
  place(bypass, take(60));
  titleBounds = take(78);
  previous.setBounds(take(27));
  presets.setBounds(take(174));
  next.setBounds(take(27));
  take(9);
  save.setBounds(take(52));
  undoButton.setBounds(take(49));
  redoButton.setBounds(take(49));
  take(9);
  slotA.setBounds(take(30));
  slotB.setBounds(take(30));
  copy.setBounds(take(95));
  options.setBounds(head.removeFromRight(int(sx * 78)).reduced(1, 2));
  graph->setBounds(box(16, 48, 1068, 300));
  controlsBounds = box(16, 358, 1068, 205);
  keyBounds = box(16, 574, 1068, keyOpen ? 303 : 73);
  footerBounds = box(0, keyOpen ? 888 : 658, 1100, 22);
  auto tabArea = box(30, 367, 330, 26);
  for (int i = 0; i < 3; ++i) {
    auto &b = pageButtons[static_cast<std::size_t>(i)];
    b.setBounds(tabArea.removeFromLeft(tabArea.getWidth() / (3 - i)));
    b.setToggleState(page == i, juce::dontSendNotification);
  }
  if (page == 0) {
    place(style, box(32, 409, 139, 52));
    place(autoThreshold, box(30, 466, 143, 27));
    if (read(autoThreshold) > .5f)
      place(lockThreshold, box(30, 495, 143, 27));
    row(box(178, 404, 892, 122),
        {threshold, ratio, knee, range, attack, release, hold, wet});
    auto switches = box(460, 527, 610, 27);
    row(switches, {autoRelease, autoGain, showKnee, showInputMeter});
  } else if (page == 1) {
    row(box(33, 406, 1034, 120),
        {input, inputPan, wet, wetPan, dry, dryPan, output, outputPan, mix});
    row(box(714, 530, 341, 25), {autoGain, showInputMeter});
  } else {
    row(box(33, 405, 1031, 59),
        {character, characterRouting, quality, maxAhead, meterScale});
    row(box(33, 469, 725, 82), {drive, ahead, keyLevel});
    row(box(766, 489, 299, 40), {midi, listenDelta});
  }

  place(keySource, box(32, 588, 177, 47));
  place(listenKey, box(217, 602, 138, 28));
  place(link, box(366, 579, 116, 65));
  place(linkMode, box(490, 588, 152, 47));
  if (read(keySource) == 2.f) {
    place(sync, box(650, 588, 112, 47));
    place(offset, box(767, 579, 93, 65));
    place(length, box(860, 579, 93, 65));
  } else if (proc.getMainBusNumOutputChannels() > 2) {
    row(box(647, 592, 282, 41), {linkCentre, linkSurround, linkTop, linkLfe});
  }
  place(showKey, box(942, 599, 129, 34));
  if (fields[showKey])
    fields[showKey]->toggle.setButtonText(keyOpen ? "Close key EQ"
                                                  : "Open key EQ");
  keyGraph->setVisible(keyOpen);
  if (keyOpen) {
    keyGraph->setBounds(box(30, 655, 631, 209));
    auto strip = box(671, 653, 397, 25);
    for (int i = 0; i < 6; ++i) {
      auto &button = bandButtons[static_cast<std::size_t>(i)];
      button.setBounds(strip.removeFromLeft(strip.getWidth() / (6 - i)));
      button.setToggleState(i == bandIndex, juce::dontSendNotification);
    }
    auto id = [&](BandField f) { return bandControl(bandIndex, f); };
    row(box(670, 684, 400, 27), {id(BandField::used), id(BandField::enabled)});
    row(box(670, 715, 400, 43),
        {id(BandField::shape), id(BandField::slope), id(BandField::placement)});
    row(box(670, 764, 400, 101),
        {id(BandField::frequency), id(BandField::gain), id(BandField::q)});
    if (proc.getMainBusNumOutputChannels() > 2) {
      place(id(BandField::speakers), box(460, 657, 184, 42));
    }
  }
  for (auto &button : bandButtons)
    button.setVisible(keyOpen && proc.isControlAvailable(firstBand));
  repaint();
}
void Editor::paint(juce::Graphics &g) {
  g.fillAll(background);
  g.setColour(bar);
  g.fillRect(0, 0, getWidth(), titleBounds.getBottom() + 4);
  caption(g, "ADI-C", titleBounds, 17.f, ink);
  g.setColour(panel);
  g.fillRoundedRectangle(controlsBounds.toFloat(), 8);
  g.setColour(panel.interpolatedWith(blue, .055f));
  g.fillRoundedRectangle(keyBounds.toFloat(), 7);
  g.setColour(blue.withAlpha(.47f));
  g.drawRoundedRectangle(keyBounds.toFloat().reduced(.5f), 7, 1);
  g.setColour(well);
  g.fillRect(footerBounds);
  caption(g, statusMessage.isEmpty() ? footerText : statusMessage,
          footerBounds.reduced(13, 0), 11.f, dim,
          juce::Justification::centredLeft);
}
void Editor::timerCallback() {
  const bool open = read(showKey) > .5f && proc.isControlAvailable(firstBand);
  if (open != keyOpen) {
    const float heightFactor = open ? 910.f / 680.f : 680.f / 910.f;
    keyGraph->endDrag();
    const int targetHeight =
        juce::roundToInt(float(getHeight()) * heightFactor);
    keyOpen = open;
    setResizeLimits(825, keyOpen ? 683 : 510, 2200, keyOpen ? 1820 : 1360);
    setSize(getWidth(), targetHeight);
  }
  const std::array nextConfig{int(read(style)),
                              int(read(autoThreshold)),
                              int(read(maxAhead)),
                              int(read(keySource)),
                              int(read(character)),
                              int(read(autoRelease)),
                              int(read(linkMode)),
                              int(read(showKnee)),
                              int(read(showInputMeter)),
                              int(read(quality)),
                              proc.getMainBusNumOutputChannels(),
                              keyOpen ? 1 : 0};
  if (configuration != nextConfig) {
    configuration = nextConfig;
    layoutControls();
  }
  for (auto &f : fields)
    if (f && f->isVisible())
      f->refresh();
  updateSlots();
  undoButton.setEnabled(proc.undo.canUndo());
  redoButton.setEnabled(proc.undo.canRedo());
  const bool watching = isShowing();
  proc.watchMeters.store(watching, std::memory_order_release);
  if (watching) {
    graph->tick();
    if (keyOpen)
      keyGraph->tick();
  }
  if (!selectingMidiTarget && proc.pendingMidiLearn() < 0 &&
      statusMessage.startsWith("Move a MIDI controller")) {
    statusMessage.clear();
    repaint(footerBounds);
  }
  const auto hz = proc.getSampleRate();
  const auto text =
      juce::String(proc.getLatencySamples()) + " samples delay    " +
      (hz > 0 ? juce::String(hz / 1000., 1) + " kHz    " : "") +
      juce::String(proc.getMainBusNumOutputChannels()) + " channels" +
      (proc.playbackQualityLimited()
           ? "    Oversampling " + juce::String(1 << int(read(quality))) + "x requested / " +
             juce::String(1 << proc.effectiveQuality()) + "x effective"
           : "");
  if (text != footerText) {
    footerText = text;
    repaint(footerBounds);
  }
}
} // namespace adic
