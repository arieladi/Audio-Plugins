#include "Processor.h"
#include "../../../Shared/DecimalFloat.h"
#include "../../../Shared/MeterColumnClock.h"
#include "Editor.h"
#include "Engines/QualityStrip.h"
#include "Engines/PlaybackQuality.h"
#include "Engines/TriggerKey.h"
#include "adi/mix/key_eq/Policy.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <complex>
#include <limits>

namespace adic {
namespace {
using Values = std::array<float, controlCount>;
using namespace adi::mix;
key_eq::Settings keySettings(const Values &v) {
    key_eq::Settings settings;
    for (int index = 0; index < 6; ++index) {
        const auto get = [&](BandField field) { return v[bandControl(index, field)]; };
        auto &band = settings.bands[static_cast<std::size_t>(index)];
        band.enabled = get(BandField::used) > .5f && get(BandField::enabled) > .5f;
        band.frequencyHz = get(BandField::frequency);
        band.gainDb = get(BandField::gain);
        band.q = get(BandField::q);
        band.slope = get(BandField::slope);
        band.shape = static_cast<key_eq::Shape>(int(get(BandField::shape)));
        band.placement = static_cast<key_eq::Placement>(int(get(BandField::placement)));
    }
    return settings;
}
int maximumLookahead(float choice) noexcept {
    constexpr std::array<int,6> choices{0, 1, 2, 5, 10, 20};
    return choices[static_cast<std::size_t>(std::clamp(static_cast<int>(choice), 0, 5))];
}
CleanStripSettings settingsFor(const Values &v, float attackUnit, float releaseUnit) {
    CleanStripSettings s;
    s.style = static_cast<StripStyle>(int(v[style]));
    s.maximumLookaheadMs = maximumLookahead(v[maxAhead]);
    s.lookaheadMs = v[ahead];
    s.dynamics.holdMs = v[hold];
    s.dynamics.thresholdDb = v[threshold];
    s.dynamics.kneeDb = v[knee];
    s.dynamics.rangeDb = v[range];
    s.dynamics.ratio = v[ratio];
    s.dynamics.attack = attackUnit;
    s.dynamics.release = releaseUnit;
    s.dynamics.autoRelease = v[autoRelease] > .5f;
    s.dynamics.autoGain = v[autoGain] > .5f;
    // A beat or note supplies one detector signal to both lanes. Keep the
    // user's physical-key link in the parameter state for the return fade.
    s.dynamics.stereoLink = v[keySource] >= 2.f ? 1.f : v[link];
    s.dynamics.linkMode = static_cast<compressor::LinkMode>(int(v[linkMode]));
    s.dynamics.reductionMix = v[mix];
    if (v[keySource] < 2.f) s.keyFilters = keySettings(v);
    s.keyGainDb = v[keyLevel];
    s.autoThreshold = v[autoThreshold] > .5f && int(v[keySource]) < 2;
    s.external = v[keySource] >= 1.f;
    s.colour = static_cast<ColourMode>(static_cast<int>(v[character]));
    s.colourBefore = v[characterRouting] < .5f;
    s.colourDriveDb = v[drive];
    s.inputLevel = v[input]; s.inputBalance = v[inputPan];
    s.outputLevel = v[output]; s.outputBalance = v[outputPan];
    s.wetLevel = v[wet]; s.wetBalance = v[wetPan];
    s.dryLevel = v[dry]; s.dryBalance = v[dryPan];
    s.auditionKey = v[keySource] < 2.f && v[showKey] > .5f && v[listenKey] > .5f;
    s.auditionDelta = v[listenDelta] > .5f;
    return s;
}
}

static CleanStripSettings engineSettings(const Values &values, juce::AudioProcessorValueTreeState &state,
                                        std::uint32_t modulationSeed) {
    const auto time = [&](Control id) {
        auto *p = state.getParameter(ids[id]);
        const auto position = p->getValue();
        const auto selected = static_cast<StripStyle>(int(values[style]));
        if (selected == StripStyle::Valve || selected == StripStyle::Versatile || selected == StripStyle::ThreeBand)
            return position;
        // Earlier styles obtained the position from the stored milliseconds.
        return p->convertTo0to1(p->convertFrom0to1(position));
    };
    auto result = settingsFor(values, time(attack), time(release));
    result.modulationSeed = modulationSeed;
    return result;
}

class Engine {
public:
    QualityStrip strip;
    juce::AudioBuffer<float> display, bypassAudio;
    std::vector<float> mono, trigger;
    juce::AudioBuffer<float> keyMix;
    MidiTrigger notes;
    TriggerRouter routing;
    TempoTrigger pulse;
    int capacity = 0, frames = 0;
    adi::MeterColumnClock meterClock;
    bool settingsAccepted = false;
    float peakIn[2]{}, peakOut[2]{}, key = 0, low = 1, high = 1;
    void clearMeter() noexcept {
        frames = 0;
        peakIn[0] = peakIn[1] = peakOut[0] = peakOut[1] = key = 0;
        low = high = 1;
    }
    void append(Processor &owner, const float *left, const float *right, int size) {
        for (int offset = 0; offset < size;) {
            const int n = std::min(meterClock.length() - frames, size - offset);
            for (int ch = 0; ch < 2; ++ch) {
                peakIn[ch] = std::max(peakIn[ch], display.getMagnitude(ch, offset, n));
                const auto magnitudes = juce::FloatVectorOperations::findMinAndMax((ch ? right : left) + offset, n);
                peakOut[ch] = std::max({peakOut[ch], -magnitudes.getStart(), magnitudes.getEnd()});
            }
            key = std::max(key, display.getMagnitude(2, offset, n));
            const auto gr = juce::FloatVectorOperations::findMinAndMax(display.getReadPointer(3, offset), n);
            low = std::min(low, gr.getStart()); high = std::max(high, gr.getEnd());
            frames += n;
            offset += n;
            if (frames != meterClock.length()) continue;
            const unsigned pos = owner.published.load(std::memory_order_relaxed);
            auto &column = owner.history[pos % Processor::columns];
            column.inputL.store(peakIn[0], std::memory_order_relaxed);
            column.inputR.store(peakIn[1], std::memory_order_relaxed);
            column.outputL.store(peakOut[0], std::memory_order_relaxed);
            column.outputR.store(peakOut[1], std::memory_order_relaxed);
            column.key.store(key, std::memory_order_relaxed);
            column.gainMin.store(low, std::memory_order_relaxed);
            column.gainMax.store(high, std::memory_order_relaxed);
            owner.published.store(pos + 1, std::memory_order_release);
            meterClock.advance();
            clearMeter();
        }
    }
};
struct PlotState {
    compressor::Core transfer;
    std::array<key_eq::Cascade, 6> shapes{};
    key_eq::Settings key{};
    double rate = 0.;
    PlotState() { (void)transfer.prepare({48000, 1, 2}); }
};

Processor::Processor()
    : MidiMappedProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
          .withOutput("Output", juce::AudioChannelSet::stereo(), true)
          .withInput("External Key", juce::AudioChannelSet::stereo(), false)),
      state(*this, &undo, "ADIC", parameterLayout()) {
    monitorEnvelopePositions(state, &controlsDirty);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        raw[i] = state.getRawParameterValue(ids[i]);
        state.addParameterListener(ids[i], this);
    }
    (void)revertMidiMappings();
    comparison.initialize(*this);
}
Processor::~Processor() {
    monitorEnvelopePositions(state, nullptr);
    for (const auto &id : ids) state.removeParameterListener(id, this);
    cancelPendingUpdate();
}
Values Processor::readControls() const noexcept {
    Values values{};
    for (std::size_t i = 0; i < values.size(); ++i) values[i] = raw[i]->load(std::memory_order_relaxed);
    return values;
}
void Processor::prepareToPlay(double rate, int block) {
    auto e = std::make_unique<Engine>();
    e->capacity = std::clamp(block, 1, 4096);
    e->meterClock.prepare(rate);
    e->mono.resize(static_cast<std::size_t>(e->capacity));
    const int triggerCapacity = std::min(4096, e->capacity * 32);
    e->trigger.resize(static_cast<std::size_t>(triggerCapacity));
    e->keyMix.setSize(2, triggerCapacity);
    e->display.setSize(4, e->capacity);
    e->bypassAudio.setSize(2, e->capacity);
    const auto requested = engineSettings(readControls(), state, modulationSeed.load(std::memory_order_relaxed));
    const int selectedQuality = playbackQuality(static_cast<int>(raw[quality]->load(std::memory_order_relaxed)),
                                                rate, playbackQualityLimited(), isNonRealtime());
    e->settingsAccepted = e->strip.prepare(rate, e->capacity, requested, selectedQuality);
    if (e->settingsAccepted || e->strip.prepare(rate, e->capacity, {}, selectedQuality))
        engine = std::move(e);
    else engine.reset();
    controlsDirty.store(true, std::memory_order_release);
    for (std::size_t i = 0; i < converterLatency.size(); ++i)
        converterLatency[i].store(engine ? engine->strip.converterLatency(i) : 0, std::memory_order_relaxed);
    preparedRate.store(engine ? static_cast<float>(rate) : 0.f, std::memory_order_release);
    setLatencySamples(engine ? engine->strip.latency() : 0);
}
int Processor::effectiveQuality() const noexcept {
    return playbackQuality(static_cast<int>(raw[quality]->load(std::memory_order_relaxed)),
                           preparedRate.load(std::memory_order_acquire), playbackQualityLimited(), isNonRealtime());
}
void Processor::refreshLatency() noexcept {
    const auto rate = preparedRate.load(std::memory_order_acquire);
    if (rate <= 0.f) return;
    const auto qualityIndex = static_cast<std::size_t>(effectiveQuality());
    const auto ceilingMs = maximumLookahead(raw[maxAhead]->load(std::memory_order_relaxed));
    setLatencySamples(converterLatency[qualityIndex].load(std::memory_order_relaxed) + Lookahead::latencyFor(rate, ceilingMs));
}
void Processor::setNonRealtime(bool offline) noexcept {
    const bool changed = offline != isNonRealtime();
    juce::AudioProcessor::setNonRealtime(offline);
    if (!changed || !playbackQualityLimited()) return;
    refreshLatency();
    controlsDirty.store(true, std::memory_order_release);
}
void Processor::setPlaybackQualityLimit(bool enabled) {
    if (limitPlayback.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
    refreshLatency();
    controlsDirty.store(true, std::memory_order_release);
    updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
}
void Processor::handleAsyncUpdate() {
    updateHostDisplay(ChangeDetails{}.withParameterInfoChanged(true));
}
void Processor::parameterChanged(const juce::String &id, float) {
    if (id == ids[autoRelease]) {
        auto* messages = juce::MessageManager::getInstanceWithoutCreating();
        if (messages && messages->isThisTheMessageThread()) {
            cancelPendingUpdate();
            handleAsyncUpdate();
        } else if (messages) triggerAsyncUpdate();
    }
    if (id == ids[maxAhead] || id == ids[quality]) refreshLatency();
    controlsDirty.store(true, std::memory_order_release);
}
void Processor::releaseResources() {
    preparedRate.store(0.f, std::memory_order_release);
    engine.reset();
}
void Processor::reset() {
    if (engine) {
        engine->strip.reset();
        engine->meterClock.reset();
        engine->clearMeter();
        engine->notes.clear();
        engine->routing.reset();
        engine->pulse.reset();
    }
}
bool Processor::isBusesLayoutSupported(const BusesLayout &layout) const {
    const auto main = layout.getMainInputChannelSet();
    if (main != layout.getMainOutputChannelSet() ||
        (main != juce::AudioChannelSet::mono() && main != juce::AudioChannelSet::stereo())) return false;
    if (layout.inputBuses.size() < 2) return true;
    const auto key = layout.getChannelSet(true, 1);
    return key.isDisabled() || key == juce::AudioChannelSet::mono() || key == juce::AudioChannelSet::stereo();
}
void Processor::render(juce::AudioBuffer<float> &buffer, juce::MidiBuffer &events, bool hostBypass) {
    juce::ScopedNoDenormals noDenormals;
    if (!engine) { events.clear(); return; }
    if (recalled.exchange(false, std::memory_order_acq_rel)) reset();
    auto main = getBusBuffer(buffer, true, 0);
    auto external = getBusBuffer(buffer, true, 1);
    const bool monitor = watchMeters.load(std::memory_order_acquire);
    if (!monitor && engine->frames) engine->clearMeter();
    if (raw[midi]->load(std::memory_order_relaxed) < .5f) engine->notes.clear();
    bool clockRead = false;
    double tempo = 120.;
    std::optional<double> songBeat;
    bool playing = false;
    auto span = [&](int first, int last) {
        if (first >= last) return;
        if (controlsDirty.exchange(false, std::memory_order_acq_rel))
            engine->settingsAccepted = engine->strip.configure(engineSettings(readControls(), state, modulationSeed.load(std::memory_order_relaxed)),
                    effectiveQuality());
        const bool bypassed = !engine->settingsAccepted || hostBypass || raw[bypass]->load(std::memory_order_relaxed) > .5f;
        if (bypassed && !engine->strip.latency()) return;
        const int source = static_cast<int>(raw[keySource]->load(std::memory_order_relaxed));
        const bool threeBands = static_cast<StripStyle>(int(raw[style]->load(std::memory_order_relaxed))) == StripStyle::ThreeBand;
        const bool physicalClock = engine->strip.physicalTriggerClock();
        const double triggerRate = getSampleRate() * engine->strip.triggerRateFactor();
        engine->routing.select(source, static_cast<float>(triggerRate), threeBands, physicalClock);
        if (engine->routing.uses(2)) {
            if (!clockRead) {
                if (auto* playHead = getPlayHead())
                    if (const auto position = playHead->getPosition()) {
                        if (const auto bpm = position->getBpm(); bpm && std::isfinite(*bpm) && *bpm > 0. && *bpm <= 10000.) tempo = *bpm;
                        if (const auto beat = position->getPpqPosition()) songBeat = *beat;
                        playing = position->getIsPlaying();
                    }
                clockRead = true;
            }
            auto beat = songBeat;
            if (playing && beat) *beat += (static_cast<double>(first) / getSampleRate()) * tempo / 60.;
            engine->pulse.begin(triggerRate, tempo, beat, static_cast<int>(raw[sync]->load(std::memory_order_relaxed)),
                                raw[offset]->load(std::memory_order_relaxed), raw[length]->load(std::memory_order_relaxed));
        }
        while (first < last) {
            const int n = std::min(engine->capacity, last - first);
            float *l = main.getWritePointer(0, first);
            float *r = main.getNumChannels() == 2 ? main.getWritePointer(1, first) : engine->mono.data();
            if (main.getNumChannels() == 1) std::copy_n(l, n, r);
            if (monitor) {
                engine->display.copyFrom(0, 0, l, n); engine->display.copyFrom(1, 0, r, n);
            }
            const auto *kl = external.getNumChannels() > 0 ? external.getReadPointer(0, first) : nullptr;
            const auto *kr = external.getNumChannels() > 1 ? external.getReadPointer(1, first) : nullptr;
            TriggerBlock trigger{engine->routing, engine->pulse, engine->notes.level(), engine->trigger.data(),
                                 engine->keyMix.getWritePointer(0), engine->keyMix.getWritePointer(1),
                                 engine->strip.triggerTile()};
            const bool usePhysical = physicalClock && (source >= 2 || engine->routing.uses(2) || engine->routing.uses(3));
            if (!usePhysical) trigger.render(kl, kr, n);
            const bool ok = engine->strip.process(l,r,kl,kr,n,monitor ? engine->display.getWritePointer(2) : nullptr,
                                                 monitor ? engine->display.getWritePointer(3) : nullptr,
                                                 bypassed ? engine->bypassAudio.getWritePointer(0) : nullptr,
                                                 bypassed ? engine->bypassAudio.getWritePointer(1) : nullptr,
                                                 usePhysical ? &trigger : nullptr);
            if (bypassed) {
                std::copy_n(engine->bypassAudio.getReadPointer(0), n, l);
                std::copy_n(engine->bypassAudio.getReadPointer(1), n, r);
            }
            if (monitor && ok) engine->append(*this,l,r,n);
            first += n;
        }
    };
    int pos = 0;
    for (const auto event : events) {
        if (event.numBytes < 3 || raw[midi]->load(std::memory_order_relaxed) < .5f) continue;
        const auto status = event.data[0] & 0xf0;
        const bool note = status == 0x90 || status == 0x80;
        const bool clearNotes = status == 0xb0 && event.data[1] == 123;
        const bool controller = status == 0xb0 && (pendingMidiLearn() >= 0 || mappings.mappingFor(event.data[1]) >= 0);
        if (controller || ((note || clearNotes) &&
                (raw[keySource]->load(std::memory_order_relaxed) == 3.f || engine->routing.uses(3) ||
                 static_cast<StripStyle>(int(raw[style]->load(std::memory_order_relaxed))) == StripStyle::ThreeBand))) {
            const int next = std::clamp(event.samplePosition, pos, main.getNumSamples());
            span(pos, next); pos = next;
        }
        if (clearNotes) engine->notes.clear();
        if (note) {
            if (status == 0x90 && event.data[2] != 0) engine->notes.noteOn();
            else engine->notes.noteOff();
        }
        if (controller) {
            applyController(event.data[1], event.data[2]);
            if (raw[midi]->load(std::memory_order_relaxed) < .5f) engine->notes.clear();
        }
    }
    span(pos,main.getNumSamples());
    events.clear();
}
void Processor::processBlock(juce::AudioBuffer<float> &b, juce::MidiBuffer &m) { render(b,m,false); }
void Processor::processBlockBypassed(juce::AudioBuffer<float> &b, juce::MidiBuffer &m) { render(b,m,true); }

bool Processor::isControlAvailable(Control id) const noexcept {
    const float source = raw[keySource]->load(std::memory_order_relaxed);
    if (id >= firstBand && id < listenKey)
        return source < 2.f && (id-firstBand)%9 != int(BandField::speakers);
    switch (id) {
        case showKey: case listenKey: case autoThreshold: case lockThreshold: return source < 2.f;
        case sync: case length: case offset: return source == 2.f;
        case linkCentre: case linkSurround: case linkTop: case linkLfe: return false;
        default: return true;
    }
}
bool Processor::isChoiceAvailable(Control id,int index) const noexcept {
    if (id == style) return supportsStripStyle(index);
    if (id == keySource) return index >= 0 && index <= 3;
    if (id >= firstBand && id < listenKey) {
        const auto field = BandField((id-firstBand)%9);
        if (field == BandField::shape || field == BandField::slope)
            return index >= 0 && index < 10;
    }
    return true;
}

float Processor::staticOutputDb(float inputDb) const noexcept {
    const auto values = readControls();
    const auto settings = settingsFor(values, state.getParameter(ids[attack])->getValue(), 0.f);
    if (settings.style == StripStyle::Upward) {
        const auto &d = settings.dynamics;
        const float slope = (2.f - 1.f / d.ratio) - 1.f;
        const float extent = std::min(36.f, d.rangeDb);
        const float quiet = UpwardEnvelope::quietBoost(d.thresholdDb + 180.f, d.kneeDb, slope, extent);
        const float boost = UpwardEnvelope::quietBoost(d.thresholdDb - inputDb, d.kneeDb, slope, extent);
        const float post = UpwardEnvelope::makeupDb(d.thresholdDb, d.ratio, extent, d.attack,
                                                    d.kneeDb, d.reductionMix, settings.external, d.autoGain);
        return inputDb - (quiet - boost) * d.reductionMix + post;
    }
    if (!plot) plot = std::make_unique<PlotState>();
    return inputDb - static_cast<float>(plot->transfer.staticReductionDb(inputDb, settings.dynamics));
}
float Processor::keyResponseDb(float hz,int placement) const noexcept {
    if (!plot) plot = std::make_unique<PlotState>();
    const auto rate = getSampleRate() > 0. ? getSampleRate() : 48000.;
    const auto current = keySettings(readControls());
    if (plot->rate != rate || current != plot->key) {
        for (std::size_t i=0;i<current.bands.size();++i) {
            if (plot->rate == rate && current.bands[i] == plot->key.bands[i]) continue;
            plot->shapes[i] = {};
            if (current.bands[i].enabled) (void)key_eq::build(rate,current.bands[i],plot->shapes[i]);
        }
        plot->rate = rate; plot->key = current;
    }
    const auto z = std::polar(1., -2. * juce::MathConstants<double>::pi * hz / rate);
    std::complex<double> h(1.,0.);
    for (std::size_t i=0;i<current.bands.size();++i) {
        if (!current.bands[i].enabled) continue;
        const int lane = int(current.bands[i].placement);
        if (lane && lane != placement) continue;
        const auto &cascade = plot->shapes[i];
        for (std::size_t k=0;k<cascade.count;++k) {
            const auto &c = cascade.sections[k];
            h *= (c.b0 + z*(c.b1 + z*c.b2)) / (1. + z*(c.a1 + z*c.a2));
        }
    }
    return static_cast<float>(20.*std::log10(std::max(1e-12,std::abs(h))));
}
void Processor::selectComparisonSlot(int slot)
{
    comparison.selectSlot(slot, *this, [this](const std::vector<float>& values) {
        adi::ParameterComparisonSlots::applyToState(*this, state, undo, values);
    });
}
void Processor::getStateInformation(juce::MemoryBlock& data)
{
    auto tree = state.copyState();
    tree.setProperty("version", 1, nullptr);
    tree.setProperty("modulationSeed", static_cast<juce::int64>(modulationSeed.load(std::memory_order_acquire)), nullptr);
    for (auto control : {attack, release}) {
        auto *p = state.getParameter(ids[control]);
        const float unit = p->getValue();
        auto child = tree.getChildWithProperty("id", ids[control]);
        child.setProperty("value", p->convertFrom0to1(unit), nullptr);
        child.setProperty("position", double(unit), nullptr);
    }
    if (playbackQualityLimited()) tree.setProperty("limitPlaybackQuality", 1, nullptr);
    else tree.removeProperty("limitPlaybackQuality", nullptr);
    storeMappings(tree);
    comparison.writeToTree(tree, *this);
    if (auto xml = tree.createXml())
        copyXmlToBinary(*xml, data);
}
bool Processor::restoreState(const void* data, int size) { return applyState(data, size, false); }
bool Processor::loadUserPreset(const void* data, int size) { return applyState(data, size, true); }

void Processor::loadDefaultPreset()
{
    const bool locked = raw[lockThreshold]->load(std::memory_order_relaxed) > .5f;
    undo.beginNewTransaction("Default preset");
    for (auto* param : getParameters()) {
        if (param == state.getParameter(ids[lockThreshold]) ||
            (locked && param == state.getParameter(ids[autoThreshold])) ||
            param->getValue() == param->getDefaultValue()) continue;
        param->beginChangeGesture();
        param->setValueNotifyingHost(param->getDefaultValue());
        param->endChangeGesture();
    }
}

bool Processor::applyState(const void* data, int size, bool userPreset)
{
    if (data == nullptr || size <= 0 || size > 262144)
        return false;
    auto xml = getXmlFromBinary(data, size);
    if (!xml || !xml->hasTagName("ADIC") || xml->getStringAttribute("version") != "1")
        return false;
    auto tree = juce::ValueTree::fromXml(*xml);
    auto savedSeed = modulationSeed.load(std::memory_order_acquire);
    if (tree.hasProperty("modulationSeed")) {
        const auto serialized = tree["modulationSeed"].toString().toStdString();
        const auto parsedSeed = std::from_chars(serialized.data(), serialized.data() + serialized.size(), savedSeed);
        if (parsedSeed.ec != std::errc{} || parsedSeed.ptr != serialized.data() + serialized.size()) return false;
    }
    const auto qualityLimit = tree.getProperty("limitPlaybackQuality", 0).toString();
    if (qualityLimit != "0" && qualityLimit != "1") return false;
    adi::MidiLearn::Mapping savedMappings;
    adi::ParameterComparisonSlots::Restored savedComparison;
    if (!readMappings(tree, savedMappings) ||
        !adi::ParameterComparisonSlots::readFromTree(tree, *this, savedComparison) ||
        tree.getNumChildren() != controlCount)
        return false;
    for (const auto &id : ids)
    {
        auto child = tree.getChildWithProperty("id", id);
        if (!child.isValid() || !child.hasType("PARAM") || !child.hasProperty("value"))
            return false;
        const auto text = child["value"].toString().toStdString();
        float value = 0;
        auto parsed = adi::fromCharsFloat(text.data(), text.data() + text.size(), value);
        const auto& limits = state.getParameter(id)->getNormalisableRange();
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(value) ||
            value < limits.start || value > limits.end || limits.snapToLegalValue(value) != value)
            return false;
    }
    std::array<float, 2> timePositions{};
    for (auto control : {attack, release}) {
        const auto child = tree.getChildWithProperty("id", ids[control]);
        auto *p = state.getParameter(ids[control]);
        const float physical = float(child["value"]);
        float unit = p->convertTo0to1(physical);
        if (child.hasProperty("position")) {
            const auto text = child["position"].toString().toStdString();
            const auto decoded = adi::fromCharsFloat(text.data(), text.data() + text.size(), unit);
            if (decoded.ec != std::errc{} || decoded.ptr != text.data() + text.size() ||
                !std::isfinite(unit) || unit < 0.f || unit > 1.f)
                return false;
            // Saved milliseconds can differ by a few ULP across math libraries.
            const auto expected = p->convertFrom0to1(unit);
            if (std::abs(physical - expected) > 4.f * std::numeric_limits<float>::epsilon() * expected)
                return false;
        }
        timePositions[control == attack ? 0U : 1U] = unit;
    }
    if (userPreset) {
        const float locked = raw[lockThreshold]->load(std::memory_order_relaxed);
        tree.getChildWithProperty("id", ids[lockThreshold]).setProperty("value", locked, nullptr);
        if (locked > .5f)
            tree.getChildWithProperty("id", ids[autoThreshold]).setProperty(
                "value", raw[autoThreshold]->load(std::memory_order_relaxed), nullptr);
    }
    modulationSeed.store(savedSeed, std::memory_order_release);
    restoreProjectMappings(savedMappings);
    limitPlayback.store(qualityLimit == "1", std::memory_order_release);
    state.replaceState(tree);
    for (auto control : {attack, release}) {
        auto *p = state.getParameter(ids[control]);
        const auto unit = timePositions[control == attack ? 0U : 1U];
        if (p->getValue() != unit) p->setValueNotifyingHost(unit);
    }
    if (!userPreset)
        comparison.applyRestored(savedComparison, *this);
    refreshLatency();
    controlsDirty.store(true, std::memory_order_release);
    recalled.store(true, std::memory_order_release);
    return true;
}
juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
} // namespace adic
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new adic::Processor(); }

