#include "Processor.h"
#include "Editor.h"
using namespace adiclip;
ClipProcessor::ClipProcessor()
    : CheckedStateProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      state(*this, &undo, "ADIClip", layout())
{
    for (int i = 0; i < count; ++i)
    {
        raw[i] = state.getRawParameterValue(descriptors()[i].id);
        ranged[i] = state.getParameter(descriptors()[i].id);
        continuous[i] = dynamic_cast<juce::AudioParameterFloat *>(ranged[i]);
    }
    state.addParameterListener(descriptors()[online].id, this);
    state.addParameterListener(descriptors()[offline].id, this);
    state.addParameterListener(descriptors()[multi].id, this);
}
ClipProcessor::~ClipProcessor()
{
    state.removeParameterListener(descriptors()[online].id, this);
    state.removeParameterListener(descriptors()[offline].id, this);
    state.removeParameterListener(descriptors()[multi].id, this);
}
int ClipProcessor::effectiveFactor() const noexcept
{
    const bool exportingNow = exporting();
    const int requested = static_cast<int>(raw[exportingNow ? offline : online]->load(std::memory_order_relaxed));
    return 1 << Engine::qualityIndex(engine.sessionRate(), exportingNow, automaticPlayback(),
                                     raw[multi]->load(std::memory_order_relaxed) > .5f, requested);
}
void ClipProcessor::setPlaybackCeiling(bool enabled)
{
    playbackCeiling.store(enabled, std::memory_order_relaxed);
    engine.setPlaybackCeiling(enabled);
    if (prepared.load())
        setLatencySamples(engine.latencyFor(values(), exporting()));
}
void ClipProcessor::parameterChanged(const juce::String &, float)
{
    if (prepared.load())
        setLatencySamples(engine.latencyFor(values(), renderOffline.load()));
}
Values ClipProcessor::values() const noexcept
{
    Values v{};
    for (int i = 0; i < count; ++i)
        v[i] = continuous[i] ? continuous[i]->get() : raw[i]->load(std::memory_order_relaxed);
    return v;
}
void ClipProcessor::prepareToPlay(double sr, int n)
{
    prepared.store(false);
    renderOffline = isNonRealtime();
    engine.prepare(sr, n, values(), isNonRealtime(), getTotalNumInputChannels());
    loudness.prepare(sr);
    displayTelemetry->prepare(sr);
    displayInput.resize(static_cast<size_t>(engine.capacity()));
    displayDelay.assign(65536,0);
    displayDelayIndex=displayDelayValid=0;
    cpuLoad.reset(sr, n);
    resetMeters();
    setLatencySamples(engine.latency());
    prepared = true;
}
void ClipProcessor::reset()
{
    resetPending.store(true);
}
bool ClipProcessor::isBusesLayoutSupported(const BusesLayout &l) const
{
    return l.getMainInputChannelSet() == l.getMainOutputChannelSet() &&
           (l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() ||
            l.getMainInputChannelSet() == juce::AudioChannelSet::mono());
}
void ClipProcessor::setNonRealtime(bool offline) noexcept
{
    AudioProcessor::setNonRealtime(offline);
    if (renderOffline.load(std::memory_order_relaxed) != offline)
    {
        renderOffline.store(offline);
        if (prepared.load()) setLatencySamples(engine.latencyFor(values(), offline));
    }
}
juce::AudioProcessorParameter *ClipProcessor::getBypassParameter() const
{
    return ranged[bypass];
}
void ClipProcessor::processBlock(juce::AudioBuffer<float> &b, juce::MidiBuffer &)
{
    process(b, false);
}
void ClipProcessor::processBlockBypassed(juce::AudioBuffer<float> &b, juce::MidiBuffer &)
{
    process(b, true);
}
void ClipProcessor::process(juce::AudioBuffer<float> &b, bool forced)
{
    juce::ScopedNoDenormals noDenormals;
    if (!prepared || b.getNumSamples() == 0 || b.getNumChannels() == 0)
        return;
    auto v = values();
    juce::AudioProcessLoadMeasurer::ScopedTimer loadTimer(cpuLoad, b.getNumSamples());
    if (resetPending.exchange(false))
    {
        engine.reset(v);
        displayDelayValid=0;
        resetMeters();
    }
    const unsigned resetting = meterReset.exchange(0);
    if (resetting & 1)
        loudness.reset();
    for (int c = 0; c < 2; ++c)
        if (resetting & (2u << c))
            peakHold[c] = 0;
    if (resetting & 8)
        clipped = 0;
    const int latency = engine.select(v, renderOffline.load());
    if (getLatencySamples() != latency)
        setLatencySamples(latency);
    const bool capture=displayTelemetry->beginBlock(!historyEnabled.load(std::memory_order_relaxed)
                                                    || displayMode.load(std::memory_order_relaxed)==4);
    if (!capture) displayDelayValid=0;
    const auto shift=static_cast<size_t>(juce::jlimit(0,static_cast<int>(displayDelay.size()-1),latency));
    float ip=0;
    float peaks[2]{};
    const int channels=juce::jmin(2,b.getNumChannels()), n=b.getNumSamples();
    for (int pos=0;pos<n;pos+=engine.capacity())
    {
        const int len=juce::jmin(engine.capacity(),n-pos);
        float* pointers[2]{b.getWritePointer(0,pos),channels>1?b.getWritePointer(1,pos):nullptr};
        if (capture) std::fill_n(displayInput.data(),len,0.f);
        for (int ch=0;ch<channels;++ch)
        {
            auto* input=pointers[ch];
            for (int i=0;i<len;++i)
            {
                const float x=std::isfinite(input[i])?input[i]:0.f;
                input[i]=x;
                ip=juce::jmax(ip,std::abs(x));
                if (capture) displayInput[static_cast<size_t>(i)]=juce::jmax(displayInput[static_cast<size_t>(i)],std::abs(x));
            }
        }
        juce::AudioBuffer<float> part(pointers,channels,len);
        engine.process(part,v,forced);
        const float reduction=engine.clippedDb();
        clipped.store(juce::jmax(clipped.load(std::memory_order_relaxed),reduction),std::memory_order_relaxed);
        for (int ch=0;ch<channels;++ch)
            for (int i=0;i<len;++i)
                peaks[ch]=juce::jmax(peaks[ch],std::abs(pointers[ch][i]));
        if (capture)
        {
            const float reductionLinear=1.f-juce::Decibels::decibelsToGain(-reduction);
            const auto ringMask=displayDelay.size()-1;
            for (int i=0;i<len;++i)
            {
                displayDelay[displayDelayIndex]=displayInput[static_cast<size_t>(i)];
                const float delayed=displayDelayValid>=shift?displayDelay[(displayDelayIndex-shift)&ringMask]:0.f;
                displayDelayIndex=(displayDelayIndex+1)&ringMask;
                displayDelayValid=std::min(displayDelayValid+1,displayDelay.size());
                const auto left=pointers[0][i],right=channels==2?pointers[1][i]:left;
                const double power=(double(left)*left+double(right)*right)*.5;
                displayTelemetry->add(delayed,juce::jmax(std::abs(left),std::abs(right)),
                                      reductionLinear,power,loudness.momentary,loudness.momentary,loudness.integrated);
            }
        }
    }
    const auto op=juce::jmax(peaks[0],peaks[1]);
    for (int ch=0;ch<channels;++ch)
        peakHold[ch].store(juce::jmax(peakHold[ch].load(std::memory_order_relaxed),peaks[ch]),std::memory_order_relaxed);
    loudness.process(b.getArrayOfReadPointers(), channels, n);
    integrated.store(loudness.integrated, std::memory_order_relaxed);
    momentary.store(loudness.momentary, std::memory_order_relaxed);
    meters[0].store(ip, std::memory_order_relaxed);
    meters[1].store(op, std::memory_order_relaxed);
    meters[2].store(peaks[0], std::memory_order_relaxed);
    meters[3].store(peaks[1], std::memory_order_relaxed);
}
bool ClipProcessor::applyLoudnessTarget()
{
    const float measured = integrated.load();
    if (!std::isfinite(measured) || measured < -70.f)
        return false;
    const auto v = values();
    const float level = juce::jlimit(-48.f, 0.f, v[ceiling] + targetLufs(v[target]) - measured);
    undo.beginNewTransaction("Loudness target");
    auto &p = parameter(ceiling);
    p.beginChangeGesture();
    setValue(ceiling, level);
    p.endChangeGesture();
    resetMeters(1);
    return true;
}
void ClipProcessor::setValue(int i, float physical)
{
    auto &p = parameter(i);
    p.setValueNotifyingHost(p.convertTo0to1(physical));
}
void ClipProcessor::beginControlEdit(int index, bool wheel)
{
    // Flush deferred parameter writes before deciding which undo transaction owns them.
    state.copyState();
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (!wheel || lastWheelIndex != index || now - lastWheelTime >= 500)
        undo.beginNewTransaction(descriptors()[index].name);
    lastWheelIndex = wheel ? index : -1;
    lastWheelTime = now;
}
void ClipProcessor::apply(const Values &v, const juce::String &name)
{
    undo.beginNewTransaction(name);
    for (int i = 0; i < count; ++i)
    {
        auto &p = parameter(i);
        const float x = p.convertTo0to1(v[i]);
        if (p.getValue() != x)
        {
            p.beginChangeGesture();
            p.setValueNotifyingHost(x);
            p.endChangeGesture();
        }
    }
}
void ClipProcessor::comparison(bool second)
{
    const auto before = banks;
    auto after = banks;
    Values target{};
    if (!after.switchSlot(second, values(), target))
        return;
    state.copyState();
    undo.beginNewTransaction("A/B");
    undo.perform(new adi::ComparisonBankUndoAction<adi::ComparisonBank<Values>>(banks, before, after));
    for (int i = 0; i < count; ++i)
    {
        auto &p = parameter(i);
        const float x = p.convertTo0to1(target[i]);
        if (p.getValue() < x || p.getValue() > x)
        {
            p.beginChangeGesture();
            p.setValueNotifyingHost(x);
            p.endChangeGesture();
        }
    }
    state.copyState();
}
void ClipProcessor::copyComparison()
{
    banks.copyToInactive(values());
}
void ClipProcessor::getStateInformation(juce::MemoryBlock &b)
{
    auto tree = state.copyState();
    tree.setProperty("version", 1, nullptr);
    tree.setProperty("width", editorSize.x, nullptr);
    tree.setProperty("height", editorSize.y, nullptr);
    tree.setProperty("history", historyEnabled.load(), nullptr);
    tree.setProperty("automaticPlayback", automaticPlayback(), nullptr);
    tree.setProperty("displayMode", displayMode.load(), nullptr);
    tree.setProperty("displayScale", displayScale.load(), nullptr);
    tree.setProperty("tips", tipsEnabled.load(), nullptr);
    tree.setProperty("comparison", banks.isSecond(), nullptr);
    auto a = juce::ValueTree("ComparisonA"), c = juce::ValueTree("ComparisonB");
    const auto current = values();
    const auto &slotA = banks.isSecond() ? banks.slotA() : current;
    const auto &slotB = banks.isSecond() ? current : banks.slotB();
    for (int i = 0; i < count; ++i)
    {
        a.setProperty(descriptors()[i].id, slotA[i], nullptr);
        c.setProperty(descriptors()[i].id, slotB[i], nullptr);
    }
    tree.removeChild(tree.getChildWithName("ComparisonA"), nullptr);
    tree.removeChild(tree.getChildWithName("ComparisonB"), nullptr);
    tree.addChild(a, -1, nullptr);
    tree.addChild(c, -1, nullptr);
    if (auto xml = tree.createXml())
        copyXmlToBinary(*xml, b);
}
bool ClipProcessor::restoreState(const void *data, int bytes)
{
    if (bytes < 1 || bytes > 1024 * 1024)
        return false;
    auto xml = getXmlFromBinary(data, bytes);
    if (!xml || !xml->hasTagName("ADIClip"))
        return false;
    auto tree = juce::ValueTree::fromXml(*xml);
    if (!tree.isValid())
        return false;
    for (int i = 0; i < count; ++i)
    {
        auto child = tree.getChildWithProperty("id", descriptors()[i].id);
        if (!child.isValid())
            return false;
        const float v = (float)child["value"];
        const auto &d = descriptors()[i];
        if (!std::isfinite(v) || v < d.min || v > d.max)
            return false;
    }
    auto readSlot = [&](const char *name, Values &slot)
    {
        auto c = tree.getChildWithName(name);
        for (int i = 0; i < count; ++i)
        {
            float v = (float)c.getProperty(descriptors()[i].id, descriptors()[i].initial);
            const auto &d = descriptors()[i];
            slot[i] = std::isfinite(v) ? juce::jlimit(d.min, d.max, v) : d.initial;
        }
    };
    Values restoredA = defaults(), restoredB = defaults();
    readSlot("ComparisonA", restoredA);
    readSlot("ComparisonB", restoredB);
    historyEnabled = (bool)tree.getProperty("history", true);
    displayMode=juce::jlimit(0,4,int(tree.getProperty("displayMode",0)));
    displayScale=juce::jlimit(0,6,int(tree.getProperty("displayScale",2)));
    tipsEnabled = (bool)tree.getProperty("tips", true);
    banks.restore(restoredA, restoredB, (bool)tree.getProperty("comparison", false));
    editorSize = {juce::jlimit(780, 2000, (int)tree.getProperty("width", 1080)),
                  juce::jlimit(428, 1400, (int)tree.getProperty("height", 720))};
    state.replaceState(tree);
    setPlaybackCeiling(static_cast<bool>(tree.getProperty("automaticPlayback", false)));
    undo.clearUndoHistory();
    resetPending.store(true);
    return true;
}
bool ClipProcessor::savePreset(const juce::File &f)
{
    juce::MemoryBlock b;
    getStateInformation(b);
    return f.replaceWithData(b.getData(), b.getSize());
}
bool ClipProcessor::loadPreset(const juce::File &f)
{
    juce::MemoryBlock b;
    if (!f.loadFileAsData(b) || b.getSize() > 1024 * 1024)
        return false;
    auto xml = getXmlFromBinary(b.getData(), (int)b.getSize());
    if (!xml || !xml->hasTagName("ADIClip"))
        return false;
    auto tree = juce::ValueTree::fromXml(*xml);
    for (const auto &d : descriptors())
    {
        auto c = tree.getChildWithProperty("id", d.id);
        const float v = (float)c["value"];
        if (!c.isValid() || !std::isfinite(v) || v < d.min || v > d.max)
            return false;
    }
    setStateInformation(b.getData(), (int)b.getSize());
    return true;
}
juce::AudioProcessorEditor *ClipProcessor::createEditor()
{
    return new ClipEditor(*this);
}
juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter()
{
    return new ClipProcessor;
}
