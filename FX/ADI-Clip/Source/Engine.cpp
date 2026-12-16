#include "Engine.h"
namespace adiclip
{
void ColourStage::prepare(double sr, int channels)
{
    shapes::prepareState(state, sr, channels);
}
void ColourStage::reset() noexcept
{
    shapes::resetState(state);
}
void ColourStage::process(juce::dsp::AudioBlock<float> b, int m, float s, float thresholdDb, bool multi) noexcept
{
    const auto extent = b.findMinAndMax();
    inputPeak = juce::jmax(std::abs(extent.getStart()), std::abs(extent.getEnd()));
    shapes::Settings settings;
    settings.softenPercent = s;
    settings.thresholdDb = thresholdDb;
    settings.thresholdGain = juce::Decibels::decibelsToGain(thresholdDb, -1000.f);
    settings.fourBand = multi;
    settings.sampleRate = state.sampleRate;
    std::array<float *, shapes::maxChannels> pointers{};
    const int channels = juce::jmin(static_cast<int>(b.getNumChannels()), shapes::maxChannels);
    for (int ch = 0; ch < channels; ++ch)
        pointers[static_cast<size_t>(ch)] = b.getChannelPointer(static_cast<size_t>(ch));
    shapes::shapeBlock(juce::jlimit(0, shapes::modeCount - 1, m), pointers.data(), channels,
                       static_cast<int>(b.getNumSamples()), settings, state);
}
namespace
{
std::array<float *, routing::maxChannels> writePointers(juce::dsp::AudioBlock<float> block) noexcept
{
    std::array<float *, routing::maxChannels> p{};
    const auto channels = juce::jmin(block.getNumChannels(), static_cast<size_t>(routing::maxChannels));
    for (size_t ch = 0; ch < channels; ++ch)
        p[ch] = block.getChannelPointer(ch);
    return p;
}
std::array<const float *, routing::maxChannels> readPointers(const juce::AudioBuffer<float> &buffer) noexcept
{
    std::array<const float *, routing::maxChannels> p{};
    const int channels = juce::jmin(buffer.getNumChannels(), routing::maxChannels);
    for (int ch = 0; ch < channels; ++ch)
        p[static_cast<size_t>(ch)] = buffer.getReadPointer(ch);
    return p;
}
} // namespace
void Bank::prepare(double sr, int maximum, int exponent, bool offline, int channels)
{
    rate = sr;
    highRate = sr * (1 << exponent);
    const int highBlock = maximum * (1 << exponent);
    // JUCE's stock dsp::Oversampling, built by its own constructor: half-band
    // equiripple FIR stages, the library's maximum-quality preset for export
    // and its normal preset for real-time playback, integer latency. The
    // constructor stops at 16x, so 32x adds a fifth stage with the same
    // constructor's per-stage rule (juce_Oversampling.cpp, stage n = 4).
    using Oversampler = juce::dsp::Oversampling<float>;
    const int stockStages = juce::jmin(exponent, 4);
    oversampler = std::make_unique<Oversampler>((size_t)channels, (size_t)stockStages,
                                                Oversampler::filterHalfBandFIREquiripple, offline, true);
    for (int stage = stockStages; stage < exponent; ++stage)
    {
        const auto n = static_cast<float>(stage);
        oversampler->addOversamplingStage(Oversampler::filterHalfBandFIREquiripple, offline ? .10f : .12f,
                                          (offline ? -90.f : -70.f) + (offline ? 10.f : 8.f) * n,
                                          offline ? .12f : .15f,
                                          (offline ? -75.f : -60.f) + (offline ? 10.f : 8.f) * n);
    }
    oversampler->initProcessing((size_t)maximum);
    latencySamples = (int)std::lround(oversampler->getLatencyInSamples());
    for (auto &b : bands)
        b.setSize(channels, highBlock);
    beforeShaping.setSize(channels, highBlock);
    bandDry.setSize(channels, highBlock);
    dry.setSize(channels, maximum);
    dryRing.setSize(channels, juce::jmax(1, latencySamples));
    dryRing.clear();
    dryRingPosition = 0;
    routing::prepare(routes, rate, highRate, channels);
    full.prepare(highRate, channels);
    for (auto &c : colour)
        c.prepare(highRate, channels);
    inputGain.reset(highRate, .01);
    outputGain.reset(rate, .01);
}
void Bank::reset(const Values &v)
{
    oversampler->reset();
    full.reset();
    for (auto &c : colour)
        c.reset();
    routing::reset(routes);
    routing::setCrossovers(routes, v[low], v[mid], v[high]);
    dryRing.clear();
    dryRingPosition = 0;
    inputGain.reset(highRate, .01);
    outputGain.reset(rate, .01);
}
History Bank::history() const noexcept
{
    return {{full.state, colour[0].state, colour[1].state, colour[2].state, colour[3].state}, routes};
}
void Bank::adoptHistory(const History &h) noexcept
{
    shapes::carryHistory(h.shapes[0], full.state);
    for (size_t b = 0; b < 4; ++b)
        shapes::carryHistory(h.shapes[b + 1], colour[b].state);
    routing::carryHistory(h.routing, routes);
}
void Bank::delayDry(int channels, int samples) noexcept
{
    if (latencySamples == 0)
        return;
    int position = dryRingPosition;
    for (int ch = 0; ch < channels; ++ch)
    {
        auto *ring = dryRing.getWritePointer(ch);
        auto *d = dry.getWritePointer(ch);
        position = dryRingPosition;
        for (int i = 0; i < samples; ++i)
        {
            const float delayed = ring[position];
            ring[position] = d[i];
            d[i] = delayed;
            if (++position == latencySamples)
                position = 0;
        }
    }
    dryRingPosition = position;
}
void Bank::process(juce::AudioBuffer<float> &buffer, const Values &v, bool forceBypass)
{
    clippedDb = 0;
    auto block = juce::dsp::AudioBlock<float>(buffer);
    const int hostSamples = (int)block.getNumSamples();
    const int hostChannels = juce::jmin((int)block.getNumChannels(), dry.getNumChannels());
    for (int ch = 0; ch < hostChannels; ++ch)
        dry.copyFrom(ch, 0, buffer, ch, 0, hostSamples);
    delayDry(hostChannels, hostSamples);

    routing::OutputSettings out;
    out.mixPercent = v[mix];
    out.delta = v[delta] > .5f;
    out.bypassed = forceBypass || v[bypass] > .5f;
    out.guardOn = v[guard] > .5f;
    out.ceilingDb = v[ceiling];

    auto up = oversampler->processSamplesUp(block);
    const int n = (int)up.getNumSamples();
    const auto channels = juce::jmin(up.getNumChannels(), static_cast<size_t>(routing::maxChannels));
    if (channels == 2)
        routing::stereoBeforeShaping(v[midSide], up.getChannelPointer(0), up.getChannelPointer(1), n, routes);
    const float in = juce::Decibels::decibelsToGain(v[input]);
    inputGain.setTargetValue(in);
    outputGain.setTargetValue(juce::Decibels::decibelsToGain(v[output]));
    if (v[multi] > .5f)
    {
        routing::setCrossovers(routes, v[low], v[mid], v[high]);
        bool anySolo = false;
        for (int b = 0; b < 4; ++b)
            anySolo |= v[solo + b] > .5f;
        const auto source = writePointers(up);
        std::array<std::array<float *, routing::maxChannels>, routing::bandCount> bandChannels{};
        std::array<float *const *, routing::bandCount> bandPointers{};
        for (size_t b = 0; b < 4; ++b)
        {
            for (size_t ch = 0; ch < channels; ++ch)
                bandChannels[b][ch] = bands[b].getWritePointer((int)ch);
            bandPointers[b] = bandChannels[b].data();
        }
        routing::splitBands(source.data(), bandPointers.data(), (int)channels, n, routes);
        for (size_t ch = 0; ch < channels; ++ch)
            beforeShaping.clear((int)ch, 0, n);
        for (int b = 0; b < 4; ++b)
        {
            auto band = juce::dsp::AudioBlock<float>(bands[b])
                            .getSubsetChannelBlock(0, channels)
                            .getSubBlock(0, (size_t)n);
            if (v[bandBypass + b] < .5f)
            {
                for (size_t ch = 0; ch < channels; ++ch)
                    bandDry.copyFrom((int)ch, 0, bands[b], (int)ch, 0, n);
                const float bandGain = juce::Decibels::decibelsToGain(v[bandInput + b]) * in;
                if (bandGain != 1)
                    band.multiplyBy(bandGain);
                // Routing (see afterShaping in ClipRouting.h): in four-band
                // mode the pack's Delta is the summed output minus the bands as
                // split, before any input gain (4b_delta_in+12), so the band is
                // added here as split, not after its gains.
                for (size_t ch = 0; ch < channels; ++ch)
                    beforeShaping.addFrom((int)ch, 0, bandDry, (int)ch, 0, n);
                colour[b].process(band, (int)v[bandMode + b], v[bandSoften + b], 0.f, true);
                clippedDb = juce::jmax(clippedDb, juce::Decibels::gainToDecibels(colour[b].inputPeak));
                if (v[bandOutput + b] != 0)
                    band.multiplyBy(juce::Decibels::decibelsToGain(v[bandOutput + b]));
                const auto dryBand = readPointers(bandDry);
                routing::blendBand(b, v[bandMix + b], dryBand.data(), bandChannels[(size_t)b].data(),
                                   (int)channels, n, routes);
            }
            else
                for (size_t ch = 0; ch < channels; ++ch)
                    beforeShaping.addFrom((int)ch, 0, bands[b], (int)ch, 0, n);
            if (anySolo && v[solo + b] < .5f)
                band.clear();
        }
        for (size_t ch = 0; ch < channels; ++ch)
        {
            auto *p = up.getChannelPointer(ch);
            for (int i = 0; i < n; ++i)
                p[i] = ((bands[0].getSample((int)ch, i) + bands[1].getSample((int)ch, i)) +
                        bands[2].getSample((int)ch, i)) +
                       bands[3].getSample((int)ch, i);
        }
    }
    else
    {
        up.multiplyBy(inputGain);
        for (size_t ch = 0; ch < channels; ++ch)
            juce::FloatVectorOperations::copy(beforeShaping.getWritePointer((int)ch), up.getChannelPointer(ch), n);
        full.process(up, (int)v[mode], v[soften], v[threshold], false);
        clippedDb = juce::jmax(0.f, juce::Decibels::gainToDecibels(full.inputPeak) - v[threshold]);
    }
    if (channels == 2)
        routing::stereoAfterShaping(v[midSide], up.getChannelPointer(0), up.getChannelPointer(1), n, routes);
    {
        const auto before = readPointers(beforeShaping);
        const auto shaped = writePointers(up);
        routing::afterShaping(out, before.data(), shaped.data(), (int)channels, n, routes);
    }
    oversampler->processSamplesDown(block);
    block.multiplyBy(outputGain);
    {
        const auto delayed = readPointers(dry);
        const auto processed = writePointers(block);
        routing::finishOutput(out, delayed.data(), processed.data(), juce::jmin(hostChannels, routing::maxChannels),
                              hostSamples, routes);
    }
}
void Engine::prepare(double sr, int maximum, const Values &v, bool exportMode, int channels)
{
    // A host re-prepare changes buffers and filters, not the processing history.
    // Unused quality banks must not reintroduce their initial shaper history or gains.
    const auto history = banks[active].history();
    hostRate.store(sr, std::memory_order_relaxed);
    maximumBlock = juce::jmax(32, maximum);
    for (int i = 0; i < 12; ++i)
    {
        banks[i].prepare(sr, maximumBlock, i % 6, i >= 6, channels);
        reportedLatency[static_cast<std::size_t>(i)].store(banks[i].latency(), std::memory_order_relaxed);
        banks[i].reset(v);
        if (hasProcessed)
        {
            banks[i].adoptHistory(history);
            banks[i].settleGain(v);
        }
    }
    active = bankFor(v, exportMode);
}
void Engine::reset(const Values &v)
{
    for (auto &b : banks)
        b.reset(v);
}
int Engine::select(const Values &v, bool exportMode)
{
    const int next = bankFor(v, exportMode);
    if (next != active)
    {
        const auto h = banks[active].history();
        banks[next].reset(v);
        banks[next].adoptHistory(h);
        banks[next].settleGain(v);
        active = next;
    }
    return latency();
}
void Engine::process(juce::AudioBuffer<float> &b, const Values &v, bool forceBypass)
{
    banks[active].process(b, v, forceBypass);
    hasProcessed = true;
}
} // namespace adiclip
