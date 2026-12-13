#include "../Source/DisplaySpectrum.h"
#include "adi/mix/deesser/ControlMapping.hpp"
#include <array>
#include <clocale>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace adids;

void require(bool ok, const char *condition) {
  if (!ok)
    throw std::runtime_error(condition);
}
void write(Processor &p, Control id, float physical) {
  auto *param = p.state.getParameter(ids[id]);
  param->setValueNotifyingHost(param->convertTo0to1(physical));
}
void checkRate(double rate) {
  Processor p;
  using adi::mix::deesser::frequencyFromNormalized;
  require(p.state.getRawParameterValue(ids[highPass])->load() == *frequencyFromNormalized(.544068038463593f) &&
              p.state.getRawParameterValue(ids[lowPass])->load() == *frequencyFromNormalized(.845098316669464f),
          "Fresh key cutoff coordinates lost precision");
  write(p, range, 0.f);
  write(p, aheadOn, 0.f);
  write(p, bandMode, 0.f);
  p.setRateAndBufferSizeDetails(rate, 256);
  p.prepareToPlay(rate, 256);
  DisplaySpectrum spec;
  spec.prepare(rate);
  const int bin = juce::roundToInt(7500. * spec.size / rate);
  const float frequency =
      static_cast<float>(double(bin) * rate / double(spec.size));
  int at = 0;
  auto process = [&](int frames, float amplitude, float right) {
    juce::MidiBuffer events;
    for (int left = frames; left > 0;) {
      const int n = std::min(256, left);
      juce::AudioBuffer<float> block(2, n);
      for (int i = 0; i < n; ++i, ++at) {
        const float x =
            amplitude *
            static_cast<float>(std::sin(juce::MathConstants<double>::twoPi *
                                        bin * at / spec.size));
        block.setSample(0, i, x);
        block.setSample(1, i, right * x);
      }
      p.processBlock(block, events);
      left -= n;
    }
  };
  auto noData = [&] { return p.takeLatestSpectrum() == nullptr; };
  process(spec.size, .4f, -1.f);
  require(noData() && p.published.load() == 0,
          "A closed editor published display data");
  p.setDisplaySubscribed(true);
  process(spec.size, .4f, -1.f);
  require(spec.update(p), "Visible antiphase stereo produced no display data");
  const auto peak = spec.maximum(0, frequency, frequency);
  const auto out = spec.maximum(1, frequency, frequency);
  require(std::abs(peak - .4f) < .0001f,
          "Stereo FFT cancelled or mis-scaled opposite polarity channels");
  require(std::abs(out - .4f) < .0002f,
          "Stereo FFT failed post-process calibration");
  require(p.published.load() > 0 && noData(),
          "Failed to publish history or consume spectrum");
  process(spec.size, .4f, 0.f);
  require(spec.update(p), "Visible single channel produced no display data");
  require(std::abs(spec.maximum(0, frequency, frequency) -
                   .4f / std::sqrt(2.f)) < .0001f,
          "Single-channel FFT power incorrect");
  // No GUI calls for seventeen windows. The final window, not the original
  // fill of a capture queue, must supply the next spectrum.
  for (int i = 0; i < 16; ++i)
    process(spec.size, .19f, -1.f);
  process(spec.size, .61f, 1.f);
  require(spec.update(p) &&
              std::abs(spec.maximum(0, frequency, frequency) - .61f) < .0001f,
          "A late GUI tick read an old spectrum");
  require(!spec.update(p), "Paused processing repeated FFT work");
  process(spec.size, 0.f, 0.f);
  require(spec.update(p) && spec.maximum(0, frequency, frequency) == 0.f,
          "Silent spectrum did not clear");
  process(spec.size, 0.f, 0.f);
  require(!spec.update(p), "Silent spectrum requested another redraw");
  // Queue a complete tone and half a window before closing. Neither may
  // leak into the first spectrum after the window is reopened.
  process(spec.size + spec.size / 2, .9f, -1.f);
  p.setDisplaySubscribed(false);
  p.setDisplaySubscribed(true);
  require(noData(),
          "Reopen exposed a completed window from the previous editor");
  process(spec.size / 2, .21f, 1.f);
  require(noData(), "Reopen completed an old partial window");
  process(spec.size / 2, .21f, 1.f);
  require(spec.update(p) &&
              std::abs(spec.maximum(0, frequency, frequency) - .21f) < .0001f,
          "Reopened spectrum retained old samples");
  const auto previous = p.published.load();
  write(p, display, 0.f);
  process(spec.size, .4f, 1.f);
  require(noData() && p.published.load() == previous,
          "Show Display off continued producing UI data");
  write(p, display, 1.f);
  p.setDisplaySubscribed(false);
  process(spec.size, .4f, 1.f);
  require(noData() && p.published.load() == previous,
          "After editor close, UI data still accumulated");
  // Put a distinct impulse at the centre of each 1/120 s interval.
  p.reset();
  p.setDisplaySubscribed(true);
  const auto firstColumn = p.published.load();
  const int sampleRate = juce::roundToInt(rate);
  const int totalFrames = sampleRate / 10;
  juce::MidiBuffer meterEvents;
  int nextPeak = 0;
  for (int start = 0; start < totalFrames;) {
    const int length = std::min(103, totalFrames - start);
    juce::AudioBuffer<float> block(2, length);
    block.clear();
    while (nextPeak < 12) {
      const int sample = (2 * nextPeak + 1) * sampleRate / 240;
      if (sample >= start + length) break;
      block.setSample(0, sample - start, static_cast<float>(nextPeak + 1) / 32.f);
      ++nextPeak;
    }
    p.processBlock(block, meterEvents);
    start += length;
  }
  require(p.published.load() - firstColumn == 12,
          "A tenth of a second must publish twelve meter columns");
  for (unsigned i = 0; i < 12; ++i) {
    const auto& column = p.history[(firstColumn + i) % Processor::columns];
    require(column.inputL.load() == static_cast<float>(i + 1) / 32.f,
            "A fractional meter interval lost or misplaced its input peak");
  }
  std::cout << rate << " Hz: fft " << spec.size << ", opposite-polarity "
            << peak << ", output " << out << ", inactive publication zero\n";
}
void checkSuiteBasics() {
  auto findButton = [](juce::Component &root, const juce::String &label) -> juce::TextButton * {
    for (auto *child : root.getChildren())
      if (auto *b = dynamic_cast<juce::TextButton *>(child); b != nullptr && b->getButtonText() == label)
        return b;
    return nullptr;
  };
  auto findSlider = [](juce::Component &root, const juce::String &name) -> juce::Slider * {
    for (auto *child : root.getChildren()) {
      if (auto *s = dynamic_cast<juce::Slider *>(child); s != nullptr && s->getName() == name)
        return s;
      for (auto *nested : child->getChildren())
        if (auto *s = dynamic_cast<juce::Slider *>(nested); s != nullptr && s->getName() == name)
          return s;
    }
    return nullptr;
  };
  auto makeClick = [](juce::Component &target, juce::Point<float> pos, int mods) {
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos,
        juce::ModifierKeys(mods | juce::ModifierKeys::leftButtonModifier), 1.f, 0.f, 0.f, 0.f, 0.f,
        &target, &target, now, pos, now, 1, false);
  };
  Processor p;
  p.prepareToPlay(48000., 256);
  auto *rangeParam = p.state.getParameter(ids[range]);
  const float defaultRange = rangeParam->getDefaultValue();
  std::unique_ptr<juce::AudioProcessorEditor> ui(p.createEditor());
  require(ui != nullptr && ui->getWantsKeyboardFocus(), "ADI-DS editor wants keyboard focus");
  ui->setSize(1000, 660);
  auto *knob = findSlider(*ui, "Range");
  require(knob != nullptr, "ADI-DS Range knob exists");
  p.state.copyState();
  p.undo.clearUndoHistory();
  p.undo.beginNewTransaction("Edit range");
  rangeParam->beginChangeGesture();
  rangeParam->setValueNotifyingHost(rangeParam->convertTo0to1(18.f));
  rangeParam->endChangeGesture();
  p.state.copyState();
  require(ui->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0)) &&
          std::abs(rangeParam->getValue() - defaultRange) < 1.e-5f,
          "ADI-DS Ctrl/Cmd+Z undoes edit");
  require(ui->keyPressed(juce::KeyPress('Z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0)) &&
          std::abs(p.state.getRawParameterValue(ids[range])->load() - 18.f) < .05f,
          "ADI-DS Ctrl/Cmd+Shift+Z redoes edit");
  knob->mouseDown(makeClick(*knob, knob->getLocalBounds().getCentre().toFloat(),
                            juce::ModifierKeys::commandModifier));
  require(std::abs(rangeParam->getValue() - defaultRange) < 1.e-5f,
          "ADI-DS Ctrl/Cmd+click resets knob to default");

  // Meter peak click reset.
  juce::Component *graphComp = nullptr;
  for (auto *child : ui->getChildren())
    if (child->getName() == "Spectrum, de-essing history and meters")
      graphComp = child;
  require(graphComp != nullptr, "ADI-DS graph exists");
  p.setDisplaySubscribed(true);
  juce::AudioBuffer<float> tone(2, 256);
  juce::MidiBuffer events;
  for (int block = 0; block < 24; ++block) {
    for (int ch = 0; ch < 2; ++ch)
      for (int i = 0; i < 256; ++i)
        tone.setSample(ch, i, .5f * std::sin(float(block * 256 + i) * .25f));
    p.processBlock(tone, events);
  }
  const auto beforeImg = graphComp->createComponentSnapshot(graphComp->getLocalBounds());
  const auto metersRect = graphComp->getLocalBounds().removeFromRight(92);
  const juce::Point<float> outPeakPos(float(metersRect.getX() + 78), float(metersRect.getBottom() - 11));
  graphComp->mouseDown(makeClick(*graphComp, outPeakPos, 0));
  const auto afterImg = graphComp->createComponentSnapshot(graphComp->getLocalBounds());
  int diffPixels = 0;
  for (int y = metersRect.getBottom() - 24; y < metersRect.getBottom(); ++y)
    for (int x = metersRect.getX() + 60; x < metersRect.getRight(); ++x)
      if (beforeImg.getPixelAt(x, y) != afterImg.getPixelAt(x, y)) ++diffPixels;
  require(diffPixels >= 8, "ADI-DS clicking meter peak readout resets held peak");
  p.setDisplaySubscribed(false);

  // A/B slots survive editor close/reopen and getStateInformation/restoreState.
  auto *btnA = findButton(*ui, "A");
  auto *btnB = findButton(*ui, "B");
  require(btnA != nullptr && btnB != nullptr, "ADI-DS A/B buttons exist");
  rangeParam->setValueNotifyingHost(rangeParam->convertTo0to1(12.f));
  btnB->onClick();
  require(std::abs(p.state.getRawParameterValue(ids[range])->load() - 6.f) < .05f,
          "ADI-DS switching to B loads slot B");
  rangeParam->setValueNotifyingHost(rangeParam->convertTo0to1(20.f));
  ui.reset();
  ui.reset(p.createEditor());
  btnA = findButton(*ui, "A");
  btnB = findButton(*ui, "B");
  require(btnB != nullptr && btnB->getToggleState(), "ADI-DS active slot B survives editor reopen");
  btnA->onClick();
  require(std::abs(p.state.getRawParameterValue(ids[range])->load() - 12.f) < .05f,
          "ADI-DS slot A survives editor close/reopen");
  btnB->onClick();
  juce::MemoryBlock savedAb;
  p.getStateInformation(savedAb);
  Processor restored;
  require(restored.restoreState(savedAb.getData(), static_cast<int>(savedAb.getSize())),
          "ADI-DS state with A/B slots restores");
  std::unique_ptr<juce::AudioProcessorEditor> ui2(restored.createEditor());
  auto *btnA2 = findButton(*ui2, "A");
  auto *btnB2 = findButton(*ui2, "B");
  require(btnB2 != nullptr && btnB2->getToggleState() &&
          std::abs(restored.state.getRawParameterValue(ids[range])->load() - 20.f) < .05f,
          "ADI-DS restored state preserves active slot B");
  btnA2->onClick();
  require(std::abs(restored.state.getRawParameterValue(ids[range])->load() - 12.f) < .05f,
          "ADI-DS restored state preserves inactive slot A");
  auto xml = juce::AudioProcessor::getXmlFromBinary(savedAb.getData(), static_cast<int>(savedAb.getSize()));
  require(xml != nullptr && xml->getChildByName("Comparison") != nullptr, "ADI-DS saves Comparison element");
  auto *cmp = xml->getChildByName("Comparison");
  cmp->setAttribute("active", "invalid");
  juce::MemoryBlock bad;
  juce::AudioProcessor::copyXmlToBinary(*xml, bad);
  require(!restored.restoreState(bad.getData(), static_cast<int>(bad.getSize())) &&
          std::abs(restored.state.getRawParameterValue(ids[range])->load() - 12.f) < .05f,
          "ADI-DS malformed Comparison rejected transactionally");
  xml->removeChildElement(cmp, true);
  juce::MemoryBlock legacy;
  juce::AudioProcessor::copyXmlToBinary(*xml, legacy);
  require(restored.restoreState(legacy.getData(), static_cast<int>(legacy.getSize())),
          "ADI-DS legacy state without Comparison restores");

  // Saved state with dot-decimal Comparison values must restore under comma-decimal LC_NUMERIC.
  {
    const char *current = std::setlocale(LC_NUMERIC, nullptr);
    const std::string savedLocale = current ? std::string(current) : std::string("C");
    bool commaActive = false;
    for (const char *name : {"de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8", "fr_FR.utf8", "German_Germany.1252", "de-DE"}) {
      if (std::setlocale(LC_NUMERIC, name) != nullptr) {
        const auto *conv = std::localeconv();
        if (conv != nullptr && conv->decimal_point != nullptr && conv->decimal_point[0] == ',') {
          commaActive = true;
          break;
        }
      }
    }
    if (commaActive) {
      Processor commaProc;
      require(commaProc.restoreState(savedAb.getData(), static_cast<int>(savedAb.getSize())),
              "ADI-DS restores saved Comparison state under comma-decimal LC_NUMERIC");
      require(commaProc.activeComparisonSlot() == 1 &&
              std::abs(commaProc.state.getRawParameterValue(ids[range])->load() - 20.f) < .05f,
              "ADI-DS comma-decimal restore keeps active slot B");
      commaProc.selectComparisonSlot(0);
      require(std::abs(commaProc.state.getRawParameterValue(ids[range])->load() - 12.f) < .05f,
              "ADI-DS comma-decimal restore keeps inactive slot A");
    }
    std::setlocale(LC_NUMERIC, savedLocale.c_str());
  }
  // Undo/Redo after A/B switch must restore active slot and never destroy Slot B.
  {
    p.selectComparisonSlot(0);
    p.selectComparisonSlot(1);
    require(p.activeComparisonSlot() == 1 &&
            std::abs(p.state.getRawParameterValue(ids[range])->load() - 20.f) < .05f,
            "ADI-DS switched A->B before Undo");
    require(p.undo.undo(), "ADI-DS undoes A/B switch");
    require(p.activeComparisonSlot() == 0 &&
            std::abs(p.state.getRawParameterValue(ids[range])->load() - 12.f) < .05f,
            "ADI-DS Undo after A->B restores active slot A and its value");
    p.selectComparisonSlot(1);
    require(p.activeComparisonSlot() == 1 &&
            std::abs(p.state.getRawParameterValue(ids[range])->load() - 20.f) < .05f,
            "ADI-DS Slot B survives Undo after A->B");
    require(p.undo.undo() && p.activeComparisonSlot() == 0 &&
            p.undo.redo() && p.activeComparisonSlot() == 1 &&
            std::abs(p.state.getRawParameterValue(ids[range])->load() - 20.f) < .05f,
            "ADI-DS Redo restores active slot B and its value");
  }
}
} // namespace
int main() {
  try {
    const juce::ScopedJuceInitialiser_GUI juceEnvironment;
    for (double rate : {44100., 48000., 88200., 96000., 176400., 192000.,
                        352800., 384000., 705600., 768000.})
      checkRate(rate);
    checkSuiteBasics();
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
