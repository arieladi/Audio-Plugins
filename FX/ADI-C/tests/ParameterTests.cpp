#include "../Source/Parameters.h"
#include "../Source/Processor.h"
#include "../Source/Vst3ParameterChange.h"
#include "../Source/Engines/TriggerKey.h"
#include "../Source/adi/mix/compressor/ControlMapping.hpp"
#include <cmath>
#include <clocale>
#include <algorithm>
#include <iostream>
#include <set>
#include <string>
#include <vector>

// The component tree is inspected without attaching a native peer or opening a
// window.
int main() {
  juce::ScopedJuceInitialiser_GUI init;
  adic::Processor proc;
  int failures = 0;
  auto require = [&](bool ok, const juce::String &label) {
    if (!ok) {
      std::cerr << "FAIL " << label.toStdString() << '\n';
      ++failures;
    }
  };
  {
    auto* mode = proc.state.getParameter(adic::ids[adic::autoRelease]);
    auto* duration = proc.state.getParameter(adic::ids[adic::release]);
    auto* styleControl = proc.state.getParameter(adic::ids[adic::style]);
    struct ChangeCounter final : juce::AudioProcessorListener {
      int labels = 0;
      void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
      void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override {
        if (details.parameterInfoChanged) ++labels;
      }
    } changed;
    proc.addListener(&changed);
    const float savedPosition = duration->getValue();
    duration->setValueNotifyingHost(.18f);
    auto checkRejectedEntry = [&] {
      for (const auto* entry : {"", "abc", "23 bananas", "--2", "+-2", "nan", "inf", "1e999 ms"})
        require(duration->getValueForText(entry) == duration->getValue(), "Invalid Release entry keeps its position");
    };
    checkRejectedEntry();
    require(duration->getCurrentValueAsText() == "47.66 ms" &&
            duration->getText(1.f, 50) == "2.500 sec", "Manual Release shows the physical duration");
    require(std::abs(duration->getValueForText("0.5") - duration->getValueForText("500 ms")) < 1.e-7f &&
            std::abs(duration->getValueForText("1.25 sec") - duration->getValueForText("1250")) < 1.e-7f &&
            std::abs(duration->getValueForText("18%") - .18f) < 1.e-7f, "Manual unit entry and percentage position");
    mode->setValueNotifyingHost(1.f);
    checkRejectedEntry();
    require(changed.labels == 1 && duration->getLabel() == "%" && duration->getValue() == .18f &&
            duration->getCurrentValueAsText() == "18.0%" &&
            std::abs(duration->getValueForText("18.5") - .185f) < 1.e-7f &&
            std::abs(duration->getValueForText("18.5 %") - .185f) < 1.e-7f &&
            duration->getValueForText("130%") == 1.f, "Auto Release switches units while retaining its position");
    juce::MemoryBlock state;
    proc.getStateInformation(state);
    adic::Processor reopened;
    require(reopened.restoreState(state.getData(), static_cast<int>(state.getSize())) &&
            reopened.state.getParameter(adic::ids[adic::release])->getCurrentValueAsText() == "18.0%",
            "A reopened project restores the Release mode and display");
    mode->setValueNotifyingHost(0.f);
    require(changed.labels == 2 && duration->getCurrentValueAsText() == "47.66 ms", "Host display refreshes in both directions");
    proc.removeListener(&changed);
    for (int index = 0; index < 14; ++index) {
      styleControl->setValueNotifyingHost(static_cast<float>(index) / 13.f);
      require(proc.isControlAvailable(adic::autoRelease),
              "Release mode remains available in every style");
    }
    styleControl->setValueNotifyingHost(0.f);
    duration->setValueNotifyingHost(savedPosition);
  }
  {
    const auto audio = [&](float physicalLink, bool mirrorGeneratedLink) {
      adic::Processor compressor;
      const auto set = [&](adic::Control id, float plain) {
        auto* parameter = compressor.state.getParameter(adic::ids[id]);
        parameter->setValueNotifyingHost(parameter->convertTo0to1(plain));
      };
      set(adic::link, physicalLink);
      set(adic::threshold, -24.f);
      set(adic::ratio, 8.f);
      set(adic::autoGain, 0.f);
      set(adic::maxAhead, 0.f);
      compressor.prepareToPlay(48000., 257);
      std::vector<float> rendered;
      juce::AudioBuffer<float> block(2, 257);
      for (int callback = 0; callback < 72; ++callback) {
        if (callback == 12 || callback == 40 || callback == 55) {
          const int source = callback == 12 ? 2 : callback == 40 ? 3 : 0;
          set(adic::keySource, static_cast<float>(source));
          if (mirrorGeneratedLink) set(adic::link, source ? 1.f : physicalLink);
        }
        for (int sample = 0; sample < block.getNumSamples(); ++sample) {
          const auto frame = callback * block.getNumSamples() + sample;
          block.setSample(0, sample, .13f * std::sin(.023f * frame));
          block.setSample(1, sample, .7f * std::cos(.055f * frame));
        }
        juce::MidiBuffer events;
        if (callback == 41) events.addEvent(juce::MidiMessage::noteOn(1, 63, .9f), 17);
        compressor.processBlock(block, events);
        for (int lane = 0; lane < 2; ++lane)
          rendered.insert(rendered.end(), block.getReadPointer(lane),
                          block.getReadPointer(lane) + block.getNumSamples());
        if (!mirrorGeneratedLink)
          require(compressor.state.getRawParameterValue(adic::ids[adic::link])->load() == physicalLink,
                  "A generated key preserves the stored physical link");
      }
      return rendered;
    };
    for (const auto physicalLink : {0.f, 2.f})
      require(audio(physicalLink, false) == audio(physicalLink, true),
              "Beat and note use one detector link and restore the physical link on return");
  }
  auto value = [&](adic::Control id) {
    return proc.state.getRawParameterValue(adic::ids[id])->load();
  };
  const auto* holdParameter = proc.state.getParameter(adic::ids[adic::hold]);
  for (int step = 0; step <= 100; ++step) {
    const float normalized = static_cast<float>(step) / 100.f;
    require(holdParameter->convertFrom0to1(normalized) ==
                adi::mix::compressor::holdMsFromNormalized(normalized).value(),
            "Hold automation and the processing core use the same physical duration");
  }
  {
    adic::MidiTrigger gate;
    gate.noteOff();
    require(gate.level() == 0.f, "Orphan note off stays silent");
    gate.noteOn(); gate.noteOn(); gate.noteOff();
    require(gate.level() == 1.f, "Overlapping note continues holding the key");
    gate.clear();
    require(gate.level() == 0.f, "Reset clears the key during a held note");
    adic::TriggerRouter router;
    router.select(3, 48000.f);
    router.select(1, 48000.f);
    std::array<float, 1600> clock{}, sumL{}, sumR{}, silence{};
    const float* l = silence.data();
    const float* r = silence.data();
    router.route(l, r, clock.data(), 1.f, sumL.data(), sumR.data(), 256);
    require(l[0] == 1.f && std::abs(l[240] - .75f) < 1.e-6f, "A note fades to an audio key over 20 ms");
    router.select(2, 48000.f);
    l = r = silence.data();
    router.route(l, r, clock.data(), 1.f, sumL.data(), sumR.data(), 1600);
    require(std::abs(l[224] - .5f) < 1.e-6f && l[704] == 0.f,
            "Selecting a third source preserves the outgoing note's original fade deadline");
    router.reset();
    router.select(3, 48000.f);
    router.select(1, 48000.f);
    std::array<float, 1600> external;
    external.fill(1.f);
    l = r = external.data();
    router.route(l, r, clock.data(), 0.f, sumL.data(), sumR.data(), 256);
    router.select(0, 48000.f);
    l = r = external.data();
    router.route(l, r, clock.data(), 0.f, sumL.data(), sumR.data(), 704);
    l = r = external.data();
    router.route(l, r, clock.data(), 0.f, sumL.data(), sumR.data(), 256);
    require(std::abs(l[80] - 256.f / 960.f) < 1.e-6f,
            "The audio key finishes its interrupted fade after the outgoing note reaches silence");
    router.reset();
    router.select(2, 48000.f, true);
    clock.fill(1.f);
    l = r = nullptr;
    router.route(l, r, clock.data(), 0.f, sumL.data(), sumR.data(), 256);
    require(l[0] != 0.f && l == r, "A single broadband clock excites both detector lanes");
    router.select(3, 48000.f, true);
    router.route(l, r, clock.data(), 0.f, sumL.data(), sumR.data(), 256);
    require(std::all_of(l, l + 256, [](float v) { return v == 0.f; }),
            "Changing from a sounding clock to a silent note closes the existing exciter at once");
    for (const int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000}) {
      adic::TempoTrigger pulse, partitioned;
      pulse.begin(rate, 120., 0., 2, 1.f, .5f);
      partitioned.begin(rate, 120., 0., 2, 1.f, .5f);
      std::vector<float> full(static_cast<std::size_t>(rate / 2 + 4));
      std::vector<float> split(full.size());
      pulse.render(full.data(), static_cast<int>(full.size()));
      for (std::size_t at = 0; at < split.size();) {
        const auto count = std::min(std::size_t(257), split.size() - at);
        partitioned.render(split.data() + at, static_cast<int>(count));
        at += count;
      }
      require(split == full, "Tempo key preserves phase across processing slices");
      require(full[0] == 1.f && full[rate / 4 - 2] == 1.f && full[rate / 4 + 2] == 0.f
              && full[rate / 2 + 2] == 1.f, "Tempo key follows note divisions in seconds");
      pulse.begin(rate, 120., 3.75, 2, 1.f, .5f);
      float afterSeek = 1.f;
      pulse.render(&afterSeek, 1);
      require(afterSeek == 0.f, "A host seek realigns the pulse");
    }
    for (int choice = 0; choice < 4; ++choice)
      require(proc.isChoiceAvailable(adic::keySource, choice), "Trigger source is selectable");
    require(!proc.isChoiceAvailable(adic::keySource, -1) && !proc.isChoiceAvailable(adic::keySource, 4),
            "Out-of-range trigger sources are rejected");
    auto *source = proc.state.getParameter(adic::ids[adic::keySource]);
    for (int choice : {0, 1, 2, 3, 0}) {
      source->setValueNotifyingHost(source->convertTo0to1(float(choice)));
      for (auto control : {adic::firstBand, adic::showKey, adic::listenKey, adic::autoThreshold, adic::lockThreshold})
        require(proc.isControlAvailable(control) == (choice < 2), "Audio key controls follow the selected source");
      for (auto control : {adic::sync, adic::length, adic::offset})
        require(proc.isControlAvailable(control) == (choice == 2), "Beat controls follow the host clock source");
      require(proc.isControlAvailable(adic::keyLevel), "Key gain remains available for every source");
    }
  }
  for (int index = 0; index < 14; ++index)
    require(proc.isChoiceAvailable(adic::style, index), "Declared style is selectable");
  require(!proc.isChoiceAvailable(adic::style, -1) && !proc.isChoiceAvailable(adic::style, 14),
          "Out-of-range styles are rejected");
  auto tap = [&](adic::Control id, float normalized, float expected,
                 float tolerance) {
    auto *parameter = proc.state.getParameter(adic::ids[id]);
    const float actual = parameter->convertFrom0to1(normalized);
    require(std::abs(actual - expected) <= tolerance,
            adic::ids[id] + " physical at " + juce::String(normalized, 4) +
                ": " + juce::String(actual, 7));
  };
  std::set<std::string> names;
  for (int i = 0; i < adic::controlCount; ++i) {
    auto *p = proc.state.getParameter(adic::ids[i]);
    require(p != nullptr && names.insert(adic::ids[i].toStdString()).second,
            "Unique parameter " + juce::String(i));
    if (!p)
      continue;
    const float previous = p->getValue();
    const float adjacent = std::nextafter(previous, previous < 1.f ? 1.f : 0.f);
    constexpr int bandStride = adic::bandControl(1, adic::BandField::used) - adic::firstBand;
    const bool isKeyFrequency = i >= adic::firstBand && i < adic::listenKey &&
        (i - adic::firstBand) % bandStride == static_cast<int>(adic::BandField::frequency);
    require(!adic::shouldApplyVst3Value(*p, previous), "Duplicate " + adic::ids[i]);
    const bool isEnvelopeTime = i == adic::attack || i == adic::release;
    require(adic::shouldApplyVst3Value(*p, adjacent) == (isKeyFrequency || isEnvelopeTime), "Adjacent " + adic::ids[i]);
    require(std::isfinite(p->getValue()) && p->getValue() >= 0.f &&
                p->getValue() <= 1.f,
            adic::ids[i] + " default");
    if (!dynamic_cast<juce::AudioParameterFloat *>(p) && !isEnvelopeTime)
      continue;
    for (int step = 0; step <= 128; ++step) {
      const float a = p->convertFrom0to1(float(step) / 128.f);
      const float b = p->convertFrom0to1(p->convertTo0to1(a));
      require(a == b, adic::ids[i] + " value round-trip " + juce::String(step));
    }
  }
  require(names.size() == 100, "100 independent parameter IDs");
  require(value(adic::style) == 0 && value(adic::threshold) == -16 &&
              value(adic::ratio) == 3.5f,
          "Default clean setup");
  require(value(adic::wet) == 1 && value(adic::dry) == 0 &&
              value(adic::autoGain) == 1,
          "Default levels");
  require(std::abs(value(adic::attack) - .725f) < .001f &&
              std::abs(value(adic::release) - 100.f) < .06f,
          "Default displayed times");
  tap(adic::ahead, .25f, 5.f, 0.f);
  tap(adic::ratio, .25f, 1.375f, .0002f);
  tap(adic::ratio, .95f, 24.4f, .002f);
  require(proc.isControlAvailable(adic::hold), "Qualified Hold is visible in the control strip");
  tap(adic::hold, .25f, 7.5f, .001f);
  tap(adic::release, .5f, 309.5f, .1f);
  tap(adic::attack, .5f, 31.25f, .01f);
  tap(adic::offset, .25f, .707107f, .00001f);
  tap(adic::wet, .05f, std::pow(10.f, -45.68f / 20.f), .000007f);
  tap(adic::wet, .2f, std::pow(10.f, -21.6f / 20.f), .000001f);
  for (int band = 0; band < 6; ++band) {
    require(value(adic::bandControl(band, adic::BandField::used)) ==
                float(band == 0),
            "Only first filter used");
    tap(adic::bandControl(band, adic::BandField::frequency), .5f, 547.723f,
        .002f);
    tap(adic::bandControl(band, adic::BandField::q), .5f, 1.f, .00001f);
  }
  const auto band = adic::bandControl(0, adic::BandField::frequency);
  require(std::abs(value(band) - 85.f) < .001f &&
              value(adic::bandControl(0, adic::BandField::shape)) == 2,
          "Factory 85 Hz low cut");
  auto *thresholdParameter =
      proc.state.getParameter(adic::ids[adic::threshold]);
  thresholdParameter->setValueNotifyingHost(.25f);
  proc.state.getParameter(adic::ids[band])->setValueNotifyingHost(.77f);
  const float before = value(band);
  juce::MemoryBlock state;
  proc.getStateInformation(state);
  adic::Processor recalled;
  require(
      recalled.restoreState(state.getData(), static_cast<int>(state.getSize())),
      "State accepted");
  require(
      recalled.state.getRawParameterValue(adic::ids[adic::threshold])->load() ==
              -45.f &&
          recalled.state.getRawParameterValue(adic::ids[band])->load() ==
              before,
      "Physical state restored exactly");
  auto *automatic = proc.state.getParameter(adic::ids[adic::autoThreshold]);
  auto *locked = proc.state.getParameter(adic::ids[adic::lockThreshold]);
  automatic->setValueNotifyingHost(1.f);
  locked->setValueNotifyingHost(1.f);
  require(proc.loadUserPreset(state.getData(), static_cast<int>(state.getSize())) &&
          automatic->getValue() == 1.f && locked->getValue() == 1.f,
          "Preset browsing retains locked automatic threshold");
  proc.loadDefaultPreset();
  require(automatic->getValue() == 1.f && locked->getValue() == 1.f,
          "Default preset retains locked automatic threshold");
  locked->setValueNotifyingHost(0.f);
  require(proc.loadUserPreset(state.getData(), static_cast<int>(state.getSize())) &&
          automatic->getValue() == 0.f && locked->getValue() == 0.f,
          "Unlocked preset loads its automatic threshold");
  automatic->setValueNotifyingHost(1.f);
  locked->setValueNotifyingHost(1.f);
  require(proc.restoreState(state.getData(), static_cast<int>(state.getSize())) &&
          automatic->getValue() == 0.f && locked->getValue() == 0.f,
          "Host session recall restores both values even if locked");

  {
    adic::Processor source, loaded;
    auto *sourceRelease = source.state.getParameter(adic::ids[adic::release]);
    auto *loadedRelease = loaded.state.getParameter(adic::ids[adic::release]);
    auto *sourceAttack = source.state.getParameter(adic::ids[adic::attack]);
    const float exactAttack = std::nextafter(.02f, 1.f);
    const float exactRelease = .02f;
    sourceAttack->setValueNotifyingHost(exactAttack);
    sourceRelease->setValueNotifyingHost(exactRelease);
    require(sourceRelease->getValue() == exactRelease && sourceAttack->getValue() == exactAttack,
            "Nonlinear time positions retain exact host writes");
    juce::MemoryBlock saved;
    source.getStateInformation(saved);
    require(loaded.restoreState(saved.getData(), static_cast<int>(saved.getSize())) &&
            loadedRelease->getValue() == exactRelease &&
            loaded.state.getParameter(adic::ids[adic::attack])->getValue() == exactAttack,
            "Nonlinear time positions survive project recall");
    auto xml = juce::AudioProcessor::getXmlFromBinary(saved.getData(), static_cast<int>(saved.getSize()));
    auto *entry = xml ? xml->getChildByAttribute("id", adic::ids[adic::release]) : nullptr;
    require(entry != nullptr, "Release parameter present in saved project");
    if (entry != nullptr) {
      const float savedMs = sourceRelease->convertFrom0to1(exactRelease);
      entry->setAttribute("value", double(std::nextafter(savedMs, 0.f)));
      juce::AudioProcessor::copyXmlToBinary(*xml, saved);
      require(loaded.restoreState(saved.getData(), static_cast<int>(saved.getSize())) &&
              loadedRelease->getValue() == exactRelease, "Time recall tolerates rounded milliseconds");
      entry->setAttribute("value", double(savedMs));
      loadedRelease->setValueNotifyingHost(.75f);
      entry->setAttribute("position", .5);
      juce::AudioProcessor::copyXmlToBinary(*xml, saved);
      require(!loaded.restoreState(saved.getData(), static_cast<int>(saved.getSize())) &&
               loadedRelease->getValue() == .75f, "Invalid time position leaves current state intact");
      entry->removeAttribute("position");
      juce::AudioProcessor::copyXmlToBinary(*xml, saved);
      require(loaded.restoreState(saved.getData(), static_cast<int>(saved.getSize())) &&
              loadedRelease->getValue() == loadedRelease->convertTo0to1(savedMs),
              "Older project recovers the original physical time value");
    }
  }
  auto editor =
      std::unique_ptr<juce::AudioProcessorEditor>{proc.createEditor()};
  require(editor != nullptr && editor->getPeer() == nullptr, "Headless editor");
  if (editor) {
    editor->setSize(825, 510);
    auto* chosen = proc.state.getParameter(adic::ids[adic::style]);
    auto* duration = proc.state.getParameter(adic::ids[adic::release]);
    auto* adaptive = proc.state.getParameter(adic::ids[adic::autoRelease]);
    const float priorStyle = chosen->getValue(), priorTime = duration->getValue(), priorAuto = adaptive->getValue();
    auto findField = [&](const juce::String& name) -> juce::Component* {
      for (auto* field : editor->getChildren())
        if (field->isVisible() && field->getName() == name) return field;
      return nullptr;
    };
    for (int index = 0; index < 14; ++index) {
      chosen->setValueNotifyingHost(static_cast<float>(index) / 13.f);
      editor->resized();
      require(findField("Auto release") != nullptr,
              "The release mode can be edited in every style");
    }
    for (int styleIndex : {2, 6}) {
      chosen->setValueNotifyingHost(static_cast<float>(styleIndex) / 13.f);
      duration->setValueNotifyingHost(.18f);
      adaptive->setValueNotifyingHost(0.f);
      editor->resized();
      auto* autoField = findField("Auto release");
      auto* timeField = findField("Release");
      juce::Button* toggle = nullptr;
      juce::Slider* dial = nullptr;
      if (autoField) for (auto* c : autoField->getChildren())
        if (auto* b = dynamic_cast<juce::Button*>(c)) toggle = b;
      if (timeField) for (auto* c : timeField->getChildren())
        if (auto* slider = dynamic_cast<juce::Slider*>(c)) dial = slider;
      require(toggle && dial, "The selected style exposes the Release button and dial");
      if (toggle && dial) {
        toggle->setToggleState(true, juce::sendNotificationSync);
        const float physical = duration->convertFrom0to1(.18f);
        require(adaptive->getValue() == 1.f && dial->getTextFromValue(physical) == "18.0%" &&
                std::abs(static_cast<float>(dial->getValueFromText("18.5%")) -
                         duration->convertFrom0to1(.185f)) < .001f,
                "The displayed Release button and dial share mode, entry, and formatting");
      }
    }
    chosen->setValueNotifyingHost(priorStyle);
    duration->setValueNotifyingHost(priorTime);
    adaptive->setValueNotifyingHost(priorAuto);
    editor->resized();

    for (int i = 0; i < editor->getNumChildComponents(); ++i) {
      auto *child = editor->getChildComponent(i);
      if (child->isVisible())
        require(editor->getLocalBounds().contains(child->getBounds()),
                child->getName() + " fits at minimum size");
    }
    require(
        !proc.watchMeters.load(),
        "Closed/unattached editor does not subscribe to compressor history");
  }
  editor.reset();
  require(!proc.watchMeters.load(), "Closed meter cost disabled");
  require(!recalled.playbackQualityLimited(), "Previous project uses requested quality");
  proc.setPlaybackQualityLimit(true);
  juce::MemoryBlock cappedState;
  proc.getStateInformation(cappedState);
  require(recalled.restoreState(cappedState.getData(), static_cast<int>(cappedState.getSize())) &&
          recalled.playbackQualityLimited(), "Playback policy restored");
  require(recalled.restoreState(state.getData(), static_cast<int>(state.getSize())) &&
          !recalled.playbackQualityLimited(), "Older project replaces previously limited policy");
  for (const int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000}) {
    adic::Processor metered;
    constexpr int block = 257;
    metered.setRateAndBufferSizeDetails(rate, block);
    metered.prepareToPlay(rate, block);
    metered.watchMeters.store(true);
    juce::AudioBuffer<float> audio(2, block);
    juce::MidiBuffer events;
    for (int first = 0; first < rate / 10; first += block) {
      const int count = std::min(block, rate / 10 - first);
      std::fill_n(audio.getWritePointer(0), count, .25f);
      std::fill_n(audio.getWritePointer(1), count, -.5f);
      juce::AudioBuffer<float> part(audio.getArrayOfWritePointers(), 2, count);
      metered.processBlock(part, events);
    }
    require(metered.published.load() == 12, "120 columns per second at " + juce::String(rate));
    for (unsigned index = 0; index < 12; ++index) {
      const auto& column = metered.history[index];
      require(column.inputL.load() == .25f && column.inputR.load() == .5f &&
              std::isfinite(column.outputL.load()) && std::isfinite(column.gainMin.load()),
              "Physical meter values at " + juce::String(rate));
    }
    metered.watchMeters.store(false);
    for (int i = 0; i <= rate / (120 * block) + 1; ++i)
      metered.processBlock(audio, events);
    require(metered.published.load() == 12, "Hidden compressor did not advance");
    metered.state.getParameter(adic::ids[adic::quality])->setValueNotifyingHost(1.f);
    const int fullLatency = metered.getLatencySamples();
    require(metered.effectiveQuality() == 5, "Manual full quality");
    metered.setPlaybackQualityLimit(true);
    const int expected = rate <= 48000 ? 5 : rate <= 96000 ? 4 : rate <= 192000 ? 3 : rate <= 384000 ? 2 : 1;
    require(metered.effectiveQuality() == expected &&
            metered.state.getRawParameterValue(adic::ids[adic::quality])->load() == 5.f, "Requested/effective quality");
    const auto response = [&](int selection, bool limit, bool offline) {
      metered.setPlaybackQualityLimit(limit);
      metered.setNonRealtime(offline);
      metered.state.getParameter(adic::ids[adic::quality])->setValueNotifyingHost(static_cast<float>(selection) / 5.f);
      // Apply any bank switch before resetting its filters and gain history.
      audio.clear();
      metered.processBlock(audio, events);
      metered.reset();
      for (int channel = 0; channel < 2; ++channel)
        for (int index = 0; index < block; ++index)
          audio.setSample(channel, index, static_cast<float>((index * (7 + channel * 6)) % 31 - 15) / 16.f);
      metered.processBlock(audio, events);
      return std::vector<float>(audio.getReadPointer(0), audio.getReadPointer(0) + block);
    };
    const auto limitedAudio = response(5, true, false);
    require(std::any_of(limitedAudio.begin(), limitedAudio.end(), [](float sample) { return std::abs(sample) > .01f; }),
            "Audible playback fixture");
    const int limitedLatency = metered.getLatencySamples();
    require(limitedAudio == response(expected, false, false) && metered.getLatencySamples() == limitedLatency,
            "Playback output and latency equal manual effective quality at " + juce::String(rate));
    const auto offlineAudio = response(5, true, true);
    require(offlineAudio == response(5, false, true) && metered.getLatencySamples() == fullLatency,
            "Offline requested quality and latency at " + juce::String(rate));
  }
  {
    adic::Processor seeded;
    juce::MemoryBlock snapshot;
    seeded.getStateInformation(snapshot);
    auto seedXml = juce::AudioProcessor::getXmlFromBinary(snapshot.getData(), static_cast<int>(snapshot.getSize()));
    require(seedXml != nullptr && seedXml->hasAttribute("modulationSeed"), "Instance seed is saved");
    if (seedXml != nullptr) {
      const auto restoreSeed = [&](const juce::XmlElement& doc) {
        juce::MemoryBlock bytes;
        juce::AudioProcessor::copyXmlToBinary(doc, bytes);
        return seeded.restoreState(bytes.getData(), static_cast<int>(bytes.getSize()));
      };
      const auto readSeed = [&]() {
        juce::MemoryBlock bytes;
        seeded.getStateInformation(bytes);
        return juce::AudioProcessor::getXmlFromBinary(bytes.getData(), static_cast<int>(bytes.getSize()))->getStringAttribute("modulationSeed");
      };
      seedXml->setAttribute("modulationSeed", "4294967295");
      require(restoreSeed(*seedXml) && readSeed() == "4294967295", "Full seed recalled");
      seedXml->setAttribute("modulationSeed", "4294967296");
      require(!restoreSeed(*seedXml) && readSeed() == "4294967295", "Invalid seed leaves earlier state intact");
      seedXml->removeAttribute("modulationSeed");
      require(restoreSeed(*seedXml) && readSeed() == "4294967295", "Previous state retains the instance seed");
    }
  }
  {
    // Suite basics: Ctrl/Cmd+Z undo/redo, Ctrl/Cmd+click knob reset, meter peak reset, A/B state persistence.
    auto findButton = [](juce::Component& root, const juce::String& label) -> juce::TextButton* {
      for (auto* child : root.getChildren())
        if (auto* b = dynamic_cast<juce::TextButton*>(child); b != nullptr && b->getButtonText() == label)
          return b;
      return nullptr;
    };
    auto findSlider = [](juce::Component& root, const juce::String& name) -> juce::Slider* {
      for (auto* child : root.getChildren()) {
        if (auto* s = dynamic_cast<juce::Slider*>(child); s != nullptr && s->getName() == name)
          return s;
        for (auto* nested : child->getChildren())
          if (auto* s = dynamic_cast<juce::Slider*>(nested); s != nullptr && s->getName() == name)
            return s;
      }
      return nullptr;
    };
    auto makeClick = [](juce::Component& target, juce::Point<float> pos, int mods) {
      const auto now = juce::Time::getCurrentTime();
      return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos,
          juce::ModifierKeys(mods | juce::ModifierKeys::leftButtonModifier), 1.f, 0.f, 0.f, 0.f, 0.f,
          &target, &target, now, pos, now, 1, false);
    };
    adic::Processor basics;
    basics.prepareToPlay(48000., 256);
    auto* thresh = basics.state.getParameter(adic::ids[adic::threshold]);
    const float defaultNorm = thresh->getDefaultValue();
    std::unique_ptr<juce::AudioProcessorEditor> ui(basics.createEditor());
    require(ui != nullptr && ui->getWantsKeyboardFocus(), "ADI-C editor wants keyboard focus");
    if (ui) {
      ui->setSize(1100, 680);
      auto* knob = findSlider(*ui, "Threshold");
      require(knob != nullptr, "ADI-C Threshold knob exists");
      if (knob) {
        basics.state.copyState();
        basics.undo.clearUndoHistory();
        basics.undo.beginNewTransaction("Edit threshold");
        thresh->beginChangeGesture();
        thresh->setValueNotifyingHost(thresh->convertTo0to1(-36.f));
        thresh->endChangeGesture();
        basics.state.copyState();
        require(ui->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0)) &&
                std::abs(thresh->getValue() - defaultNorm) < 1.e-5f,
                "ADI-C Ctrl/Cmd+Z undoes edit");
        require(ui->keyPressed(juce::KeyPress('Z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0)) &&
                std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 36.f) < .05f,
                "ADI-C Ctrl/Cmd+Shift+Z redoes edit");
        knob->mouseDown(makeClick(*knob, knob->getLocalBounds().getCentre().toFloat(),
                                  juce::ModifierKeys::commandModifier));
        require(std::abs(thresh->getValue() - defaultNorm) < 1.e-5f,
                "ADI-C Ctrl/Cmd+click resets knob to default");
      }
      // Meter peak click reset.
      juce::Component* graphComp = nullptr;
      for (auto* child : ui->getChildren())
        if (child->getName() == "Compression displays") graphComp = child;
      require(graphComp != nullptr, "ADI-C graph exists");
      if (graphComp) {
        basics.watchMeters.store(true);
        juce::AudioBuffer<float> tone(2, 256);
        juce::MidiBuffer events;
        for (int block = 0; block < 24; ++block) {
          for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 256; ++i)
              tone.setSample(ch, i, .5f * std::sin(float(block * 256 + i) * .15f));
          basics.processBlock(tone, events);
        }
        const auto beforeImg = graphComp->createComponentSnapshot(graphComp->getLocalBounds());
        const auto gb = graphComp->getLocalBounds();
        const float meterW = float(gb.getWidth()) * .16f;
        const juce::Rectangle<int> metersRect(gb.getRight() - int(meterW), gb.getY(), int(meterW), gb.getHeight());
        const juce::Point<float> outPeakPos(float(metersRect.getX() + metersRect.getWidth() / 3),
                                            float(metersRect.getBottom() - 12));
        graphComp->mouseDown(makeClick(*graphComp, outPeakPos, 0));
        const auto afterImg = graphComp->createComponentSnapshot(graphComp->getLocalBounds());
        int diffPixels = 0;
        for (int y = metersRect.getBottom() - 24; y < metersRect.getBottom(); ++y)
          for (int x = metersRect.getX(); x < metersRect.getRight(); ++x)
            if (beforeImg.getPixelAt(x, y) != afterImg.getPixelAt(x, y)) ++diffPixels;
        require(diffPixels >= 8, "ADI-C clicking meter peak readout resets held peak");
        basics.watchMeters.store(false);
      }
      // A/B slots survive editor close/reopen and getStateInformation/restoreState.
      auto* btnA = findButton(*ui, "A");
      auto* btnB = findButton(*ui, "B");
      require(btnA != nullptr && btnB != nullptr, "ADI-C A/B buttons exist");
      if (btnA && btnB) {
        thresh->setValueNotifyingHost(thresh->convertTo0to1(-30.f));
        btnB->onClick();
        require(std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 16.f) < .05f,
                "ADI-C switching to B loads slot B");
        thresh->setValueNotifyingHost(thresh->convertTo0to1(-42.f));
        ui.reset();
        ui.reset(basics.createEditor());
        btnA = findButton(*ui, "A");
        btnB = findButton(*ui, "B");
        require(btnB != nullptr && btnB->getToggleState(), "ADI-C active slot B survives editor reopen");
        btnA->onClick();
        require(std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 30.f) < .05f,
                "ADI-C slot A survives editor close/reopen");
        btnB->onClick();
        juce::MemoryBlock savedAb;
        basics.getStateInformation(savedAb);
        adic::Processor restoredAb;
        require(restoredAb.restoreState(savedAb.getData(), static_cast<int>(savedAb.getSize())),
                "ADI-C state with A/B slots restores");
        std::unique_ptr<juce::AudioProcessorEditor> ui2(restoredAb.createEditor());
        auto* btnA2 = findButton(*ui2, "A");
        auto* btnB2 = findButton(*ui2, "B");
        require(btnB2 != nullptr && btnB2->getToggleState() &&
                std::abs(restoredAb.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 42.f) < .05f,
                "ADI-C restored state preserves active slot B");
        btnA2->onClick();
        require(std::abs(restoredAb.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 30.f) < .05f,
                "ADI-C restored state preserves inactive slot A");
        // Legacy state without Comparison still loads, and malformed Comparison is rejected transactionally.
        auto xml = juce::AudioProcessor::getXmlFromBinary(savedAb.getData(), static_cast<int>(savedAb.getSize()));
        require(xml != nullptr && xml->getChildByName("Comparison") != nullptr, "ADI-C saves Comparison element");
        if (xml) {
          if (auto* cmp = xml->getChildByName("Comparison")) {
            cmp->setAttribute("active", "9");
            juce::MemoryBlock bad;
            juce::AudioProcessor::copyXmlToBinary(*xml, bad);
            require(!restoredAb.restoreState(bad.getData(), static_cast<int>(bad.getSize())) &&
                    std::abs(restoredAb.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 30.f) < .05f,
                    "ADI-C malformed Comparison rejected transactionally");
            xml->removeChildElement(cmp, true);
            juce::MemoryBlock legacy;
            juce::AudioProcessor::copyXmlToBinary(*xml, legacy);
            require(restoredAb.restoreState(legacy.getData(), static_cast<int>(legacy.getSize())),
                    "ADI-C legacy state without Comparison restores");
          }
        }
        // Saved state with dot-decimal Comparison values must restore under comma-decimal LC_NUMERIC.
        {
          const std::string savedLocale = []() {
            const char* current = std::setlocale(LC_NUMERIC, nullptr);
            return current ? std::string(current) : std::string("C");
          }();
          bool commaActive = false;
          for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8", "fr_FR.utf8", "German_Germany.1252", "de-DE"}) {
            if (std::setlocale(LC_NUMERIC, name) != nullptr) {
              const auto* conv = std::localeconv();
              if (conv != nullptr && conv->decimal_point != nullptr && conv->decimal_point[0] == ',') {
                commaActive = true;
                break;
              }
            }
          }
          if (commaActive) {
            adic::Processor commaProc;
            require(commaProc.restoreState(savedAb.getData(), static_cast<int>(savedAb.getSize())),
                    "ADI-C restores saved Comparison state under comma-decimal LC_NUMERIC");
            require(commaProc.activeComparisonSlot() == 1 &&
                    std::abs(commaProc.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 42.f) < .05f,
                    "ADI-C comma-decimal restore keeps active slot B");
            commaProc.selectComparisonSlot(0);
            require(std::abs(commaProc.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 30.f) < .05f,
                    "ADI-C comma-decimal restore keeps inactive slot A");
          }
          std::setlocale(LC_NUMERIC, savedLocale.c_str());
        }
        // Undo/Redo after A/B switch must restore active slot and never destroy Slot B.
        {
          basics.selectComparisonSlot(0);
          basics.selectComparisonSlot(1);
          require(basics.activeComparisonSlot() == 1 &&
                  std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 42.f) < .05f,
                  "ADI-C switched A->B before Undo");
          require(basics.undo.undo(), "ADI-C undoes A/B switch");
          require(basics.activeComparisonSlot() == 0 &&
                  std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 30.f) < .05f,
                  "ADI-C Undo after A->B restores active slot A and its value");
          basics.selectComparisonSlot(1);
          require(basics.activeComparisonSlot() == 1 &&
                  std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 42.f) < .05f,
                  "ADI-C Slot B survives Undo after A->B");
          require(basics.undo.undo() && basics.activeComparisonSlot() == 0 &&
                  basics.undo.redo() && basics.activeComparisonSlot() == 1 &&
                  std::abs(basics.state.getRawParameterValue(adic::ids[adic::threshold])->load() + 42.f) < .05f,
                  "ADI-C Redo restores active slot B and its value");
        }
      }
    }
  }
  std::cout << failures << " failures\n";
  return failures ? 1 : 0;
}
