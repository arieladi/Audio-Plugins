#include "Editor.h"
#include "../../../Shared/KnobReset.h"
#include "../../../Shared/PeakReadoutReset.h"
#include "../../../Shared/UndoShortcut.h"
#include "DisplaySpectrum.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace adids {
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
float frequencyX(Plot box, float frequency) {
  return box.getX() +
         box.getWidth() *
             unit(std::log10(std::max(200.f, frequency) / 200.f) * .5f);
}
float cursorFrequency(Plot box, float x) {
  return std::clamp(
      200.f * std::pow(100.f, unit((x - box.getX()) / box.getWidth())), 2000.f,
      20000.f);
}
juce::File library() {
  return juce::File::getSpecialLocation(
             juce::File::userApplicationDataDirectory)
      .getChildFile("ADI Audio")
      .getChildFile("Presets")
      .getChildFile("ADI-DS");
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
  Field(Editor &owner, Control control) : ui(owner), id(control) {
    auto *p = ui.proc.state.getParameter(ids[id]);
    const auto title = p->getName(64);
    setName(title);
    label.setText(title, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, dim);
    label.setFont(juce::FontOptions(11.f));
    label.setJustificationType(juce::Justification::centred);
    if (auto *choice = dynamic_cast<juce::AudioParameterChoice *>(p)) {
      addAndMakeVisible(label);
      for (int i = 0; i < choice->choices.size(); ++i) {
        auto *button = segments.add(new juce::TextButton(choice->choices[i]));
        button->setName(title + " " + choice->choices[i]);
        button->onClick = [this, i] {
          ui.write(id, static_cast<float>(i));
          refresh();
        };
        addAndMakeVisible(*button);
      }
      refresh();
    } else if (dynamic_cast<juce::AudioParameterBool *>(p) != nullptr) {
      toggle.setButtonText(title);
      toggle.setName(title);
      toggle.setClickingTogglesState(true);
      addAndMakeVisible(toggle);
      switchBinding = std::make_unique<Tree::ButtonAttachment>(ui.proc.state,
                                                               ids[id], toggle);
    } else {
      addAndMakeVisible(label);
      addAndMakeVisible(knob);
      knob.setName(title);
      knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
      knob.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 84, 18);
      knob.setColour(juce::Slider::rotarySliderFillColourId,
                     (id == highPass || id == lowPass) ? blue : amber);
      knobBinding = std::make_unique<Tree::SliderAttachment>(ui.proc.state,
                                                             ids[id], knob);
      adi::enableCommandClickReset(knob, *p);
      knob.textFromValueFunction = [p](double v) {
        return p->getText(p->convertTo0to1(static_cast<float>(v)), 32);
      };
      knob.valueFromTextFunction = [p](const juce::String &text) {
        return double(p->convertFrom0to1(p->getValueForText(text)));
      };
      knob.updateText();
    }
  }
  void refresh() {
    if (segments.isEmpty())
      return;
    const int active = juce::roundToInt(ui.read(id));
    for (int i = 0; i < segments.size(); ++i)
      segments[i]->setToggleState(i == active, juce::dontSendNotification);
  }
  void resized() override {
    auto b = getLocalBounds();
    if (switchBinding) {
      toggle.setBounds(b.reduced(1));
      return;
    }
    if (!segments.isEmpty()) {
      label.setBounds(b.removeFromTop(14));
      b = b.withSizeKeepingCentre(b.getWidth(), std::min(25, b.getHeight()));
      for (int i = 0; i < segments.size(); ++i)
        segments[i]->setBounds(
            b.removeFromLeft(b.getWidth() / (segments.size() - i)));
    } else {
      label.setBounds(b.removeFromBottom(15));
      knob.setBounds(b);
    }
  }

  Editor &ui;
  Control id;
  juce::Label label;
  juce::Slider knob;
  juce::TextButton toggle;
  juce::OwnedArray<juce::TextButton> segments;
  std::unique_ptr<Tree::SliderAttachment> knobBinding;
  std::unique_ptr<Tree::ButtonAttachment> switchBinding;
};

struct Editor::Graph final : juce::Component {
  explicit Graph(Editor &owner) : ui(owner) {
    setName("Spectrum, de-essing history and meters");
  }
  ~Graph() override { endDrag(); }

  void resized() override {
    auto area = getLocalBounds();
    meters = area.removeFromRight(92);
    area.removeFromRight(10);
    history = area.removeFromBottom(ui.getHeight() < 600 ? 64 : 84).toFloat();
    area.removeFromBottom(8);
    spectrum = area.toFloat();
    dirty = true;
  }

  struct Readout {
    float inL = 0.f, inR = 0.f, outL = 0.f, outR = 0.f, key = 0.f, gain = 1.f;
    bool operator==(const Readout &) const = default;
  };
  Readout column(unsigned index) const {
    const auto &c = ui.proc.history[index % Processor::columns];
    return {c.inputL.load(std::memory_order_relaxed),
            c.inputR.load(std::memory_order_relaxed),
            c.outputL.load(std::memory_order_relaxed),
            c.outputR.load(std::memory_order_relaxed),
            c.keyBand.load(std::memory_order_relaxed),
            c.gainMin.load(std::memory_order_relaxed)};
  }
  void tick() {
    const auto end = ui.proc.published.load(std::memory_order_acquire);
    const auto count = std::min(end - epoch, Processor::columns);
    if (end < epoch)
      equalColumns = 0;
    const bool wasSettled = equalColumns >= Processor::columns;
    float intervalGain = 1.f;
    std::array<float, 4> intervalLevels{};
    for (unsigned i = 0; i < count; ++i) {
      const auto c = column(end - count + i);
      equalColumns =
          (c == last) ? std::min(Processor::columns, equalColumns + 1) : 1u;
      last = c;
      intervalGain = std::min(intervalGain, c.gain);
      const std::array<float, 4> current{c.inL, c.inR, c.outL, c.outR};
      for (std::size_t k = 0; k < current.size(); ++k)
        intervalLevels[k] = std::max(intervalLevels[k], current[k]);
    }
    if (count > 0) {
      levels = intervalLevels;
      gr = std::max(0.f, -levelDb(intervalGain));
    }
    syncPeaks();
    const std::array<float, 7> current{ui.read(threshold),  ui.read(range),
                                       ui.read(highPass),   ui.read(lowPass),
                                       ui.read(bandMode),   ui.read(listenKey),
                                       ui.read(listenDelta)};
    const bool spectralChange = analyser.update(ui.proc);
    if (dirty || spectralChange || current != settings ||
        (count > 0 && (!wasSettled || equalColumns < Processor::columns))) {
      settings = current;
      repaint();
    }
    epoch = end;
    dirty = false;
  }
  void syncPeaks() {
    const auto end = ui.proc.published.load(std::memory_order_acquire);
    const auto count = std::min(end - peakSeen, Processor::columns);
    for (unsigned i = 0; i < count; ++i) {
      const auto c = column(end - count + i);
      peaks[0] = std::max(peaks[0], c.inL);
      peaks[1] = std::max(peaks[1], c.inR);
      peaks[2] = std::max(peaks[2], c.outL);
      peaks[3] = std::max(peaks[3], c.outR);
      grHold = std::max(grHold, std::max(0.f, -levelDb(c.gain)));
    }
    peakSeen = end;
  }
  std::array<Box, 3> meterHoldZones() const {
    const int x = meters.getX();
    const int y = meters.getBottom() - 22;
    return {Box{x - 4, y, 29, 22}, Box{x + 25, y, 40, 22},
            Box{x + 65, y, 29, 22}};
  }
  float rangeY(float amount) const {
    return spectrum.getY() + spectrum.getHeight() * .4f * unit(amount / 24.f);
  }

  void drawSpectrum(juce::Graphics &g) {
    g.setColour(well);
    g.fillRect(spectrum);
    juce::Graphics::ScopedSaveState clip(g);
    g.reduceClipRegion(spectrum.getSmallestIntegerContainer());
    const auto xs = frequencyX(spectrum, ui.read(highPass)),
               xe = frequencyX(spectrum, ui.read(lowPass));
    const bool removed = ui.read(listenDelta) > .5f,
               key = ui.read(listenKey) > .5f && !removed;
    if (!removed) {
      g.setColour(blue.withAlpha(.085f));
      g.fillRect(Plot(std::min(xs, xe), spectrum.getY(), std::abs(xs - xe),
                      spectrum.getHeight()));
    }
    for (const int f :
         {200, 300, 400, 500, 600, 700, 800, 900, 1000, 2000, 3000, 4000, 5000,
          6000, 7000, 8000, 9000, 10000, 20000}) {
      const float x = frequencyX(spectrum, float(f));
      const bool major = f == 200 || f == 500 || f == 1000 || f == 2000 ||
                         f == 5000 || f == 10000 || f == 20000;
      g.setColour(ink.withAlpha(major ? .12f : .045f));
      g.drawVerticalLine(juce::roundToInt(x), spectrum.getY(),
                         spectrum.getBottom());
      if (major) {
        const auto s =
            f >= 1000 ? juce::String(f / 1000) + "k" : juce::String(f);
        const int xb =
            std::clamp(juce::roundToInt(x), 0,
                       std::max(0, juce::roundToInt(spectrum.getRight()) - 29));
        caption(g, s, {xb, juce::roundToInt(spectrum.getBottom()) - 15, 29, 14},
                10.f, dim);
      }
    }
    for (int d = -12; d >= -60; d -= 12) {
      const float y = levelY(spectrum, float(d), 72.f);
      g.setColour(edge.withAlpha(.5f));
      g.drawHorizontalLine(juce::roundToInt(y), spectrum.getX(),
                           spectrum.getRight());
      caption(g, juce::String(d), {4, juce::roundToInt(y) - 13, 25, 12}, 9.f,
              dim);
    }
    juce::Path inputPath, outputPath, reduction;
    const float crossover = ui.read(highPass) * .25f;
    const float minGain = juce::Decibels::decibelsToGain(-gr);
    const bool split = ui.read(bandMode) > .5f;
    const int steps = std::max(2, juce::roundToInt(spectrum.getWidth() * .45f));
    float f = 200.f;
    const float factor = std::pow(100.f, 1.f / float(steps));
    for (int i = 0; i <= steps; ++i) {
      const float x =
          spectrum.getX() + spectrum.getWidth() * float(i) / float(steps);
      const float nextFrequency = f * factor;
      const float a = levelY(
          spectrum, levelDb(analyser.maximum(0, f, nextFrequency)), 72.f);
      const float b = levelY(
          spectrum, levelDb(analyser.maximum(1, f, nextFrequency)), 72.f);
      const float ratio = f / crossover, hi = 1.f - 1.f / (1.f + ratio * ratio);
      const float cut = split ? -levelDb(1.f + (minGain - 1.f) * hi) : gr;
      const auto y = rangeY(cut);
      if (i == 0) {
        inputPath.startNewSubPath(x, a);
        outputPath.startNewSubPath(x, b);
        reduction.startNewSubPath(x, y);
      } else {
        inputPath.lineTo(x, a);
        outputPath.lineTo(x, b);
        reduction.lineTo(x, y);
      }
      f = nextFrequency;
    }
    auto fill = [&](juce::Path p, float y, juce::Colour colour) {
      p.lineTo(spectrum.getRight(), y);
      p.lineTo(spectrum.getX(), y);
      p.closeSubPath();
      g.setColour(colour);
      g.fillPath(p);
    };
    fill(inputPath, spectrum.getBottom(),
         ink.withAlpha(removed || key ? .075f : .21f));
    g.setColour(ink.withAlpha(.55f));
    g.strokePath(inputPath, juce::PathStrokeType(1.f));
    g.setColour(removed ? red : blue);
    g.strokePath(outputPath, juce::PathStrokeType(1.6f));
    if (!key && !removed) {
      fill(reduction, spectrum.getY(), red.withAlpha(.22f));
      g.setColour(red);
      g.strokePath(reduction, juce::PathStrokeType(1.3f));
      const float dashes[]{5.f, 4.f};
      const auto y = rangeY(ui.read(range));
      g.drawDashedLine({spectrum.getX(), y, spectrum.getRight(), y}, dashes, 2,
                       1.f);
      caption(g, "Range " + juce::String(ui.read(range), 1) + " dB",
              {juce::roundToInt(spectrum.getRight()) - 120,
               juce::roundToInt(y) + 1, 112, 15},
              10.f, red, juce::Justification::centredRight);
    }
    if (!removed) {
      for (auto x : {xs, xe}) {
        g.setColour(blue.withAlpha(.80f));
        g.drawVerticalLine(juce::roundToInt(x), spectrum.getY(),
                           spectrum.getBottom());
        g.fillRoundedRectangle(x - 4.f, spectrum.getCentreY() - 11.f, 8.f, 22.f,
                               3.f);
      }
    }
  }

  void drawHistory(juce::Graphics &g) {
    g.setColour(well);
    g.fillRect(history);
    for (int div = 1; div < 4; ++div) {
      g.setColour(edge.withAlpha(.5f));
      g.drawVerticalLine(
          juce::roundToInt(history.getX() +
                           history.getWidth() * float(div) / 4.f),
          history.getY(), history.getBottom());
    }
    const auto end = ui.proc.published.load(std::memory_order_acquire),
               n = std::min(end, Processor::columns);
    juce::Path keyPath, atten;
    const auto xFor = [&](unsigned i) {
      return history.getX() + history.getWidth() *
                                  float(Processor::columns - n + i) /
                                  float(Processor::columns - 1);
    };
    for (unsigned i = 0; i < n; ++i) {
      const auto c = column(end - n + i);
      const float x = xFor(i), y = levelY(history, levelDb(c.key), 60.f);
      const float take = history.getY() + .8f * history.getHeight() *
                                              unit(-levelDb(c.gain) / 24.f);
      if (i == 0) {
        keyPath.startNewSubPath(x, y);
        atten.startNewSubPath(x, take);
      } else {
        keyPath.lineTo(x, y);
        atten.lineTo(x, take);
      }
    }
    if (n > 0) {
      auto fill = [&](juce::Path p, float y, juce::Colour col) {
        p.lineTo(history.getRight(), y);
        p.lineTo(xFor(0), y);
        p.closeSubPath();
        g.setColour(col);
        g.fillPath(p);
      };
      fill(keyPath, history.getBottom(), blue.withAlpha(.24f));
      g.setColour(blue);
      g.strokePath(keyPath, juce::PathStrokeType(1.2f));
      fill(atten, history.getY(), red.withAlpha(.27f));
      g.setColour(red);
      g.strokePath(atten, juce::PathStrokeType(1.1f));
    }
    const float t = ui.read(threshold), y = levelY(history, t, 60.f);
    g.setColour(amber);
    g.drawHorizontalLine(juce::roundToInt(y), history.getX(),
                         history.getRight());
    g.fillRoundedRectangle(
        history.getX() + 2.f,
        std::clamp(y - 4.f, history.getY(), history.getBottom() - 8.f), 12.f,
        8.f, 3.f);
    caption(
        g, "Threshold " + juce::String(t, 1) + " dB",
        {18,
         std::clamp(juce::roundToInt(y) - 16, juce::roundToInt(history.getY()),
                    juce::roundToInt(history.getBottom()) - 15),
         125, 15},
        10.f, amber, juce::Justification::centredLeft);
    caption(g, "4 s",
            history.toNearestInt().removeFromBottom(14).removeFromLeft(30), 9.f,
            dim);
    caption(g, "Now",
            history.toNearestInt().removeFromBottom(14).removeFromRight(35),
            9.f, dim);
  }
  void drawMeters(juce::Graphics &g) {
    auto area = meters;
    auto heads = area.removeFromTop(16);
    auto holds = area.removeFromBottom(22);
    area = area.reduced(0, 3);
    const int x = area.getX(), top = area.getY(), length = area.getHeight();
    caption(g, "IN", heads.withWidth(19), 10.f, dim);
    caption(g, "GR", heads.withX(x + 34).withWidth(22), 10.f, red);
    caption(g, "OUT", heads.withX(x + 70).withWidth(22), 10.f, dim);
    for (std::size_t i = 0; i < levels.size(); ++i) {
      const int left = x + ((i >= 2) ? 72 : 0) + int(i % 2) * 7;
      Box track{left, top, 6, length};
      g.setColour(well);
      g.fillRect(track);
      g.setColour(i >= 2 ? blue : ink);
      const float fraction = unit((levelDb(levels[i]) + 48.f) / 48.f);
      g.fillRect(
          track.removeFromBottom(juce::roundToInt(fraction * float(length))));
      const int peakY =
          top +
          juce::roundToInt(float(length) *
                           (1.f - unit((levelDb(peaks[i]) + 48.f) / 48.f)));
      g.drawHorizontalLine(peakY, float(left), float(left + 6));
    }
    for (int label : {0, 6, 12, 24, 36, 48}) {
      const auto y = top + length * label / 48;
      caption(g, juce::String(-label), {x + 16, y - 6, 18, 12}, 8.f, dim);
    }
    Box reduction{x + 39, top, 12, length};
    g.setColour(well);
    g.fillRect(reduction);
    g.setColour(red);
    g.fillRect(reduction.removeFromTop(
        juce::roundToInt(float(length) * unit(gr / 24.f))));
    for (int label : {0, 6, 12, 18, 24}) {
      const auto y = top + length * label / 24;
      caption(g, juce::String(label), {x + 54, y - 6, 15, 12}, 8.f, red);
    }
    g.drawHorizontalLine(
        top + juce::roundToInt(float(length) * ui.read(range) / 24.f),
        float(x + 35), float(x + 55));
    auto peakLabel = [&](std::size_t i) {
      const float v = levelDb(std::max(peaks[i], peaks[i + 1]));
      return v <= -99.f ? juce::String("-inf") : juce::String(v, 1);
    };
    caption(g, peakLabel(0), {x - 4, holds.getY(), 29, 20}, 9.f, dim);
    caption(g, peakLabel(2), {x + 65, holds.getY(), 29, 20}, 9.f, dim);
    const Box held{x + 27, holds.getY() + 2, 36, 17};
    g.setColour(panel);
    g.fillRoundedRectangle(held.toFloat(), 3.f);
    caption(g, juce::String(-grHold, 1), held, 10.f, red);
  }
  void paint(juce::Graphics &g) override {
    if (spectrum.isEmpty() || history.isEmpty())
      return;
    syncPeaks();
    drawSpectrum(g);
    drawHistory(g);
    drawMeters(g);
  }
  void mouseDown(const juce::MouseEvent &event) override {
    endDrag();
    const auto zones = meterHoldZones();
    if (adi::handlePeakReadoutClick(
            event,
            adi::peakReadoutZone(zones[0],
                                 [this] {
                                   peaks[0] = peaks[1] = 0.f;
                                   peakSeen = ui.proc.published.load(
                                       std::memory_order_acquire);
                                   repaint(meters);
                                 }),
            adi::peakReadoutZone(zones[1],
                                 [this] {
                                   grHold = 0.f;
                                   peakSeen = ui.proc.published.load(
                                       std::memory_order_acquire);
                                   repaint(meters);
                                 }),
            adi::peakReadoutZone(zones[2], [this] {
              peaks[2] = peaks[3] = 0.f;
              peakSeen = ui.proc.published.load(std::memory_order_acquire);
              repaint(meters);
            })))
      return;
    const auto p = event.position;
    if (history.contains(p) &&
        std::abs(p.y - levelY(history, ui.read(threshold), 60.f)) <= 10.f)
      drag = threshold;
    else if (spectrum.contains(p)) {
      const float dx1 = std::abs(p.x - frequencyX(spectrum, ui.read(highPass)));
      const float dx2 = std::abs(p.x - frequencyX(spectrum, ui.read(lowPass)));
      if (ui.read(listenDelta) < .5f && std::min(dx1, dx2) <= 9.f)
        drag = dx1 == dx2 ? (event.mods.isShiftDown() ? lowPass : highPass)
                          : (dx1 < dx2 ? highPass : lowPass);
      else if (ui.read(listenDelta) < .5f && ui.read(listenKey) < .5f &&
               std::abs(p.y - rangeY(ui.read(range))) <= 9.f)
        drag = range;
    }
    if (drag != controlCount) {
      auto *param = ui.proc.state.getParameter(ids[drag]);
      ui.proc.undo.beginNewTransaction(param->getName(64));
      param->beginChangeGesture();
    }
  }
  void mouseDrag(const juce::MouseEvent &event) override {
    if (drag == controlCount)
      return;
    const auto p = event.position;
    float value = 0.f;
    if (drag == threshold)
      value = -60.f * unit((p.y - history.getY()) / history.getHeight());
    else if (drag == range)
      value =
          24.f * unit((p.y - spectrum.getY()) / (.4f * spectrum.getHeight()));
    else
      value = cursorFrequency(spectrum, p.x);
    auto *param = ui.proc.state.getParameter(ids[drag]);
    const float normalized = param->convertTo0to1(value);
    if (normalized != param->getValue())
      param->setValueNotifyingHost(normalized);
    dirty = true;
    repaint();
  }
  void mouseUp(const juce::MouseEvent &) override { endDrag(); }
  void endDrag() {
    if (drag == controlCount)
      return;
    ui.proc.state.getParameter(ids[drag])->endChangeGesture();
    drag = controlCount;
  }

  Editor &ui;
  DisplaySpectrum analyser;
  Plot spectrum, history;
  Box meters;
  unsigned epoch = 0, equalColumns = 0, peakSeen = 0;
  Readout last{};
  std::array<float, 7> settings{};
  std::array<float, 4> levels{}, peaks{};
  float gr = 0.f, grHold = 0.f;
  Control drag = controlCount;
  bool dirty = true;
};

Editor::Editor(Processor &processor)
    : AudioProcessorEditor(processor), proc(processor),
      theme(std::make_unique<Theme>()), graph(std::make_unique<Graph>(*this)) {
  setLookAndFeel(theme.get());
  setOpaque(true);
  setWantsKeyboardFocus(true);
  for (int i = 0; i < controlCount; ++i) {
    auto &f = fields[static_cast<std::size_t>(i)];
    f = std::make_unique<Field>(*this, static_cast<Control>(i));
    addChildComponent(*f);
    f->addMouseListener(this, true);
  }
  for (auto *b : {&previous, &next, &save, &undoButton, &redoButton, &slotA,
                  &slotB, &copy, &options})
    addAndMakeVisible(*b);
  addAndMakeVisible(presets);
  addAndMakeVisible(*graph);
  presets.setName("De-esser preset");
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
    proc.state.copyState();
    proc.undo.undo();
    timerCallback();
  };
  redoButton.onClick = [this] {
    graph->endDrag();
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
      int(proc.state.state.getProperty("editorWidth", 1000)), 860, 1800);
  const auto initialHeight = std::clamp(
      int(proc.state.state.getProperty("editorHeight", 660)), 520, 1100);
  setResizable(true, true);
  setResizeLimits(860, 520, 1800, 1100);
  setSize(initialWidth, initialHeight);
  timerCallback();
  if (isShowing())
    startTimerHz(20);
}
Editor::~Editor() {
  stopTimer();
  graph->endDrag();
  proc.setDisplaySubscribed(false);
  proc.cancelMidiLearn();
  proc.saveEditedMidiMappings();
  for (auto &f : fields)
    f->removeMouseListener(this);
  setLookAndFeel(nullptr);
}
void Editor::visibilityChanged() {
  if (!isShowing()) {
    stopTimer();
    graph->endDrag();
    proc.setDisplaySubscribed(false);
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
        proc.state.copyState();
        proc.undo.undo();
        timerCallback();
      },
      [this] {
        graph->endDrag();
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
    if (i == midi || i == display || i == bypass)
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
  menu.addItem(1, "Show display", true, read(display) > .5f);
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
        if (result == 1)
          safe->write(display, safe->read(display) > .5f ? 0.f : 1.f);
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
  proc.selectComparisonSlot(target);
  updateSlots();
  timerCallback();
}
void Editor::refreshPresets(const juce::File &selected) {
  presetFiles =
      library().findChildFiles(juce::File::findFiles, false, "*.adids");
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
    proc.undo.beginNewTransaction("Default preset");
    for (auto *p : proc.getParameters())
      if (p->getValue() != p->getDefaultValue()) {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->getDefaultValue());
        p->endChangeGesture();
      }
  } else if (index >= 2 && index <= 1 + presetFiles.size()) {
    juce::MemoryBlock data;
    const auto file = presetFiles[index - 2];
    if (file.getSize() > 262144 || !file.loadFileAsData(data) ||
        !proc.restoreState(data.getData(), static_cast<int>(data.getSize()))) {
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
  chooser = std::make_unique<juce::FileChooser>(saving ? "Save de-esser preset"
                                                       : "Open de-esser preset",
                                                folder, "*.adids");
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
          file = file.withFileExtension("adids");
          safe->proc.getStateInformation(data);
          ok = file.replaceWithData(data.getData(), data.getSize());
        } else
          ok = file.getSize() <= 262144 && file.loadFileAsData(data) &&
               safe->proc.restoreState(data.getData(),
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

void Editor::resized() {
  proc.state.state.setProperty("editorWidth", getWidth(), nullptr);
  proc.state.state.setProperty("editorHeight", getHeight(), nullptr);
  for (auto &field : fields)
    field->setVisible(false);
  auto place = [this](Control id, Box b) {
    fields[id]->setBounds(b);
    fields[id]->setVisible(true);
  };
  auto area = getLocalBounds();
  auto header = area.removeFromTop(36).reduced(10, 6);
  place(bypass, header.removeFromLeft(58));
  titleBounds = header.removeFromLeft(75).reduced(4, 0);
  previous.setBounds(header.removeFromLeft(25));
  presets.setBounds(
      header.removeFromLeft(std::clamp(getWidth() / 6, 135, 190)));
  next.setBounds(header.removeFromLeft(25));
  header.removeFromLeft(8);
  save.setBounds(header.removeFromLeft(47));
  header.removeFromLeft(12);
  undoButton.setBounds(header.removeFromLeft(41));
  redoButton.setBounds(header.removeFromLeft(41));
  header.removeFromLeft(12);
  slotA.setBounds(header.removeFromLeft(31));
  slotB.setBounds(header.removeFromLeft(31));
  copy.setBounds(header.removeFromLeft(94).reduced(5, 0));
  options.setBounds(header.removeFromRight(72));
  footerBounds = area.removeFromBottom(22);
  controlsBounds = area.removeFromBottom(232).reduced(16, 0);
  area = area.reduced(16, 0).withTrimmedTop(12).withTrimmedBottom(8);
  graph->setBounds(area);
  const int gap = (controlsBounds.getWidth() - 798) / 3;
  auto controls = controlsBounds;
  const std::array<int, 4> widths{196, 210, 272, 120};
  for (std::size_t i = 0; i < sections.size(); ++i) {
    sections[i] = controls.removeFromLeft(widths[i]);
    controls.removeFromLeft(gap);
  }
  auto switches = sections[0].withTrimmedTop(8);
  for (auto id : {detection, bandMode, keySource}) {
    place(id, switches.removeFromTop(39));
    switches.removeFromTop(13);
  }
  switches.removeFromTop(14);
  auto listenBand = switches.removeFromTop(25);
  place(listenKey, listenBand.removeFromLeft(98));
  place(listenDelta, listenBand);
  fields[listenKey]->toggle.setButtonText("Side-chain");
  fields[listenDelta]->toggle.setButtonText("Removed");
  auto dynamics = sections[1].reduced(4, 0);
  place(threshold,
        dynamics.removeFromLeft(112).withSizeKeepingCentre(108, 145));
  place(range, dynamics.withSizeKeepingCentre(87, 119));
  auto detector = sections[2];
  detector.removeFromTop(18);
  auto knobs = detector.removeFromTop(110);
  for (auto id : {highPass, lowPass, ahead, link})
    place(id, knobs.removeFromLeft(68).reduced(1, 0));
  auto timing = detector.removeFromTop(25);
  place(aheadOn, timing.removeFromRight(138).reduced(12, 1));
  fields[aheadOn]->toggle.setButtonText("Lookahead on");
  detector.removeFromTop(6);
  auto row = detector.removeFromTop(40);
  place(quality, row.removeFromLeft(130));
  place(linkMode, row.removeFromRight(100));
  auto io = sections[3];
  io.removeFromTop(13);
  for (bool outgoing : {false, true}) {
    auto pair = io.removeFromTop(96);
    place(outgoing ? output : input, pair.removeFromLeft(66).reduced(1, 0));
    place(outgoing ? outputPan : inputPan, pair.withSizeKeepingCentre(51, 77));
    io.removeFromTop(8);
  }
  graph->setVisible(displayOn);
  repaint();
}

void Editor::paint(juce::Graphics &g) {
  g.fillAll(background);
  g.setColour(bar);
  g.fillRect(0, 0, getWidth(), 36);
  caption(g, "ADI-DS", titleBounds, 18.f, ink);
  g.setColour(edge);
  g.drawHorizontalLine(controlsBounds.getY(), float(controlsBounds.getX()),
                       float(controlsBounds.getRight()));
  for (std::size_t i = 1; i < sections.size(); ++i)
    g.drawVerticalLine((sections[i - 1].getRight() + sections[i].getX()) / 2,
                       float(controlsBounds.getY() + 14),
                       float(controlsBounds.getBottom() - 12));
  auto listenTitle = sections[0].withTrimmedTop(163).removeFromTop(15);
  caption(g, "Listen", listenTitle, 11.f, dim);
  if (!displayOn)
    caption(g, "Display off", graph->getBounds(), 14.f, dim);
  g.setColour(well);
  g.fillRect(footerBounds);
  caption(g, statusMessage.isEmpty() ? footerText : statusMessage,
          footerBounds.reduced(16, 0), 11.f, dim,
          juce::Justification::centredLeft);
}
void Editor::timerCallback() {
  for (auto id : {detection, bandMode, keySource, quality, linkMode})
    fields[id]->refresh();
  fields[ahead]->setEnabled(read(aheadOn) > .5f);
  fields[linkMode]->setEnabled(read(link) > .5f);
  updateSlots();
  undoButton.setEnabled(proc.undo.canUndo());
  redoButton.setEnabled(proc.undo.canRedo());
  const bool enabled = read(display) > .5f;
  if (enabled != displayOn) {
    displayOn = enabled;
    graph->endDrag();
    graph->dirty = true;
    graph->setVisible(enabled);
    repaint(graph->getBounds());
  }
  const bool watch = enabled && isShowing();
  proc.setDisplaySubscribed(watch);
  if (watch)
    graph->tick();
  if (!selectingMidiTarget && proc.pendingMidiLearn() < 0 &&
      statusMessage.startsWith("Move a MIDI controller")) {
    statusMessage.clear();
    repaint(footerBounds);
  }
  const auto fs = proc.getSampleRate();
  const auto info =
      juce::String(proc.getLatencySamples()) + " samples delay     " +
      (fs > 0 ? juce::String(fs / 1000., 1) + " kHz     " : "") +
      (proc.getMainBusNumOutputChannels() == 1 ? "Mono" : "Stereo") +
      "     Key: " + (read(keySource) > .5f ? "External" : "Internal");
  if (footerText != info) {
    footerText = info;
    repaint(footerBounds);
  }
}
} // namespace adids
