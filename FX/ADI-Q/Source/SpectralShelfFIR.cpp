#include "SpectralShelfFIR.h"
#include <cassert>

namespace adi_q::spectral_internal
{
namespace
{
int fftOrder(int size) noexcept { return static_cast<int>(std::bit_width(static_cast<unsigned>(size)) - 1); }
float hann(int index, int length) noexcept
{
    return static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * index / length));
}
}

SpectralShelfFIR::SpectralShelfFIR(double deviceRate, double internalRate, SpectralDynamics::Resolution resolution,
                                   int bandCapacity, bool quarterClock)
    : hostRate(deviceRate), workingRate(internalRate),
      hop(quarterClock ? 128 : 512), workFrames(hop / 2), partitionBins(hop + 1),
      keySize(resolution == SpectralDynamics::Resolution::Low ? hop * 2 : hop * 4),
      keyPeriod(resolution == SpectralDynamics::Resolution::Low ? 1 : 2),
      impulseSize((8 * hop) << static_cast<int>(resolution)), partitions(impulseSize / hop),
      keyRingSize(keySize + impulseSize / 2 - hop * keyPeriod),
      scheduleMask(!quarterClock && resolution != SpectralDynamics::Resolution::High ? 1 : 0),
      jobsPerTick(quarterClock ? (resolution == SpectralDynamics::Resolution::High ? 4 : 2) : 1),
      keyFFT(fftOrder(keySize)), designFFT(fftOrder(impulseSize)), partitionFFT(fftOrder(2 * hop)),
      bands(static_cast<std::size_t>(std::clamp(bandCapacity, 1, static_cast<int>(SpectralDynamics::bandCount)))),
      endpointDb(impulseSize / 2 + 1), baseDb(impulseSize / 2 + 1),
      keyWindow(keySize), keyPower(keySize / 2 + 1), buffer(std::max(keySize, 2 * hop)),
      impulse(impulseSize), taper(impulseSize), keyBins(keySize / 2 + 1), response(impulseSize / 2 + 1),
      sum(partitionBins)
{
    for (int i = 0; i < keySize; ++i) keyWindow[i] = hann(i, keySize);
    for (int i = 0; i < impulseSize; ++i) taper[i] = hann(i, impulseSize);
    for (std::size_t i = 0; i < displayBins.size(); ++i)
    {
        const auto index = std::lround(SpectralDynamics::displayFrequency(i, deviceRate) * impulseSize / workingRate);
        displayBins[i] = index > impulseSize / 2 ? -1 : static_cast<int>(index);
    }
    for (auto& slot : bands) slot.plan.prepare(keySize / 2 + 1, impulseSize / 2 + 1);
    filters.resize(partitions, Aligned<Complex>(partitionBins));
    previousFilters = filters;
    for (int c = 0; c < 2; ++c)
    {
        inputRing[c].resize(2 * hop);
        sourceFrame[c].resize(2 * hop);
        keyRing[c].resize(keyRingSize);
        keyFrame[c].resize(keySize);
        result[c].resize(hop);
        previousResult[c].resize(hop);
        future[c].resize(2 * hop);
        sources[c].resize(partitions, Aligned<Complex>(partitionBins));
    }
}

void SpectralShelfFIR::setBand(const SpectralDynamics::Band& settings, float attack, float release) noexcept
{
    const BandSettings single {settings, attack, release, 0};
    setBands(std::span(&single, 1));
}

bool SpectralShelfFIR::setBands(std::span<const BandSettings> settings) noexcept
{
    if (settings.size() > bands.size()) return false;
    std::array<bool, SpectralDynamics::bandCount> reserved {};
    std::array<int, SpectralDynamics::bandCount> slotIndices;
    slotIndices.fill(-1);
    for (std::size_t i = 0; i < settings.size(); ++i)
    {
        for (std::size_t j = 0; j < i; ++j)
            if (settings[i].id == settings[j].id) return false;
        for (std::size_t j = 0; j < bands.size(); ++j)
            if (bands[j].active && bands[j].current.id == settings[i].id)
            {
                slotIndices[i] = static_cast<int>(j);
                reserved[j] = true;
                break;
            }
    }
    dirty |= static_cast<int>(settings.size()) != activeBands;
    for (std::size_t i = 0; i < settings.size(); ++i)
    {
        if (slotIndices[i] < 0)
        {
            const auto freeSlot = std::find(reserved.begin(), reserved.end(), false);
            slotIndices[i] = static_cast<int>(freeSlot - reserved.begin());
            *freeSlot = true;
        }
        auto& slot = bands[static_cast<std::size_t>(slotIndices[i])];
        activeSlots[i] = &slot;
        const auto& value = settings[i];
        const auto& incoming = value.band;
        const auto& previous = slot.current.band;
        const bool resetEnvelope = !slot.active
            || value.id != slot.current.id || previous.routing != incoming.routing
            || previous.externalSidechain != incoming.externalSidechain;
        if (resetEnvelope) slot.plan.reset();
        const bool shapeChanged = resetEnvelope || previous.shape != incoming.shape || previous.order != incoming.order
            || previous.frequencyHz != incoming.frequencyHz || previous.q != incoming.q || previous.density != incoming.density
            || previous.rangeDb != incoming.rangeDb || previous.staticGainDb != incoming.staticGainDb
            || previous.tiltDbPerOctave != incoming.tiltDbPerOctave;
        if (shapeChanged)
        {
            slot.plan.configure(incoming, hostRate, workingRate, keySize, impulseSize, value.attack, value.release,
                                hop, endpointDb, baseDb);
            dirty = true;
        }
        else
        {
            if (previous.thresholdDb != incoming.thresholdDb) slot.plan.setThreshold(incoming.thresholdDb);
            if (slot.current.attack != value.attack || slot.current.release != value.release)
                slot.plan.setTimes(workingRate, value.attack, value.release, hop);
        }
        slot.current = value;
    }
    for (std::size_t i = 0; i < bands.size(); ++i) bands[i].active = reserved[i];
    activeBands = static_cast<int>(settings.size());
    return true;
}

void SpectralShelfFIR::reset() noexcept
{
    for (auto& slot : bands) slot.plan.reset();
    for (auto* bank : { &inputRing, &keyRing, &future })
        for (auto& values : *bank) std::fill(values.begin(), values.end(), 0.0f);
    for (auto* bank : { &filters, &previousFilters })
        for (auto& bins : *bank) std::fill(bins.begin(), bins.end(), Complex {});
    for (auto& ring : sources)
        for (auto& bins : ring) std::fill(bins.begin(), bins.end(), Complex {});
    clock = 0;
    ++publishedFrames;
    write = keyWrite = cursor = 0;
    job = Job::idle;
    dirty = true;
}

void SpectralShelfFIR::addDisplay(std::array<float, SpectralDynamics::displayBinCount>& curve,
                                   std::array<float, SpectralDynamics::bandCount>& peaks) const noexcept
{
    for (int bandIndex = 0; bandIndex < activeBands; ++bandIndex)
    {
        const auto& slot = *activeSlots[static_cast<std::size_t>(bandIndex)];
        float peak = 0.0f;
        for (std::size_t i = 0; i < displayBins.size(); ++i)
        {
            if (displayBins[i] < 0) continue;
            const auto change = slot.plan.changeDbAt(displayBins[i]);
            curve[i] += change;
            if (std::abs(change) > std::abs(peak)) peak = change;
        }
        if (slot.current.id >= 0 && static_cast<std::size_t>(slot.current.id) < peaks.size())
            peaks[static_cast<std::size_t>(slot.current.id)] = peak;
    }
}

std::array<float, 2> SpectralShelfFIR::process(const std::array<float, 2>& input,
                                               const std::array<float, 2>& key) noexcept
{
    const int at = static_cast<int>(clock & (2 * hop - 1));
    std::array<float, 2> output;
    for (int c = 0; c < 2; ++c)
    {
        output[c] = future[c][at];
        future[c][at] = 0.0f;
        inputRing[c][hop + write] = input[c];
        keyRing[c][keyWrite] = key[c];
    }
    ++clock;
    if (++keyWrite == keyRingSize) keyWrite = 0;
    if (job != Job::idle && (clock & scheduleMask) == 0)
        for (int tick = 0; tick < jobsPerTick && job != Job::idle; ++tick) runJob();
    if (++write == hop)
    {
        write = 0;
        startPartition();
    }
    return output;
}

void SpectralShelfFIR::startPartition() noexcept
{
    assert(job == Job::idle);
    needsDetection = ((clock - impulseSize / 2 - hop) / hop) % keyPeriod == 0;
    publishAt = static_cast<int>((clock + workFrames) & (2 * hop - 1));
    for (int c = 0; c < 2; ++c)
    {
        if (needsDetection)
        {
            const int first = std::min(keySize, keyRingSize - keyWrite);
            for (int i = 0; i < first; ++i) keyFrame[c][i] = keyRing[c][keyWrite + i] * keyWindow[i];
            for (int i = first; i < keySize; ++i) keyFrame[c][i] = keyRing[c][i - first] * keyWindow[i];
        }
        std::copy_n(inputRing[c].data(), 2 * hop, sourceFrame[c].data());
        std::copy_n(inputRing[c].data() + hop, hop, inputRing[c].data());
    }
    job = needsDetection ? Job::key : Job::envelope;
    channel = part = section = 0;
}

void SpectralShelfFIR::transformKeyChannel() noexcept
{
    keyFFT.forward(keyFrame[channel].data(), keyBins.data());
    const float amplitude = 4.0f / keySize;
    const float scale = amplitude * amplitude;
    for (std::size_t i = 0; i < keyBins.size(); ++i)
    {
        const auto value = std::norm(keyBins[i]) * scale;
        keyPower[i] = channel == 0 ? value : std::max(keyPower[i], value);
    }
    if (++channel == 2) { channel = 0; job = Job::envelope; }
}

void SpectralShelfFIR::windowImpulse() noexcept
{
    const int radius = impulseSize / 2;
    const float scale = 4.0f / impulseSize;
    const int begin = section * radius;
    const auto* window = taper.data() + (section == 0 ? radius : 0);
    auto* samples = impulse.data() + begin;
    for (int i = 0; i < radius; ++i) samples[i] *= window[i] * scale;
    if (++section == 2) { part = 0; job = Job::partition; }
}

void SpectralShelfFIR::transformPartition() noexcept
{
    const int offset = (part * hop + impulseSize / 2) % impulseSize;
    std::copy_n(impulse.data() + offset, hop, buffer.data());
    std::fill(buffer.begin() + hop, buffer.begin() + 2 * hop, 0.0f);
    partitionFFT.forward(buffer.data(), filters[part].data());
    if (++part == partitions) { part = 0; job = Job::input; }
}

void SpectralShelfFIR::sumPartition() noexcept
{
    if (part == 0) std::fill(sum.begin(), sum.end(), Complex {});
    const int delayBin = (partitions + cursor - part) % partitions;
    const auto& signal = sources[channel][delayBin];
    const auto& responseBins = oldFilter ? previousFilters[part] : filters[part];
    for (int i = 0; i < partitionBins; ++i) sum[i] += signal[i] * responseBins[i];
    if (++part == partitions) { part = 0; job = Job::output; }
}

void SpectralShelfFIR::finishOutput() noexcept
{
    partitionFFT.backward(sum.data(), buffer.data());
    if (oldFilter)
    {
        std::copy_n(buffer.data() + hop, hop, previousResult[channel].data());
        oldFilter = false;
        job = Job::sum;
        return;
    }
    for (int i = 0; i < hop; ++i)
    {
        const float next = buffer[hop + i];
        const float old = previousResult[channel][i];
        const float value = ramp ? old + (next - old) * (static_cast<float>(i) / hop) : next;
        result[channel][i] = value / (2 * hop);
    }
    if (++channel == 2) { channel = 0; job = Job::publish; }
    else job = Job::input;
}

void SpectralShelfFIR::runJob() noexcept
{
    switch (job)
    {
        case Job::idle: break;
        case Job::key: transformKeyChannel(); break;
        case Job::envelope:
            ramp = dirty;
            for (int i = 0; i < activeBands; ++i)
            {
                auto& plan = activeSlots[static_cast<std::size_t>(i)]->plan;
                if (needsDetection) plan.detect(keyPower);
                ramp |= plan.advance();
            }
            dirty = false;
            if (ramp) filters.swap(previousFilters);
            job = ramp ? Job::curve : Job::input;
            break;
        case Job::curve:
            if (activeBands == 1)
            {
                const auto& plan = activeSlots.front()->plan;
                for (int i = 0; i <= impulseSize / 2; ++i) response[i] = Complex(plan.gainAt(i) - 1.0f, 0.0f);
            }
            else
            {
                for (int i = 0; i <= impulseSize / 2; ++i)
                {
                    float gain = 1.0f;
                    for (int b = 0; b < activeBands; ++b)
                        gain *= activeSlots[static_cast<std::size_t>(b)]->plan.gainAt(i);
                    response[i] = Complex(gain - 1.0f, 0.0f);
                }
            }
            job = Job::inverse;
            break;
        case Job::inverse:
            designFFT.backward(response.data(), impulse.data());
            section = 0;
            job = Job::taper;
            break;
        case Job::taper: windowImpulse(); break;
        case Job::partition: transformPartition(); break;
        case Job::input:
            partitionFFT.forward(sourceFrame[channel].data(), sources[channel][cursor].data());
            oldFilter = ramp;
            part = 0;
            job = Job::sum;
            break;
        case Job::sum: sumPartition(); break;
        case Job::output: finishOutput(); break;
        case Job::publish:
            if (ramp) ++publishedFrames;
            for (int c = 0; c < 2; ++c)
            {
                const int first = std::min(hop, 2 * hop - publishAt);
                std::copy_n(result[c].data(), first, future[c].data() + publishAt);
                std::copy_n(result[c].data() + first, hop - first, future[c].data());
            }
            cursor = (cursor + 1) % partitions;
            job = Job::idle;
            break;
    }
}
}
