#include "Processor.h"
#include "../../../Shared/DecimalFloat.h"
#include "Editor.h"
#include <algorithm>
#include <charconv>
#include <cmath>
namespace adids {
namespace dsp = adi::mix::deesser;
Processor::Processor()
    : MidiMappedProcessor(
          BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true)
              .withInput("External Key", juce::AudioChannelSet::stereo(),
                         false)),
      state(*this, &undo, "ADIDS", parameterLayout()) {
  for (std::size_t i = 0; i < raw.size(); ++i)
    raw[i] = state.getRawParameterValue(ids[i]);
  (void)revertMidiMappings();
  comparison.initialize(*this);
}
dsp::Options Processor::options(bool hostBypass) const noexcept {
  auto get = [&](Control c) { return raw[c]->load(std::memory_order_relaxed); };
  dsp::Options o;
  auto &s = o.settings;
  s.mode = get(detection) > .5f ? dsp::Mode::Allround : dsp::Mode::SingleVocal;
  s.band = get(bandMode) > .5f ? dsp::Band::Split : dsp::Band::Wide;
  s.monitor = get(listenDelta) > .5f ? dsp::Monitor::Removed
             : get(listenKey) > .5f ? dsp::Monitor::Sidechain
                                    : dsp::Monitor::Normal;
  s.keySource = get(keySource) > .5f ? dsp::KeySource::External
                                     : dsp::KeySource::Internal;
  s.linkMode = get(linkMode) > .5f ? dsp::LinkMode::Side : dsp::LinkMode::Mid;
  s.quality = static_cast<dsp::Quality>(static_cast<int>(get(quality)));
  s.thresholdDb = get(threshold);
  s.rangeDb = get(range);
  s.stereoLink = get(link);
  s.highPassHz = get(highPass);
  s.lowPassHz = get(lowPass);
  s.lookaheadMs = get(ahead);
  s.inputGain = get(input);
  s.outputGain = get(output);
  s.inputPan = get(inputPan);
  s.outputPan = get(outputPan);
  o.lookaheadEnabled = get(aheadOn) > .5f;
  o.bypass = hostBypass || get(bypass) > .5f;
  return o;
}
bool Processor::isBusesLayoutSupported(const BusesLayout &buses) const {
  auto main = buses.getMainInputChannelSet();
  if (main != buses.getMainOutputChannelSet() ||
      (main != juce::AudioChannelSet::mono() &&
       main != juce::AudioChannelSet::stereo()))
    return false;
  if (buses.inputBuses.size() < 2)
    return true;
  auto key = buses.getChannelSet(true, 1);
  return key.isDisabled() || key == juce::AudioChannelSet::mono() ||
         key == juce::AudioChannelSet::stereo();
}
void Processor::prepareToPlay(double sampleRate, int maxFrames) {
  capacity = std::max(1, maxFrames);
  auto next = std::make_unique<dsp::Processor>();
  if (next->prepare({sampleRate, capacity, 2}, options(false)) !=
      dsp::Status::Ok) {
    engine.reset();
    setLatencySamples(0);
    return;
  }
  tap.setSize(4, capacity);
  spectrumMailbox.prepare(sampleRate);
  mono.resize(static_cast<std::size_t>(capacity));
  elapsed = 0;
  peaks = {};
  meterClock.prepare(sampleRate);
  setLatencySamples(next->latencySamples());
  engine = std::move(next);
}
void Processor::reset() {
  if (engine)
    engine->reset();
  meterClock.reset();
  elapsed = 0;
  peaks = {};
}
void Processor::releaseResources() { engine.reset(); }
void Processor::setDisplaySubscribed(bool active) noexcept {
  // The message thread is the sole subscription writer. Each open/close
  // changes the epoch, even if the audio thread saw no blocks in between.
  const auto old = displaySubscription.load(std::memory_order_relaxed);
  if (((old & 1u) != 0) != active)
    displaySubscription.store(old + 1, std::memory_order_release);
}
const SpectrumFrame* Processor::takeLatestSpectrum() noexcept {
  const auto epoch = displaySubscription.load(std::memory_order_acquire);
  if ((epoch & 1u) == 0 || raw[display]->load(std::memory_order_relaxed) <= .5f) return nullptr;
  return spectrumMailbox.take(epoch);
}
void Processor::publishMeters(const float *const *programme, int count, unsigned subscription) {
  for (int pos = 0; pos < count;) {
    int len = std::min(count - pos, meterClock.length() - elapsed);
    bool audible = false;
    for (int ch = 0; ch < 2; ++ch) {
      const float inputPeak = tap.getMagnitude(ch, pos, len);
      peaks[ch] = std::max(peaks[ch], inputPeak);
      auto extent =
          juce::FloatVectorOperations::findMinAndMax(programme[ch] + pos, len);
      const float outputPeak = std::max(-extent.getStart(), extent.getEnd());
      peaks[ch + 2] = std::max(peaks[ch + 2],outputPeak);
      audible = audible || inputPeak > 0.f || outputPeak > 0.f;
    }
    const float* planes[]{tap.getReadPointer(0,pos),tap.getReadPointer(1,pos),
                          programme[0]+pos,programme[1]+pos};
    spectrumMailbox.append(planes,len,audible,subscription);
    peaks[4] = std::max(peaks[4], tap.getMagnitude(2, pos, len));
    peaks[5] = std::max(peaks[5], tap.getMagnitude(3, pos, len));
    elapsed += len;
    pos += len;
    if (elapsed == meterClock.length()) {
      const auto seq = published.load(std::memory_order_relaxed);
      auto &c = history[seq % columns];
      c.inputL.store(peaks[0], std::memory_order_relaxed);
      c.inputR.store(peaks[1], std::memory_order_relaxed);
      c.outputL.store(peaks[2], std::memory_order_relaxed);
      c.outputR.store(peaks[3], std::memory_order_relaxed);
      c.keyBand.store(peaks[4], std::memory_order_relaxed);
      c.gainMin.store(juce::Decibels::decibelsToGain(-peaks[5]),
                      std::memory_order_relaxed);
      published.store(seq + 1, std::memory_order_release);
      meterClock.advance();
      elapsed = 0;
      peaks = {};
    }
  }
}
void Processor::process(juce::AudioBuffer<float> &b, juce::MidiBuffer &messages,
                        bool hostBypass) {
  juce::ScopedNoDenormals guard;
  auto main = getBusBuffer(b, false, 0);
  if (!engine || main.getNumChannels() == 0) {
    messages.clear();
    return;
  }
  if (recalled.exchange(false))
    reset();
  const bool stereo = main.getNumChannels() == 2;
  const int keys = getChannelCountOfBus(true, 1);
  auto keyBus = getBusBuffer(b, true, 1);
  auto o = options(hostBypass);
  auto syncLatency = [&] {
    int n = engine->latencyFor(o);
    if (n >= 0 && n != getLatencySamples())
      setLatencySamples(n);
  };
  syncLatency();
  auto render = [&](int first, int last) {
    const auto subscription = displaySubscription.load(std::memory_order_acquire);
    const bool visible = (subscription & 1u) != 0 &&
                         raw[display]->load(std::memory_order_relaxed) > .5f;
    while (first < last) {
      int n = std::min(last - first, capacity);
      float *channels[]{main.getWritePointer(0, first),
                        stereo ? main.getWritePointer(1, first) : mono.data()};
      if (!stereo)
        juce::FloatVectorOperations::copy(channels[1], channels[0], n);
      const float *key[]{keys ? keyBus.getReadPointer(0, first) : nullptr,
                         keys ? keyBus.getReadPointer(keys > 1 ? 1 : 0, first)
                              : nullptr};
      dsp::MeterTrace trace;
      if (visible) {
        for (int ch = 0; ch < 2; ++ch)
          tap.copyFrom(ch, 0, channels[ch], n);
        trace = {tap.getWritePointer(2), tap.getWritePointer(3)};
      }
      auto status = engine->process(channels, key, keys, n, o, trace);
      if (status == dsp::Status::Ok && visible)
        publishMeters(channels, n, subscription);
      first += n;
    }
  };
  int cursor = 0;
  for (const auto event : messages) {
    if (event.numBytes < 3 || (event.data[0] & 0xf0) != 0xb0 ||
        raw[midi]->load(std::memory_order_relaxed) <= .5f)
      continue;
    int cc = event.data[1];
    if (pendingMidiLearn() < 0 && mappings.mappingFor(cc) < 0)
      continue;
    int next = std::clamp(event.samplePosition, cursor, main.getNumSamples());
    render(cursor, next);
    cursor = next;
    if (applyController(cc, event.data[2])) {
      o = options(hostBypass);
      syncLatency();
    }
  }
  render(cursor, main.getNumSamples());
  messages.clear();
}
void Processor::processBlock(juce::AudioBuffer<float> &b, juce::MidiBuffer &m) {
  process(b, m, false);
}
void Processor::processBlockBypassed(juce::AudioBuffer<float> &b,
                                     juce::MidiBuffer &m) {
  process(b, m, true);
}
void Processor::selectComparisonSlot(int slot) {
  comparison.selectSlot(slot, *this, [this](const std::vector<float> &values) {
    adi::ParameterComparisonSlots::applyToState(*this, state, undo, values);
  });
}
void Processor::getStateInformation(juce::MemoryBlock &data) {
  auto tree = state.copyState();
  tree.setProperty("version", 1, nullptr);
  storeMappings(tree);
  comparison.writeToTree(tree, *this);
  if (auto xml = tree.createXml())
    copyXmlToBinary(*xml, data);
}
bool Processor::restoreState(const void *data, int size) {
  if (data == nullptr || size <= 0 || size > 262144)
    return false;
  auto xml = getXmlFromBinary(data, size);
  if (!xml || !xml->hasTagName("ADIDS") ||
      xml->getStringAttribute("version") != "1")
    return false;
  auto tree = juce::ValueTree::fromXml(*xml);
  adi::MidiLearn::Mapping savedMappings;
  adi::ParameterComparisonSlots::Restored savedComparison;
  if (!readMappings(tree, savedMappings) ||
      !adi::ParameterComparisonSlots::readFromTree(tree, *this,
                                                   savedComparison) ||
      tree.getNumChildren() != controlCount)
    return false;
  for (const char *id : ids) {
    auto child = tree.getChildWithProperty("id", id);
    if (!child.isValid() || !child.hasType("PARAM") ||
        !child.hasProperty("value"))
      return false;
    const auto text = child["value"].toString().toStdString();
    float value = 0;
    auto parsed =
        adi::fromCharsFloat(text.data(), text.data() + text.size(), value);
    const auto &limits = state.getParameter(id)->getNormalisableRange();
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        !std::isfinite(value) || value < limits.start || value > limits.end ||
        limits.snapToLegalValue(value) != value)
      return false;
  }
  restoreProjectMappings(savedMappings);
  state.replaceState(tree);
  comparison.applyRestored(savedComparison, *this);
  recalled.store(true);
  return true;
}
juce::AudioProcessorEditor *Processor::createEditor() {
  return new Editor(*this);
}
} // namespace adids
juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
  return new adids::Processor();
}
