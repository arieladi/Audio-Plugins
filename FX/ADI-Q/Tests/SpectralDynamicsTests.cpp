#include "SpectralDynamics.h"
#include "SpectralMagnitude.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

#include "../Source/SpectrumRate.h"

namespace
{
using Audio = std::array<std::vector<double>, 2>;
using Bands = std::array<SpectralDynamics::Band, SpectralDynamics::bandCount>;

double mathematicalMagnitude(const SpectralDynamics::Band& band, double, double frequency, double gainDb,
                             bool boundStatic = true)
{
    const auto amplitude = std::pow(10.0, gainDb / 40.0);
    const std::complex<double> point(0.0, frequency / band.frequencyHz);
    std::complex<double> numerator, denominator;
    if (band.shape == SpectralDynamics::Shape::Bell)
    {
        const auto damping = point / (band.q / std::numbers::sqrt2);
        const auto common = 1.0 + point * point;
        numerator = common + amplitude * damping;
        denominator = common + damping / amplitude;
    }
    else
    {
        // The displayed shelf Q spans 0.025 to 40 as prototype Q spans 0.125 to 4.
        const auto progress = std::log(static_cast<double>(band.q) / 0.025) / std::log(40.0 / 0.025);
        const auto quality = 0.125 * std::pow(32.0, progress);
        const auto damping = std::sqrt(amplitude);
        const auto squared = point * point;
        if (band.shape == SpectralDynamics::Shape::LowShelf)
        {
            numerator = squared + damping * point / quality + amplitude;
            denominator = squared + point / (damping * quality) + 1.0 / amplitude;
        }
        else
        {
            numerator = 1.0 + damping * point / quality + amplitude * squared;
            denominator = 1.0 + point / (damping * quality) + squared / amplitude;
        }
    }
    const auto magnitude = 20.0 * std::log10(std::abs(numerator / denominator));
    return boundStatic ? std::clamp(magnitude, -36.0, 36.0) : magnitude;
}

double fullReductionDb(const SpectralDynamics::Band& band, double sampleRate, double frequency, double range)
{
    const double base = mathematicalMagnitude(band, sampleRate, frequency, band.staticGainDb, false);
    const double target = mathematicalMagnitude(band, sampleRate, frequency, band.staticGainDb + range, false);
    if (range == 0.0)
        return 0.0;
    const auto detuning = frequency > 0 ? frequency / band.frequencyHz - band.frequencyHz / frequency
                                          : -std::numeric_limits<double>::infinity();
    const auto isBell = band.shape == SpectralDynamics::Shape::Bell;
    if (isBell && std::abs(band.q * detuning) >= 2.0 * std::numbers::sqrt2)
        return 0.0;
    if (!isBell)
    {
        const auto progress = std::log(static_cast<double>(band.q) / 0.025) / std::log(1600.0);
        const auto shelfQ = 0.125 * std::pow(32.0, progress);
        const auto towardsStopBand = band.shape == SpectralDynamics::Shape::LowShelf ? detuning : -detuning;
        if (shelfQ * towardsStopBand >= 1.0)
            return 0.0;
    }
    const double fraction = std::clamp(std::abs((target - base) / range), 0.0, 1.0);
    const double mix = std::lerp(1.0, std::pow(10.0, -std::abs(range) / 20.0), fraction);
    return std::copysign(-20.0 * std::log10(mix), target - base);
}

void requireSpectral(bool condition, const std::string& message)
{
    if (!condition)
        throw std::runtime_error("Spectral dynamics: " + message);
}

void bellAmplitudeTaper()
{
    constexpr std::array<float, 9> fractions { 0.0f, 0.1f, 0.3f, 0.5f, 0.7f, 0.85f, 0.92f, 0.98f, 1.0f };
    std::array<float, fractions.size()> base {}, target {};
    for (const float range : { -60.0f, -6.0f, -0.001f, 0.001f, 6.0f, 60.0f })
    {
        for (std::size_t bin = 0; bin < target.size(); ++bin)
            target[bin] = fractions[bin] * range;
        adi_q::spectral_internal::reductionWeights<false>(target.data(), base.data(), static_cast<int>(target.size()), range);
        for (std::size_t bin = 0; bin < target.size(); ++bin)
        {
            const auto ratio = std::lerp(1.0, std::pow(10.0, -std::abs(range) / 20.0), static_cast<double>(fractions[bin]));
            const auto expected = -20.0 * std::log10(ratio);
            requireSpectral(std::abs(std::abs(range) * target[bin] - expected) < 0.0005,
                "bell reduction missed the amplitude-weighted endpoint");
        }
    }
}

void vectorDetectorConversionOracle()
{
    std::array<float, 1057> powers {}, generated {};
    for (std::size_t index = 0; index < powers.size(); ++index)
        powers[index] = static_cast<float>(std::pow(10.0, -40.0 + 70.0 * static_cast<double>(index) / (powers.size() - 1)));
    powers[0] = 0.0f;
    powers[1] = std::numeric_limits<float>::denorm_min();
    powers[2] = -1.0f;
    powers[3] = std::numeric_limits<float>::max();
    powers[4] = 1.0e-20f;
    auto maximumError = 0.0;
    for (const auto count : { 0, 1, 2, 3, 4, 7, 31, 1057 })
    {
        generated = powers;
        adi_q::spectral_internal::powerToDecibels(generated.data(), count);
        for (std::size_t index = 0; index < generated.size(); ++index)
        {
            if (index >= static_cast<std::size_t>(count))
                requireSpectral(generated[index] == powers[index], "detector conversion exceeded its requested span");
            else
            {
                const auto expected = 10.0f * std::log10(std::max(powers[index], 1.0e-20f));
                const auto error = std::abs(static_cast<double>(generated[index]) - expected);
                maximumError = std::max(maximumError, error);
                requireSpectral(std::isfinite(generated[index]) && error < 3.5e-5,
                    "vector detector dB conversion changed the scalar power law: " + std::to_string(error));
            }
        }
    }
    std::cout << "Spectral detector conversion maximum dB error=" << maximumError << '\n';
}

void spectralBellResponseOracle()
{
    std::array<float, 519> result {};
    for (const auto rate : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0, 352800.0, 384000.0, 705600.0, 768000.0 })
        for (const auto centre : { 10.0f, 137.0f, 1250.0f, 12500.0f, 160000.0f })
            for (const auto q : { 0.025f, 0.7071f, 4.0f, 40.0f })
                for (const auto gain : { -90.0f, -30.0f, 0.0f, 12.0f, 90.0f })
                {
                    SpectralDynamics::Band band;
                    band.frequencyHz = centre;
                    band.q = q;
                    band.staticGainDb = gain;
                    const auto spacing = rate / 1024.0;
                    result.fill(123.0f);
                    constexpr int count = 517;
                    adi_q::spectral_internal::BellMagnitude(band).writeBins(spacing, result.data(), count);
                    for (int bin = 0; bin < count; ++bin)
                    {
                        const auto expected = mathematicalMagnitude(band, rate, bin * spacing, gain, false);
                        const auto actual = result[static_cast<std::size_t>(bin)];
                        requireSpectral(std::isfinite(actual) && std::abs(expected - actual) < 0.0005,
                            "spectral bell differs from its continuous transfer at a physical frequency");
                    }
                    requireSpectral(result[count] == 123.0f, "spectral bell overran a partial output span");
                }
}

void vectorMagnitudeOracle()
{
    std::array<float, 519> generated {};
    double maximumError = 0.0;
    for (const auto rate : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0, 352800.0, 384000.0, 705600.0, 768000.0 })
        for (const auto shape : { SpectralDynamics::Shape::LowShelf, SpectralDynamics::Shape::HighShelf })
            for (const auto centre : { 10.0f, 137.0f, 1250.0f, 12500.0f, 160000.0f })
                for (const auto q : { 0.025f, 0.7071f, 1.0f, 4.0f, 40.0f })
                    for (const auto gainDb : { -90.0f, -30.0f, -12.0f, 0.0f, 12.0f, 30.0f, 90.0f })
                    {
                        SpectralDynamics::Band band;
                        band.shape = shape;
                        band.frequencyHz = centre;
                        band.q = q;
                        band.staticGainDb = gainDb;
                        const adi_q::spectral_internal::ShelfMagnitude response(band);
                        const auto spacing = rate / 1024.0;
                        generated.fill(123.0f);
                        constexpr int count = 517;
                        response.writeBins(spacing, generated.data(), 0);
                        requireSpectral(generated.front() == 123.0f, "empty shelf response changed the output");
                        response.writeBins(spacing, generated.data(), count);
                        for (int bin = 0; bin < count; ++bin)
                        {
                            const auto hz = bin * spacing;
                            const auto expected = mathematicalMagnitude(band, rate, hz, gainDb, false);
                            const auto actual = generated[static_cast<std::size_t>(bin)];
                            const auto err = std::abs(actual - expected);
                            maximumError = std::max(maximumError, err);
                            requireSpectral(std::isfinite(actual) && err < 0.0001,
                                "spectral shelf differs from continuous complex amplitude");
                            requireSpectral(std::abs(actual - response.at(hz)) < 0.0001f,
                                "shelf graph and FFT bin response differ");
                        }
                        requireSpectral(generated[count] == 123.0f, "shelf response exceeded a partial group");
                    }
    std::cout << "Spectral shelf harmonic response maximum dB error=" << maximumError << '\n';
}

Audio signal(double sampleRate, int samples, bool antiphase = false)
{
    Audio audio;
    for (auto& channel : audio)
        channel.resize(static_cast<std::size_t>(samples));
    std::uint32_t noise = 731u;
    for (int sample = 0; sample < samples; ++sample)
    {
        noise = noise * 1664525u + 1013904223u;
        const auto time = static_cast<double>(sample) / sampleRate;
        const auto value = 0.12 * std::sin(2.0 * std::numbers::pi * 1000.0 * time)
            + 0.04 * std::sin(2.0 * std::numbers::pi * 7000.0 * time)
            + 0.005 * (static_cast<double>(noise) / 2147483648.0 - 1.0);
        audio[0][static_cast<std::size_t>(sample)] = value;
        audio[1][static_cast<std::size_t>(sample)] = antiphase ? -value : value;
    }
    return audio;
}

Audio render(SpectralDynamics& engine, Audio input, const std::vector<int>& partitions,
             bool bypass = false, const Audio* key = nullptr, int channels = 2)
{
    int offset = 0;
    std::size_t partition = 0;
    const auto samples = static_cast<int>(input[0].size());
    while (offset < samples)
    {
        const auto count = std::min(partitions[partition++ % partitions.size()], samples - offset);
        std::array<double*, 2> main { input[0].data() + offset, input[1].data() + offset };
        std::array<const double*, 2> side {};
        if (key != nullptr)
            side = { (*key)[0].data() + offset, (*key)[1].data() + offset };
        engine.process(main.data(), side.data(), channels, count, bypass);
        offset += count;
    }
    return input;
}

double responseDb(const Audio& input, const Audio& output, std::size_t channel,
                  double sampleRate, double frequency)
{
    const auto start = input[channel].size() / 2;
    auto inputReal = 0.0;
    auto inputImaginary = 0.0;
    auto outputReal = 0.0;
    auto outputImaginary = 0.0;
    for (auto sample = start; sample < input[channel].size(); ++sample)
    {
        const auto phase = 2.0 * std::numbers::pi * frequency * static_cast<double>(sample) / sampleRate;
        const auto cosine = std::cos(phase);
        const auto sine = std::sin(phase);
        inputReal += input[channel][sample] * cosine;
        inputImaginary += input[channel][sample] * sine;
        outputReal += output[channel][sample] * cosine;
        outputImaginary += output[channel][sample] * sine;
    }
    return 10.0 * std::log10((outputReal * outputReal + outputImaginary * outputImaginary)
        / std::max(1.0e-30, inputReal * inputReal + inputImaginary * inputImaginary));
}

void checkDelayedIdentity(const Audio& input, const Audio& output, int latency, double tolerance)
{
    for (std::size_t channel = 0; channel < 2; ++channel)
        for (std::size_t sample = 0; sample < input[channel].size(); ++sample)
        {
            const auto expected = sample >= static_cast<std::size_t>(latency)
                ? input[channel][sample - static_cast<std::size_t>(latency)] : 0.0;
            requireSpectral(std::abs(output[channel][sample] - expected) <= tolerance,
                "reconstruction or reported latency at sample " + std::to_string(sample));
        }
}

void reconstructionAndPartitions()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto resolution : { SpectralDynamics::Resolution::Low,
                                      SpectralDynamics::Resolution::Medium,
                                      SpectralDynamics::Resolution::High })
        {
            SpectralDynamics engine;
            engine.setResolution(resolution);
            engine.prepare(sampleRate, 128);
            const auto input = signal(sampleRate, static_cast<int>(sampleRate * 0.3));
            requireSpectral(engine.latencySamples() == 0, "disabled bank adds latency");
            checkDelayedIdentity(input, render(engine, input, { 0, 1, 127, 4096 }), 0, 0.0);
            Bands bands {};
            bands[0].enabled = true;
            bands[0].automaticThreshold = false;
            bands[0].thresholdDb = 12.0f;
            bands[0].tiltDbPerOctave = 0.0f;
            engine.setBands(bands);
            requireSpectral(engine.latencySamples() == engine.fftSize(), "active latency differs from FFT size");
            const auto output = render(engine, input, { 0, 1, 31, 128, 257, 2048, 4096 });
            checkDelayedIdentity(input, output, engine.latencySamples(), 4.0e-7);
            engine.reset();
            const auto fixed = render(engine, input, { 128 });
            for (std::size_t channel = 0; channel < 2; ++channel)
                for (std::size_t sample = 0; sample < input[channel].size(); ++sample)
                    requireSpectral(output[channel][sample] == fixed[channel][sample], "block partition dependence");
            engine.reset();
            checkDelayedIdentity(input, render(engine, input, { 257, 4096 }, true), engine.latencySamples(), 0.0);
            bands[0].bypassed = true;
            engine.setBands(bands);
            engine.reset();
            requireSpectral(engine.latencySamples() == engine.fftSize(), "band bypass changes latency");
            checkDelayedIdentity(input, render(engine, input, { 128, 4096 }), engine.latencySamples(), 0.0);
        }
}

void editsAtHighRateHopBoundary()
{
    constexpr double rate = 768000.0;
    SpectralDynamics engine;
    engine.prepare(rate, 513);
    const auto hop = engine.fftSize() / 4;
    const auto transition = 8 * hop;
    const auto input = signal(rate, 18 * hop);
    const auto renderChange = [&](int split, bool meter)
    {
        auto output = input;
        Bands bands {};
        bands[0].enabled = true;
        bands[0].attackMs = 0.0f;
        bands[0].density = 0.0f;
        bands[0].rangeDb = -9.0f;
        engine.reset();
        engine.setBands(bands);
        engine.setDisplayEnabled(meter);
        const auto run = [&](int begin, int end)
        {
            while (begin < end)
            {
                const int remaining = end - begin;
                const int count = remaining == 513 ? 513 : std::min(remaining, 512);
                std::array<double*, 2> channels { output[0].data() + begin, output[1].data() + begin };
                engine.process(channels.data(), nullptr, 2, count);
                begin += count;
            }
        };
        run(0, split);
        if (meter)
        {
            std::array<float, SpectralDynamics::displayBinCount> curve {};
            std::array<float, SpectralDynamics::bandCount> peaks {};
            engine.copyDisplay(curve, peaks);
            requireSpectral(peaks[0] < -1.0f, "visible gain reduction was unavailable at the hop boundary");
        }
        bands[0].frequencyHz = 7000.0f;
        bands[0].rangeDb = 5.0f;
        bands[0].staticGainDb = -3.0f;
        engine.setBands(bands);
        run(split, static_cast<int>(output[0].size()));
        return output;
    };
    // Moving the control within the same pair of analysis frames must sound
    // identical, including the overlap still owed by the preceding frame.
    const auto expected = renderChange(transition + 1, false);
    requireSpectral(renderChange(transition, false) == expected, "an edit changed the preceding audio frame");
    requireSpectral(renderChange(transition, true) == expected, "showing the display changed the boundary audio");
}

void overlappingStereoPlanes()
{
    constexpr int samples = 20003;
    const auto input = signal(48000.0, samples);
    Bands bands {};
    bands[0].enabled = true;
    bands[0].frequencyHz = 1000.0f;
    bands[0].automaticThreshold = false;
    bands[0].thresholdDb = -40.0f;
    bands[0].rangeDb = -8.0f;
    SpectralDynamics engine;
    engine.prepare(48000.0, 257);
    engine.setBands(bands);
    const auto separate = render(engine, input, { 257 });
    engine.reset();
    auto shared = input[0];
    for (int offset = 0; offset < samples; offset += 257)
    {
        double* planes[] { shared.data() + offset, shared.data() + offset };
        engine.process(planes, nullptr, 2, std::min(257, samples - offset), false);
    }
    requireSpectral(separate[0] == shared && separate[1] == shared,
                    "stereo processing changed samples when the two planes share storage");
}

void deviceSampleRates()
{
    constexpr std::array rates { 44100, 48000, 88200, 96000, 176400, 192000,
                                 352800, 384000, 705600, 768000 };
    for (std::size_t i = 0; i < rates.size(); ++i)
    {
        const double rate = rates[i];
        SpectralDynamics engine;
        engine.prepare(rate, 257);
        Bands bands {};
        bands[0].enabled = true;
        bands[0].frequencyHz = 14000.0f;
        bands[0].staticGainDb = 6.0f;
        bands[0].rangeDb = 0.0f;
        engine.setBands(bands);
        for (int resolution = 0; resolution < 3; ++resolution)
        {
            engine.setResolution(static_cast<SpectralDynamics::Resolution>(resolution));
            const int expected = (1024 << (i / 2)) << resolution;
            requireSpectral(engine.latencySamples() == expected, "spectral window duration at " + std::to_string(rates[i]));
        }
        constexpr std::array frequencies { 5000.0f, 14000.0f, 18000.0f };
        std::array<float, frequencies.size()> response {};
        SpectralDynamics::calculateStaticResponse(bands[0], rate, frequencies.data(), response.data(),
                                                  static_cast<int>(frequencies.size()));
        for (std::size_t j = 0; j < frequencies.size(); ++j)
        {
            const double expected = mathematicalMagnitude(bands[0], rate, frequencies[j], bands[0].staticGainDb);
            requireSpectral(std::abs(response[j] - expected) < .0001,
                            "spectral graph uses the wrong rate at " + std::to_string(rates[i]));
        }
    }
}

void smallerClockAndDeferredBands()
{
    constexpr auto high = SpectralDynamics::Resolution::High;
    constexpr auto low = SpectralDynamics::Resolution::Low;
    constexpr double nextRate = 44100.0;
    const auto afterChange = signal(nextRate, 16384);
    const auto prime = signal(768000.0, 81920);
    for (const bool bypassBeforeSwitch : { false, true })
    {
        Bands bands {};
        auto& band = bands.back();
        band.enabled = true;
        band.frequencyHz = 2800.0f;
        band.staticGainDb = 6.0f;
        band.rangeDb = -11.0f;
        band.order = 5;
        band.shape = SpectralDynamics::Shape::HighShelf;

        SpectralDynamics retained;
        retained.setResolution(high);
        retained.prepare(768000.0, 509);
        retained.setBands(bands);
        render(retained, prime, { 509 });
        band.bypassed = bypassBeforeSwitch;
        retained.setBands(bands);
        retained.prepare(nextRate, 257);
        retained.setResolution(low);
        band.bypassed = false;
        retained.setBands(bands);

        SpectralDynamics fresh;
        fresh.setResolution(low);
        fresh.prepare(nextRate, 257);
        fresh.setBands(bands);
        const auto expected = render(fresh, afterChange, { 257 });
        requireSpectral(retained.latencySamples() == fresh.latencySamples()
                        && render(retained, afterChange, { 257 }) == expected,
                        "A high shelf primed before the device clock shrinks must match a fresh instance");
        requireSpectral(std::abs(responseDb(afterChange, expected, 0, nextRate, 7000.0)) > 0.1,
                        "The restored last band must change the rendered programme");
    }
}

void prepareAtSameClockResetsAudio()
{
    constexpr double rate = 96000.0;
    const auto input = signal(rate, 32768);
    const auto key = signal(rate, 32768, true);
    Bands bands {};
    auto& band = bands.back();
    band.enabled = true;
    band.externalSidechain = true;
    band.frequencyHz = 1200.0f;
    band.staticGainDb = 4.0f;
    band.rangeDb = -10.0f;
    for (const auto quality : { SpectralDynamics::Resolution::Low, SpectralDynamics::Resolution::High })
    {
        SpectralDynamics retained;
        retained.setResolution(quality);
        retained.prepare(rate, 257);
        retained.setBands(bands);
        render(retained, input, { 257 }, false, &key);
        retained.prepare(rate, 511);
        SpectralDynamics fresh;
        fresh.setResolution(quality);
        fresh.prepare(rate, 511);
        fresh.setBands(bands);
        requireSpectral(retained.maximumFftSize() == 8192 && fresh.maximumFftSize() == 8192,
                        "Maximum delay capacity must cover every resolution at the current clock");
        requireSpectral(retained.latencySamples() == fresh.latencySamples()
                        && render(retained, input, { 511 }, false, &key)
                            == render(fresh, input, { 511 }, false, &key),
                        "A same-clock reprepare must clear signal, key and envelope history");
    }
}

void automaticSpectralBandsSeparateCompetingTones()
{
    constexpr double rate = 48000.0;
    constexpr double fundamental = 4804.6875;
    constexpr double competing = 1.132 * fundamental;
    const double amplitude = std::pow(10.0, -36.5 / 20.0);
    Audio signalPair;
    for (auto& channel : signalPair)
        channel.resize(48000);
    for (std::size_t i = 0; i < signalPair[0].size(); ++i)
    {
        const auto phase = 2.0 * std::numbers::pi * static_cast<double>(i) / rate;
        signalPair[0][i] = 0.31 * amplitude * std::sin(phase * fundamental);
        signalPair[1][i] = amplitude * std::cos(phase * competing + 0.13);
    }
    Bands bands {};
    auto& band = bands[0];
    band.enabled = true;
    band.frequencyHz = 4803.0f;
    band.q = 1.36f;
    band.staticGainDb = 2.5f;
    band.rangeDb = 8.0f;
    band.attackMs = 0.0f;
    band.tiltDbPerOctave = 0.0f;
    SpectralDynamics engine;
    engine.prepare(rate, 509);
    engine.setBands(bands);
    const auto output = render(engine, signalPair, { 509, 64, 257 });
    requireSpectral(std::abs(responseDb(signalPair, output, 0, rate, fundamental) - 2.5) < 0.5,
                    "A stronger in-band tone must keep a weaker frequency near its static gain");
    requireSpectral(responseDb(signalPair, output, 1, rate, competing) > 5.0,
                    "An automatic band must still act on the stronger frequency");
}

void manualShelfKeySelectivity(SpectralDynamics::Shape shape, int order, float centre, float q, float density,
                              double donorHz, double adjacentHz, double distantHz)
{
    constexpr double rate = 48000.0;
    Audio programme, key;
    for (auto& lane : programme)
        lane.resize(48000);
    for (auto& lane : key)
        lane.resize(48000);
    for (std::size_t i = 0; i < programme.front().size(); ++i)
    {
        const double phase = 2.0 * std::numbers::pi * static_cast<double>(i) / rate;
        programme[0][i] = 0.02 * std::sin(phase * adjacentHz);
        programme[1][i] = 0.02 * std::sin(phase * distantHz);
        key[0][i] = 0.2 * std::sin(phase * donorHz);
        key[1][i] = -key[0][i];
    }
    SpectralDynamics engine;
    engine.prepare(rate, 509);
    Bands bands {};
    auto& band = bands.front();
    band.enabled = true;
    band.shape = shape;
    band.order = order;
    band.externalSidechain = true;
    band.automaticThreshold = false;
    band.frequencyHz = centre;
    band.q = q;
    band.rangeDb = -12.0f;
    band.density = density;
    band.tiltDbPerOctave = 0.0f;
    band.attackMs = 0.0f;
    band.thresholdDb = -40.0f;
    engine.setBands(bands);
    const auto reduced = render(engine, programme, { 509, 127, 257 }, false, &key);
    requireSpectral(responseDb(programme, reduced, 0, rate, adjacentHz) < -3.0,
                    "The active shelf interval must include the nearby probe");
    requireSpectral(std::abs(responseDb(programme, reduced, 1, rate, distantHz)) < 0.03,
                    "A remote shelf interval must remain at unity");
    band.thresholdDb = 0.0f;
    band.releaseMs = 0.0f;
    engine.setBands(bands);
    const auto belowThreshold = render(engine, programme, { 509, 127 }, false, &key);
    requireSpectral(std::abs(responseDb(programme, belowThreshold, 0, rate, adjacentHz)) < 0.03,
                    "Editing only the shelf threshold must reach the running detector");
}

void externalKeyDrivesTheSelectedOutputFromEitherInput()
{
    constexpr double rate = 48000.0;
    const auto input = signal(rate, 48000);
    Audio key = input;
    for (std::size_t i = 0; i < key[0].size(); ++i)
    {
        key[0][i] = 0.016 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / rate);
        key[1][i] = 0.0;
    }
    SpectralDynamics engine;
    engine.prepare(rate, 512);
    Bands bands {};
    auto& band = bands.front();
    band.enabled = true;
    band.externalSidechain = true;
    band.routing = SpectralDynamics::Routing::Left;
    band.frequencyHz = 1000.0f;
    band.thresholdDb = -40.0f;
    band.attackMs = 0.0f;
    band.tiltDbPerOctave = 0.0f;
    for (const bool automatic : {false, true})
    {
        band.automaticThreshold = automatic;
        engine.setBands(bands);
        engine.reset();
        const auto first = render(engine, input, { 512 }, false, &key);
        requireSpectral(responseDb(input, first, 0, rate, band.frequencyHz) < -1.0,
                        "The external key must drive the selected channel");
        requireSpectral(std::abs(responseDb(input, first, 1, rate, band.frequencyHz)) < 0.01,
                        "Placement must leave the other channel untouched");
        engine.reset();
        std::swap(key[0], key[1]);
        const auto opposite = render(engine, input, { 512 }, false, &key);
        requireSpectral(first == opposite, "Swapping the external key channels must preserve a placed band's audio");
        std::swap(key[0], key[1]);
    }
}

void linkedManualKeyFollowsTheLouderChannel()
{
    constexpr double rate = 48000.0;
    const auto input = signal(rate, 48000);
    auto key = input;
    for (std::size_t i = 0; i < key[0].size(); ++i)
        key[0][i] = key[1][i] = 0.016 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / rate);
    SpectralDynamics engine;
    engine.prepare(rate, 512);
    Bands bands {};
    auto& band = bands.front();
    band.enabled = true;
    band.externalSidechain = true;
    band.automaticThreshold = false;
    band.frequencyHz = 1000.0f;
    band.thresholdDb = -40.0f;
    band.rangeDb = -12.0f;
    band.attackMs = 0.0f;
    band.tiltDbPerOctave = 0.0f;
    engine.setBands(bands);
    const auto expected = render(engine, input, { 512 }, false, &key);
    const auto change = responseDb(input, expected, 0, rate, band.frequencyHz);
    requireSpectral(change < -1.0 && change > -10.0, "The test must exercise partial reduction");
    for (const auto weaker : { 0.0, -0.37 })
        for (const auto channel : { 0, 1 })
        {
            auto asymmetricKey = key;
            for (auto& value : asymmetricKey[channel])
                value *= weaker;
            engine.reset();
            const auto actual = render(engine, input, { 512 }, false, &asymmetricKey);
            requireSpectral(actual == expected, "A weaker key channel must not change linked stereo reduction");
        }
}

void analyzerDeviceSampleRates()
{
    adiq::SpectrumRate analyzer;
    for (const int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000})
    {
        requireSpectral(analyzer.configure(rate), "analyzer did not reset after a rate change");
        requireSpectral(!analyzer.configure(rate), "analyzer reset a continuous stream");
        const double displayRate = analyzer.rate();
        const double tone = std::min(30000.0, .4 * displayRate);
        const int window = static_cast<int>(displayRate / 10);
        int produced = 0;
        std::array<std::complex<double>, 2> sums {};
        for (int i = 0; i < rate / 5; ++i)
        {
            const double time = 2 * std::numbers::pi * i / rate;
            adiq::SpectrumRate::Frame frame {static_cast<float>(std::sin(time * tone)),
                static_cast<float>(std::sin(time * (displayRate - tone))), 0, 0};
            if (!analyzer.process(frame))
                continue;
            if (produced >= window)
            {
                const auto rotation = std::polar(2.0 / window, -2 * std::numbers::pi * tone * produced / displayRate);
                for (std::size_t ch = 0; ch < sums.size(); ++ch)
                    sums[ch] += static_cast<double>(frame[ch]) * rotation;
            }
            ++produced;
        }
        requireSpectral(produced == 2 * window, "wrong analyzer time base");
        requireSpectral(std::abs(std::abs(sums[0]) - 1.0) < .0001, "analyzer lost the pass band");
        if (analyzer.converting())
            requireSpectral(std::abs(sums[1]) < .00002, "ultrasonic content aliases into the graph");
    }
}

void selectivityRoutingAndKey()
{
    constexpr auto sampleRate = 48000.0;
    const auto input = signal(sampleRate, 48000);
    Bands bands {};
    bands[0].enabled = true;
    bands[0].frequencyHz = 1000.0f;
    bands[0].q = 4.0f;
    bands[0].rangeDb = -12.0f;
    bands[0].tiltDbPerOctave = 0.0f;
    bands[0].density = 0.0f;
    bands[0].attackMs = 0.0f;
    bands[0].releaseMs = 20.0f;
    SpectralDynamics engine;
    engine.prepare(sampleRate, 256);
    engine.setDisplayEnabled(true);
    engine.setBands(bands);
    const auto output = render(engine, input, { 256 });
    requireSpectral(responseDb(input, output, 0, sampleRate, 1000.0) < -7.0, "dominant tone not reduced");
    requireSpectral(std::abs(responseDb(input, output, 0, sampleRate, 7000.0)) < 0.25,
        "out-of-band tone altered excessively");
    std::array<float, SpectralDynamics::displayBinCount> dynamicDisplay {};
    std::array<float, SpectralDynamics::bandCount> bandDisplay {};
    engine.copyDisplay(dynamicDisplay, bandDisplay);
    requireSpectral(bandDisplay[0] < -7.0f && bandDisplay[1] == 0.0f, "band display does not reflect measured envelopes");
    requireSpectral(*std::min_element(dynamicDisplay.begin(), dynamicDisplay.end()) < -5.0f,
        "frequency display does not reflect measured envelopes");
    bands[0].density = 1.0f;
    engine.setBands(bands);
    engine.reset();
    const auto selective = render(engine, input, { 256 });
    requireSpectral(responseDb(input, selective, 0, sampleRate, 1000.0)
        > responseDb(input, output, 0, sampleRate, 1000.0), "higher density does not increase selectivity");
    bands[0].density = 0.0f;
    bands[0].routing = SpectralDynamics::Routing::Left;
    engine.setBands(bands);
    engine.reset();
    const auto leftOnly = render(engine, input, { 128, 4096 });
    requireSpectral(responseDb(input, leftOnly, 0, sampleRate, 1000.0) < -7.0, "left placement did not process left");
    requireSpectral(std::abs(responseDb(input, leftOnly, 1, sampleRate, 1000.0)) < 0.01,
        "left placement changed right");
    const auto antiphase = signal(sampleRate, 48000, true);
    bands[0].routing = SpectralDynamics::Routing::Mid;
    engine.setBands(bands);
    engine.reset();
    const auto midOnly = render(engine, antiphase, { 256 });
    checkDelayedIdentity(antiphase, midOnly, engine.latencySamples(), 4.0e-7);
    bands[0].routing = SpectralDynamics::Routing::Side;
    engine.setBands(bands);
    engine.reset();
    const auto sideOnly = render(engine, antiphase, { 256 });
    requireSpectral(responseDb(antiphase, sideOnly, 0, sampleRate, 1000.0) < -7.0,
        "side placement did not process antiphase material");
    for (std::size_t sample = 0; sample < sideOnly[0].size(); ++sample)
        requireSpectral(std::abs(sideOnly[0][sample] + sideOnly[1][sample]) < 1.0e-7, "antiphase correlation broken");
    bands[0].routing = SpectralDynamics::Routing::Stereo;
    bands[0].externalSidechain = true;
    engine.setBands(bands);
    engine.reset();
    const auto silentKey = render(engine, input, { 256 });
    checkDelayedIdentity(input, silentKey, engine.latencySamples(), 4.0e-7);
    engine.reset();
    const auto activeKey = render(engine, input, { 256 }, false, &input);
    requireSpectral(responseDb(input, activeKey, 0, sampleRate, 1000.0) < -7.0, "external detector did not trigger");
    bands[0].rangeDb = 12.0f;
    bands[0].externalSidechain = false;
    engine.setBands(bands);
    engine.reset();
    const auto upward = render(engine, input, { 256 });
    requireSpectral(responseDb(input, upward, 0, sampleRate, 1000.0) > 7.0, "positive range did not boost");
}

void staticResponseAndTransitions()
{
    constexpr auto sampleRate = 48000.0;
    auto input = signal(sampleRate, 48000);
    Bands bands {};
    bands[0].enabled = true;
    bands[0].rangeDb = 0.0f;
    bands[0].staticGainDb = 6.0f;
    const std::array<float, 3> frequencies { 100.0f, 1000.0f, 10000.0f };
    std::array<float, 3> response {};
    SpectralDynamics::calculateStaticResponse(bands[0], sampleRate, frequencies.data(), response.data(), 3);
    requireSpectral(std::abs(response[1] - 6.0f) < 0.001f, "analytic static graph center gain");
    SpectralDynamics engine;
    engine.prepare(sampleRate, 128);
    engine.setBands(bands);
    const auto output = render(engine, input, { 128, 1024 });
    requireSpectral(std::abs(responseDb(input, output, 0, sampleRate, 1000.0) - 6.0) < 0.08,
        "static bell center gain");
    engine.reset();
    const auto monoOutput = render(engine, input, { 128 }, false, nullptr, 1);
    requireSpectral(std::abs(responseDb(input, monoOutput, 0, sampleRate, 1000.0) - 6.0) < 0.08,
        "mono processing differs from stereo center response");
    bands[0].staticGainDb = 0.0f;
    engine.setBands(bands);
    engine.reset();
    const auto first = render(engine, input, { 128 });
    checkDelayedIdentity(input, first, engine.latencySamples(), 0.0);
    bands[0].rangeDb = -12.0f;
    bands[0].automaticThreshold = false;
    bands[0].thresholdDb = 12.0f;
    bands[0].tiltDbPerOctave = 0.0f;
    engine.setBands(bands);
    const auto second = render(engine, input, { 128 });
    for (std::size_t sample = static_cast<std::size_t>(engine.latencySamples()); sample < input[0].size(); ++sample)
        requireSpectral(std::abs(second[0][sample] - input[0][sample - static_cast<std::size_t>(engine.latencySamples())]) < 4.0e-7,
            "zero-mask to active-bank transition loses reconstruction");
    engine.setResolution(SpectralDynamics::Resolution::High);
    checkDelayedIdentity(input, render(engine, input, { 4096 }), engine.latencySamples(), 4.0e-7);
}

void finiteExtremes()
{
    for (const auto sampleRate : { 44100.0, 96000.0, 384000.0 })
    {
        SpectralDynamics engine;
        engine.prepare(sampleRate, 128);
        Bands bands {};
        for (std::size_t bandIndex = 0; bandIndex < bands.size(); ++bandIndex)
        {
            auto& band = bands[bandIndex];
            band.enabled = true;
            band.frequencyHz = bandIndex % 2 == 0 ? 10.0f : 160000.0f;
            band.q = bandIndex % 2 == 0 ? 0.025f : 40.0f;
            band.rangeDb = bandIndex % 2 == 0 ? -30.0f : 30.0f;
            band.staticGainDb = band.rangeDb;
            band.shape = static_cast<SpectralDynamics::Shape>(bandIndex % 3);
            band.routing = static_cast<SpectralDynamics::Routing>(bandIndex % 5);
            band.attackMs = 0.0f;
            band.releaseMs = 0.0f;
            band.density = bandIndex % 2 == 0 ? 0.0f : 1.0f;
            band.tiltDbPerOctave = bandIndex % 2 == 0 ? -12.0f : 12.0f;
        }
        engine.setBands(bands);
        auto input = signal(sampleRate, engine.fftSize() * 3);
        input[0][3] = std::numeric_limits<double>::quiet_NaN();
        input[1][4] = std::numeric_limits<double>::infinity();
        const auto output = render(engine, input, { 1, 128, 4096 });
        for (const auto& channel : output)
            for (const auto value : channel)
                requireSpectral(std::isfinite(value), "non-finite output at extreme settings");
        bands[0].frequencyHz = std::numeric_limits<float>::quiet_NaN();
        bands[0].rangeDb = std::numeric_limits<float>::infinity();
        engine.setBands(bands);
    }
}

void signedAbsoluteTargetEndpoints()
{
    constexpr auto sampleRate = 48000.0;
    constexpr auto frequency = 22500.0;
    Audio input;
    for (auto& channel : input)
    {
        channel.resize(48000);
        for (std::size_t sample = 0; sample < channel.size(); ++sample)
            channel[sample] = 0.1 * std::sin(2.0 * std::numbers::pi * frequency
                * static_cast<double>(sample) / sampleRate);
    }
    for (const auto direction : { -1.0f, 1.0f })
    {
        SpectralDynamics engine;
        engine.prepare(sampleRate, 128);
        Bands bands {};
        bands[0].enabled = true;
        bands[0].frequencyHz = static_cast<float>(frequency);
        bands[0].staticGainDb = -30.0f * direction;
        bands[0].rangeDb = 60.0f * direction;
        bands[0].attackMs = 0.0f;
        bands[0].density = 0.0f;
        bands[0].tiltDbPerOctave = 12.0f;
        bands[0].automaticThreshold = false;
        bands[0].thresholdDb = -120.0f;
        engine.setBands(bands);
        const auto output = render(engine, input, { 128, 4096 });
        const auto actual = responseDb(input, output, 0, sampleRate, frequency);
        const auto ratio = [&](int offset)
        {
            const auto hz = frequency + offset * sampleRate / engine.fftSize();
            const auto base = mathematicalMagnitude(bands[0], sampleRate, hz, bands[0].staticGainDb);
            return std::pow(10.0, (base + fullReductionDb(bands[0], sampleRate, hz, bands[0].rangeDb)) / 20.0);
        };
        const auto expected = 20.0 * std::log10((4.0 * ratio(0) + ratio(-1) + ratio(1)) / 6.0);
        requireSpectral(std::abs(actual - expected) < 0.025 && actual * direction > 29.0,
            "signed absolute target endpoint: expected " + std::to_string(expected)
                + " dB, measured " + std::to_string(actual) + " dB");
    }
}

void analyticalDynamicEndpoints()
{
    constexpr auto sampleRate = 48000.0;
    SpectralDynamics engine;
    engine.prepare(sampleRate, 128);
    const auto size = engine.fftSize();
    Bands bands {};
    auto& band = bands[0];
    band.enabled = true;
    band.externalSidechain = true;
    band.automaticThreshold = false;
    band.thresholdDb = -120.0f;
    band.frequencyHz = static_cast<float>(128.0 * sampleRate / size);
    band.density = 0.0f;
    band.tiltDbPerOctave = 0.0f;
    band.attackMs = 0.0f;
    band.releaseMs = 0.0f;
    for (const auto shape : { SpectralDynamics::Shape::Bell, SpectralDynamics::Shape::LowShelf,
                              SpectralDynamics::Shape::HighShelf })
        for (const auto quality : { 0.7071f, 4.0f })
            for (const auto direction : { -1.0f, 1.0f })
                for (const auto base : { 0.0f, -6.0f * direction })
                {
                    band.shape = shape;
                    band.q = quality;
                    band.staticGainDb = base;
                    band.rangeDb = 12.0f * direction;
                    engine.setBands(bands);
                    for (const auto probeBin : { 40, 128, 320 })
                        for (const auto triggered : { false, true })
                        {
                            Audio input;
                            Audio key;
                            const auto frequency = static_cast<double>(probeBin) * sampleRate / size;
                            for (std::size_t channel = 0; channel < 2; ++channel)
                            {
                                input[channel].resize(static_cast<std::size_t>(size * 12));
                                key[channel].resize(input[channel].size());
                                for (std::size_t sample = 0; sample < input[channel].size(); ++sample)
                                {
                                    const auto value = std::sin(2.0 * std::numbers::pi * frequency
                                        * static_cast<double>(sample) / sampleRate);
                                    input[channel][sample] = 0.01 * value;
                                    key[channel][sample] = triggered ? 0.1 * value : 0.0;
                                }
                            }
                            const auto gainAt = [&](int bin)
                            {
                                const auto hz = static_cast<double>(bin) * sampleRate / size;
                                const auto baseDb = mathematicalMagnitude(band, sampleRate, hz, band.staticGainDb);
                                const auto change = triggered ? fullReductionDb(band, sampleRate, hz, band.rangeDb) : 0.0;
                                return std::pow(10.0, (baseDb + change) / 20.0);
                            };
                            const auto expected = 20.0 * std::log10((2.0 / 3.0) * gainAt(probeBin)
                                + (gainAt(probeBin - 1) + gainAt(probeBin + 1)) / 6.0);
                            engine.reset();
                            const auto output = render(engine, input, { 1, 128, 257, 4096 }, false, &key);
                            const auto measured = responseDb(input, output, 0, sampleRate, frequency);
                            requireSpectral(std::abs(measured - expected) < 0.025,
                                "analytical dynamic endpoint shape " + std::to_string(static_cast<int>(shape))
                                    + " Q " + std::to_string(quality) + " base " + std::to_string(base)
                                    + " range " + std::to_string(band.rangeDb) + " triggered " + std::to_string(triggered)
                                    + ": expected " + std::to_string(expected) + " dB, measured " + std::to_string(measured));
                        }
                }
    const auto previousRange = band.rangeDb;
    band.rangeDb = 6.0f;
    engine.setBands(bands);
    engine.reset();
    Audio input;
    Audio key;
    const auto frequency = 320.0 * sampleRate / size;
    for (std::size_t channel = 0; channel < 2; ++channel)
    {
        input[channel].resize(static_cast<std::size_t>(size * 12));
        key[channel].resize(input[channel].size());
        for (std::size_t sample = 0; sample < input[channel].size(); ++sample)
        {
            const auto value = std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(sample) / sampleRate);
            input[channel][sample] = 0.01 * value;
            key[channel][sample] = 0.1 * value;
        }
    }
    const auto changed = render(engine, input, { 128 }, false, &key);
    const auto responseForRange = [&](double range)
    {
        const auto gainAt = [&](int offset)
        {
            const auto hz = frequency + offset * sampleRate / size;
            const auto base = mathematicalMagnitude(band, sampleRate, hz, band.staticGainDb);
            return std::pow(10.0, (base + fullReductionDb(band, sampleRate, hz, range)) / 20.0);
        };
        return 20.0 * std::log10((4.0 * gainAt(0) + gainAt(-1) + gainAt(1)) / 6.0);
    };
    const auto expected = responseForRange(band.rangeDb);
    const auto measured = responseDb(input, changed, 0, sampleRate, frequency);
    requireSpectral(std::abs(responseForRange(previousRange) - expected) > 1.0
                        && std::abs(measured - expected) < 0.025,
        "range-only automation: expected " + std::to_string(expected)
            + " dB, measured " + std::to_string(measured) + " dB");
}

void finiteBellReductionSpan()
{
    constexpr double rate = 48000.0;
    SpectralDynamics engine;
    engine.prepare(rate, 257);
    const auto fftSize = engine.fftSize();
    const auto centreBin = fftSize / 16;
    Bands bands {};
    auto& band = bands.front();
    band.enabled = true;
    band.frequencyHz = static_cast<float>(centreBin * rate / fftSize);
    band.q = static_cast<float>(std::numbers::sqrt2);
    band.staticGainDb = 6.0f;
    band.rangeDb = -12.0f;
    band.automaticThreshold = false;
    band.thresholdDb = -110.0f;
    band.attackMs = 0.0f;
    band.releaseMs = 0.0f;
    engine.setBands(bands);
    for (const auto probeBin : { centreBin / 4, centreBin, centreBin * 4 })
    {
        const auto hz = probeBin * rate / fftSize;
        Audio input;
        for (auto& channel : input)
        {
            channel.resize(static_cast<std::size_t>(fftSize * 12));
            for (std::size_t i = 0; i < channel.size(); ++i)
                channel[i] = 0.3 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate);
        }
        engine.reset();
        const auto output = render(engine, input, { 127, 509, 256 });
        const auto measured = responseDb(input, output, 0, rate, hz);
        const auto expected = probeBin == centreBin ? -6.0 : mathematicalMagnitude(band, rate, hz, 6.0);
        requireSpectral(std::abs(measured - expected) < 0.015,
            "a full-range bell must retain its static shoulder beyond the active detector span");
    }
}

void extremeAndTinyDynamicRanges()
{
    constexpr auto sampleRate = 48000.0;
    SpectralDynamics engine;
    engine.prepare(sampleRate, 128);
    const auto size = engine.fftSize();
    const auto probeBin = size * 15 / 32;
    const auto frequency = static_cast<double>(probeBin) * sampleRate / size;
    Audio input;
    for (auto& channel : input)
    {
        channel.resize(static_cast<std::size_t>(size * 16));
        for (std::size_t sample = 0; sample < channel.size(); ++sample)
            channel[sample] = 0.1 * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(sample) / sampleRate);
    }
    Bands bands {};
    auto& band = bands[0];
    band.enabled = true;
    band.frequencyHz = static_cast<float>(frequency);
    band.density = 0.0f;
    band.attackMs = 0.0f;
    band.releaseMs = 0.0f;
    band.tiltDbPerOctave = 12.0f;
    band.automaticThreshold = false;
    band.thresholdDb = -120.0f;
    for (const auto base : { -30.0f, 0.0f, 30.0f })
        for (const auto range : { -60.0f, 60.0f })
        {
            band.staticGainDb = base;
            band.rangeDb = range;
            engine.setBands(bands);
            engine.reset();
            const auto gainAt = [&](int bin)
            {
                const auto hz = static_cast<double>(bin) * sampleRate / size;
                const auto target = mathematicalMagnitude(band, sampleRate, hz, base) + fullReductionDb(band, sampleRate, hz, range);
                return std::pow(10.0, std::clamp(target, -120.0, 36.0) / 20.0);
            };
            const auto expected = 20.0 * std::log10((2.0 / 3.0) * gainAt(probeBin)
                + (gainAt(probeBin - 1) + gainAt(probeBin + 1)) / 6.0);
            const auto output = render(engine, input, { 128, 257, 4096 });
            const auto measured = responseDb(input, output, 0, sampleRate, frequency);
            requireSpectral(std::isfinite(measured) && std::abs(measured - expected) < 0.2,
                "extreme target was truncated before route safety: expected " + std::to_string(expected)
                    + " dB, measured " + std::to_string(measured));
        }
    const auto fixture = signal(sampleRate, size * 6);
    band.automaticThreshold = true;
    band.tiltDbPerOctave = 0.0f;
    band.q = 40.0f;
    const auto subnormal = std::nextafter(0.0f, 1.0f);
    const auto belowFloor = std::nextafter(1.0e-6f, 0.0f);
    for (const auto center : { 10.0f, 1000.0f })
        for (const auto shape : { SpectralDynamics::Shape::Bell, SpectralDynamics::Shape::LowShelf,
                                  SpectralDynamics::Shape::HighShelf })
            for (const auto base : { -6.0f, 0.0f, 6.0f })
            {
                band.frequencyHz = center;
                band.shape = shape;
                band.staticGainDb = base;
                band.rangeDb = 0.0f;
                engine.setBands(bands);
                engine.reset();
                const auto reference = render(engine, fixture, { 128, 4096 });
                for (const auto range : { -subnormal, subnormal, -1.0e-8f, 1.0e-8f, -belowFloor, belowFloor })
                {
                    band.rangeDb = range;
                    engine.setBands(bands);
                    engine.reset();
                    const auto output = render(engine, fixture, { 1, 128, 257, 4096 });
                    for (std::size_t channel = 0; channel < 2; ++channel)
                        for (std::size_t sample = 0; sample < fixture[channel].size(); ++sample)
                            requireSpectral(std::isfinite(output[channel][sample])
                                && std::abs(output[channel][sample] - reference[channel][sample]) < 4.0e-7,
                                "sub-microdecibel range changed the static response or produced nonfinite output");
                }
                for (const auto range : { -1.0e-6f, 1.0e-6f })
                {
                    band.rangeDb = range;
                    engine.setBands(bands);
                    engine.reset();
                    const auto output = render(engine, fixture, { 128, 4096 });
                    for (const auto& channel : output)
                        for (const auto sample : channel)
                            requireSpectral(std::isfinite(sample) && std::abs(sample) < 1000.0,
                                "endpoint normalization at the microdecibel boundary is not bounded");
                }
            }
}

void spectralSlopeResponses()
{
    SpectralDynamics::Band band;
    constexpr int samples = 2053;
    constexpr double spacing = 17.5;
    std::array<float, samples + 1> bins {};
    double largest = 0.0;
    for (const auto shape : { SpectralDynamics::Shape::Bell, SpectralDynamics::Shape::LowShelf,
                              SpectralDynamics::Shape::HighShelf })
        for (int order : { 1, 3, 4, 5, 6, 8, 12, 16 })
            for (float quality : { 0.03f, 0.61f, 1.0f, 3.7f, 40.0f })
                for (float gainDb : { -30.0f, -4.5f, 12.0f, 30.0f })
                {
                    if (shape == SpectralDynamics::Shape::Bell && order == 1)
                        continue;
                    band.shape = shape;
                    band.order = order;
                    band.q = quality;
                    band.frequencyHz = 3227.5f;
                    band.staticGainDb = gainDb;
                    const auto shelfScale = std::pow(quality, std::log(32.0) / std::log(1600.0));
                    const auto poleShift = std::pow(10.0, gainDb / (40.0 * order));
                    const auto prototype = [&](std::complex<double> point)
                    {
                        std::complex<double> result = order % 2 == 1 ? point + 1.0 : 1.0;
                        for (int pair = 0; pair < order / 2; ++pair)
                        {
                            auto damping = 2.0 * std::sin(std::numbers::pi * (2 * pair + 1) / (2.0 * order));
                            if (pair == 0) damping /= shelfScale;
                            result *= point * point + point * damping + 1.0;
                        }
                        return result;
                    };
                    adi_q::spectral_internal::OrderedMagnitude curve(band);
                    bins.back() = -123.5f;
                    curve.writeBins(spacing, bins.data(), samples);
                    requireSpectral(bins.back() == -123.5f, "slope response wrote outside the buffer");
                    for (int bin = 0; bin < samples; ++bin)
                    {
                        double expected = shape == SpectralDynamics::Shape::LowShelf ? gainDb : 0.0;
                        if (bin != 0)
                        {
                            const auto x = bin * spacing / band.frequencyHz;
                            const auto g = std::pow(10.0, gainDb / 20.0);
                            if (shape == SpectralDynamics::Shape::Bell)
                            {
                                const auto u = quality * std::abs(x - 1.0 / x) / std::numbers::sqrt2;
                                if (order == 5)
                                {
                                    const std::complex<double> s(0, u);
                                    const auto bellPolynomial = [&](double a)
                                    {
                                        const auto h = std::pow(a, 0.4);
                                        return (s + std::pow(a, 0.2)) * (s * s + 2.0 * std::sin(std::numbers::pi / 5.0) * h * s + h * h);
                                    };
                                    expected = 20.0 * std::log10(std::abs(bellPolynomial(std::sqrt(g)) / bellPolynomial(1.0 / std::sqrt(g))));
                                }
                                else
                                {
                                    auto power = std::pow(u, order);
                                    if (order == 3)
                                    {
                                        const auto t = u * u;
                                        const auto c = 1.0 / (1.0 + (std::pow(g, 0.25) + std::pow(g, -0.25)) / std::numbers::sqrt2);
                                        power = t * (t + c) / (1.0 + c * t);
                                    }
                                    expected = 10.0 * std::log10((power + g) / (power + 1.0 / g));
                                }
                            }
                            else
                            {
                                const std::complex<double> point(0.0, shape == SpectralDynamics::Shape::LowShelf ? x : 1.0 / x);
                                expected = 20.0 * std::log10(g * std::abs(prototype(point / poleShift) / prototype(point * poleShift)));
                            }
                        }
                        const auto error = std::abs(expected - bins[static_cast<size_t>(bin)]);
                        largest = std::max(largest, error);
                        if (!(error < 0.0005))
                            requireSpectral(false, "wrong slope " + std::to_string(order) + " at bin " + std::to_string(bin)
                                + " expected " + std::to_string(expected) + " dB, measured "
                                + std::to_string(bins[static_cast<size_t>(bin)]));
                    }
                }
    std::cout << "Maximum spectral slope magnitude error=" << largest << '\n';
}

void singleBandShouldersFollowAutomation()
{
    constexpr double rate = 48000.0;
    SpectralDynamics cached;
    SpectralDynamics summed;
    cached.prepare(rate, 257);
    summed.prepare(rate, 257);
    const auto audio = signal(rate, 3 * cached.fftSize() + 17, false);
    for (const auto shape : { SpectralDynamics::Shape::Bell, SpectralDynamics::Shape::LowShelf,
                              SpectralDynamics::Shape::HighShelf })
    {
        Bands bands {};
        auto& main = bands[0];
        main.enabled = true;
        main.shape = shape;
        main.frequencyHz = 1400.0f;
        main.q = 1.2f;
        main.staticGainDb = 9.0f;
        main.rangeDb = -6.0f;
        main.automaticThreshold = false;
        main.thresholdDb = -48.0f;
        for (int change = 0; change < 7; ++change)
        {
            if (change == 1) main.frequencyHz = 6200.0f;
            if (change == 2) main.staticGainDb = -8.0f;
            if (change == 3)
            {
                bands[1] = main;
                bands[1].frequencyHz = 315.0f;
                bands[1].staticGainDb = 5.0f;
            }
            if (change == 4) main.rangeDb = 11.0f;
            if (change == 5) bands[1].enabled = false;
            if (change == 6) main.q = 3.0f;
            cached.setBands(bands);
            auto additional = bands;
            // This nonzero setting selects the multi-band sum, while all of its
            // computed bins remain below the engine's inclusion threshold.
            additional.back().enabled = true;
            additional.back().staticGainDb = 1.0e-9f;
            additional.back().rangeDb = 0.0f;
            summed.setBands(additional);
            const auto fast = render(cached, audio, { 257, 509, 127 });
            const auto normal = render(summed, audio, { 257, 509, 127 });
            requireSpectral(fast == normal, "single-band shoulder cache disagrees with the multi-band sum for shape "
                + std::to_string(static_cast<int>(shape)) + " at edit " + std::to_string(change));
        }
    }
}

void displayedSpectralEndpoints()
{
    SpectralDynamics::Band band;
    band.enabled = true;
    band.frequencyHz = 3200.0f;
    band.q = 2.74f;
    band.staticGainDb = -9.0f;
    band.rangeDb = 11.0f;
    std::array<float, 7> frequencies { 0.0f, 400.0f, 2100.0f, 3200.0f, 4100.0f, 19000.0f, 36000.0f };
    std::array<float, 7> base {}, driven {};
    for (const auto shape : { SpectralDynamics::Shape::Bell, SpectralDynamics::Shape::LowShelf, SpectralDynamics::Shape::HighShelf })
    {
        band.shape = shape;
        SpectralDynamics::calculateDesignCurves(band, frequencies.data(), base.data(), driven.data(), static_cast<int>(base.size()));
        for (size_t i = 0; i < frequencies.size(); ++i)
        {
            const auto hz = frequencies[i];
            const auto expected = mathematicalMagnitude(band, 96000.0, hz, band.staticGainDb);
            const auto change = fullReductionDb(band, 96000.0, hz, band.rangeDb);
            requireSpectral(std::abs(base[i] - expected) < 0.0005 && std::abs(driven[i] - expected - change) < 0.0005,
                "spectral graph does not follow its static and fully driven endpoints");
        }
    }
}

void coalescedCurveUpdates()
{
    constexpr auto sampleRate = 96000.0;
    SpectralDynamics coalesced;
    SpectralDynamics finalOnly;
    coalesced.prepare(sampleRate, 128);
    finalOnly.prepare(sampleRate, 128);
    Bands bands {};
    for (std::size_t bandIndex = 0; bandIndex < 3; ++bandIndex)
    {
        auto& band = bands[bandIndex];
        band.enabled = true;
        band.shape = static_cast<SpectralDynamics::Shape>(bandIndex);
        band.frequencyHz = 700.0f + 1700.0f * static_cast<float>(bandIndex);
        band.staticGainDb = -3.0f + 3.0f * static_cast<float>(bandIndex);
        band.attackMs = 0.0f;
        band.releaseMs = 0.0f;
        band.density = 0.0f;
    }
    coalesced.setBands(bands);
    finalOnly.setBands(bands);
    const auto hop = coalesced.fftSize() / 4;
    auto candidate = signal(sampleRate, hop * 32);
    auto reference = candidate;
    for (int offset = 0; offset < static_cast<int>(candidate[0].size()); offset += 128)
    {
        auto overwritten = bands;
        for (std::size_t bandIndex = 0; bandIndex < overwritten.size(); ++bandIndex)
            if (overwritten[bandIndex].enabled)
            {
                overwritten[bandIndex].rangeDb = static_cast<float>((offset / 128 + static_cast<int>(bandIndex)) % 17 - 8);
                if ((offset / hop) % 2 == 0)
                {
                    overwritten[bandIndex].frequencyHz += static_cast<float>((offset / 128) % 7) * 11.0f;
                    overwritten[bandIndex].q = 0.7f + 0.1f * static_cast<float>((offset / 128) % 5);
                    overwritten[bandIndex].staticGainDb += static_cast<float>((offset / 128) % 3);
                }
            }
        coalesced.setBands(overwritten);
        if ((offset + 128) % hop == 0)
        {
            bands = overwritten;
            finalOnly.setBands(bands);
        }
        std::array<double*, 2> candidateChannels { candidate[0].data() + offset, candidate[1].data() + offset };
        std::array<double*, 2> referenceChannels { reference[0].data() + offset, reference[1].data() + offset };
        coalesced.process(candidateChannels.data(), nullptr, 2, 128);
        finalOnly.process(referenceChannels.data(), nullptr, 2, 128);
    }
    requireSpectral(candidate == reference, "coalesced updates changed a rendered spectral frame");
    coalesced.setResolution(SpectralDynamics::Resolution::High);
    finalOnly.setResolution(SpectralDynamics::Resolution::High);
    coalesced.reset();
    finalOnly.reset();
    const auto fixture = signal(sampleRate, hop * 16);
    requireSpectral(render(coalesced, fixture, { 1, 128, 4096 }) == render(finalOnly, fixture, { 128 }),
        "resolution change reused stale endpoint geometry");
}

void analyticalNoiseFloor(double sampleRate, SpectralDynamics::Resolution resolution)
{
    SpectralDynamics engine;
    engine.prepare(sampleRate, 128);
    engine.setResolution(resolution);
    const auto frequency = 42.0 * sampleRate / engine.fftSize();
    Bands bands {};
    bands[0].enabled = true;
    bands[0].frequencyHz = static_cast<float>(frequency);
    bands[0].rangeDb = -12.0f;
    bands[0].automaticThreshold = false;
    bands[0].thresholdDb = -72.0f;
    bands[0].density = 0.0f;
    bands[0].tiltDbPerOctave = 0.0f;
    bands[0].attackMs = 0.0f;
    bands[0].releaseMs = 0.0f;
    engine.setBands(bands);
    double lastAutomaticDb = 0.0;
    for (const auto levelDb : { -90.0, -66.0, -64.0 })
    {
        Audio input;
        const auto amplitude = std::pow(10.0, levelDb / 20.0);
        for (auto& channel : input)
        {
            channel.resize(static_cast<std::size_t>(engine.fftSize()) * 12);
            for (std::size_t sample = 0; sample < channel.size(); ++sample)
                channel[sample] = amplitude * std::sin(2.0 * std::numbers::pi * frequency
                    * static_cast<double>(sample) / sampleRate);
        }
        bands[0].automaticThreshold = false;
        engine.setBands(bands);
        engine.reset();
        const auto output = render(engine, input, { 1, 128, 4096 });
        const auto centerReduction = std::clamp(levelDb + 72.0, 0.0, 12.0);
        const auto neighboringGain = [&](double offset)
        {
            const auto endpoint = fullReductionDb(bands[0], sampleRate,
                (42.0 + offset) * sampleRate / engine.fftSize(), -12.0);
            return std::pow(10.0, centerReduction * endpoint / (12.0 * 20.0));
        };
        const auto expectedGain = (2.0 / 3.0) * std::pow(10.0, -centerReduction / 20.0)
            + (neighboringGain(-1.0) + neighboringGain(1.0)) / 6.0;
        const auto expectedDb = 20.0 * std::log10(expectedGain);
        const auto measured = responseDb(input, output, 0, sampleRate, frequency);
        requireSpectral(std::abs(measured - expectedDb) < 0.025,
            "analytic Hann-bin noise floor: expected " + std::to_string(expectedDb)
                + " dB, measured " + std::to_string(measured) + " dB");
        bands[0].automaticThreshold = true;
        engine.setBands(bands);
        engine.reset();
        const auto automatic = responseDb(input, render(engine, input, { 257, 509, 1024 }), 0, sampleRate, frequency);
        if (levelDb == -90.0)
            requireSpectral(std::abs(automatic) < 0.001, "A tone below the automatic detector floor must pass at unity");
        if (levelDb == -66.0)
            requireSpectral(std::abs(automatic + 6.0) < 0.15, "The automatic detector must respond near its calibrated floor");
        if (levelDb == -64.0)
            requireSpectral(std::abs(automatic - lastAutomaticDb + 2.0) < 0.03,
                            "A two-decibel level rise above the automatic floor must add two decibels of reduction");
        lastAutomaticDb = automatic;
    }
}

void detectorEndpointCalibration()
{
    constexpr auto sampleRate = 48000.0;
    const auto amplitude = std::pow(10.0, -66.0 / 20.0);
    for (const auto alternating : { false, true })
    {
        SpectralDynamics engine;
        engine.prepare(sampleRate, 128);
        Bands bands {};
        bands[0].enabled = true;
        bands[0].shape = alternating ? SpectralDynamics::Shape::HighShelf : SpectralDynamics::Shape::LowShelf;
        bands[0].frequencyHz = 1000.0f;
        bands[0].rangeDb = -12.0f;
        bands[0].density = 0.0f;
        bands[0].tiltDbPerOctave = 0.0f;
        bands[0].attackMs = 0.0f;
        bands[0].releaseMs = 0.0f;
        engine.setBands(bands);
        Audio input;
        for (auto& channel : input)
        {
            channel.resize(48000);
            for (std::size_t sample = 0; sample < channel.size(); ++sample)
                channel[sample] = alternating && sample % 2 != 0 ? -amplitude : amplitude;
        }
        const auto output = render(engine, input, { 128, 4096 });
        auto inputPower = 0.0;
        auto outputPower = 0.0;
        for (std::size_t sample = 24000; sample < input[0].size(); ++sample)
        {
            inputPower += input[0][sample] * input[0][sample];
            outputPower += output[0][sample] * output[0][sample];
        }
        const auto measured = 10.0 * std::log10(outputPower / inputPower);
        requireSpectral(std::abs(measured + 6.0) < 0.025,
            "DC/Nyquist detector normalization: expected -6 dB, measured " + std::to_string(measured));
    }
}

double analyticalKeyResponse(double sampleRate, int size, int keyBin, int probeBin,
                             double keyLevelDb, double density, double signedRange, double thresholdDb)
{
    const auto bins = size / 2 + 1;
    const auto keyFrequency = static_cast<double>(keyBin) * sampleRate / size;
    const auto peakPower = std::pow(10.0, keyLevelDb / 10.0);
    const auto binLevel = [&](int bin)
    {
        const auto distance = std::abs(bin - keyBin);
        return distance == 0 ? keyLevelDb : distance == 1 ? keyLevelDb - 20.0 * std::log10(2.0) : -200.0;
    };
    const auto activity = [&](int bin, int radius, double margin)
    {
        const auto first = std::max(0, bin - radius);
        const auto last = std::min(bins, bin + radius + 1);
        auto sum = 0.0;
        for (const auto source : { keyBin - 1, keyBin, keyBin + 1 })
            if (source >= first && source < last)
                sum += peakPower * (source == keyBin ? 1.0 : 0.25);
        const auto meanDb = 10.0 * std::log10(std::max(1.0e-20, sum / (last - first)));
        const auto peakDb = std::max({ binLevel(std::max(0, bin - 1)), binLevel(bin),
                                      binLevel(std::min(bins - 1, bin + 1)) });
        return std::min(binLevel(bin) - meanDb - margin, peakDb - thresholdDb);
    };
    const auto gainAt = [&](int bin)
    {
        const auto frequency = static_cast<double>(bin) * sampleRate / size;
        auto maximum = activity(bin, std::max(8, size / 128), -12.0 + 11.0 * density * density * density);
        for (int source = 0; source < bins; ++source)
        {
            const auto sourceFrequency = static_cast<double>(source) * sampleRate / size;
            const auto distance = 440.0 * std::abs(std::sqrt(sourceFrequency / 1000.0)
                - std::sqrt(frequency / 1000.0));
            maximum = std::max(maximum, activity(source, 16, -12.0 + 11.0 * density) - distance);
        }
        SpectralDynamics::Band band;
        band.frequencyHz = static_cast<float>(keyFrequency);
        const auto endpoint = fullReductionDb(band, sampleRate, frequency, signedRange);
        const auto proportion = std::clamp(maximum, 0.0, std::abs(signedRange)) / std::abs(signedRange);
        return std::pow(10.0, proportion * endpoint / 20.0);
    };
    return 20.0 * std::log10((2.0 / 3.0) * gainAt(probeBin)
        + (gainAt(probeBin - 1) + gainAt(probeBin + 1)) / 6.0);
}

void analyticalFrequencySpreading()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto resolution : { SpectralDynamics::Resolution::Low,
                                      SpectralDynamics::Resolution::Medium,
                                      SpectralDynamics::Resolution::High })
        {
            SpectralDynamics engine;
            engine.setResolution(resolution);
            engine.prepare(sampleRate, 128);
            const auto size = engine.fftSize();
            const auto rateScale = sampleRate > 48000.0 ? 2 : 1;
            for (const auto referenceKeyBin : { 128, 512 })
                for (const auto direction : { -1.0, 1.0 })
                {
                    const auto keyBin = referenceKeyBin * size / (2048 * rateScale);
                    const auto probeBin = keyBin + size / (256 * rateScale);
                    const auto keyFrequency = static_cast<double>(keyBin) * sampleRate / size;
                    const auto probeFrequency = static_cast<double>(probeBin) * sampleRate / size;
                    Bands bands {};
                    bands[0].enabled = true;
                    bands[0].externalSidechain = true;
                    bands[0].frequencyHz = static_cast<float>(keyFrequency);
                    bands[0].rangeDb = static_cast<float>(12.0 * direction);
                    bands[0].automaticThreshold = false;
                    bands[0].thresholdDb = -72.0f;
                    bands[0].density = 0.5f;
                    bands[0].tiltDbPerOctave = 0.0f;
                    bands[0].attackMs = 0.0f;
                    bands[0].releaseMs = 0.0f;
                    engine.setBands(bands);
                    Audio input;
                    Audio key;
                    for (std::size_t channel = 0; channel < 2; ++channel)
                    {
                        input[channel].resize(static_cast<std::size_t>(size * 24));
                        key[channel].resize(input[channel].size());
                        for (std::size_t sample = 0; sample < input[channel].size(); ++sample)
                        {
                            const auto time = static_cast<double>(sample) / sampleRate;
                            input[channel][sample] = 0.01 * std::sin(2.0 * std::numbers::pi * probeFrequency * time);
                            key[channel][sample] = 0.1 * std::sin(2.0 * std::numbers::pi * keyFrequency * time);
                        }
                    }
                    engine.reset();
                    const auto output = render(engine, input, { 1, 128, 257, 4096 }, false, &key);
                    const auto expected = analyticalKeyResponse(sampleRate, size, keyBin, probeBin,
                        -20.0, 0.5, 12.0 * direction, -72.0);
                    const auto measured = responseDb(input, output, 0, sampleRate, probeFrequency);
                    requireSpectral(std::abs(measured - expected) < 0.03,
                        "analytical warped-frequency support: expected " + std::to_string(expected)
                            + " dB, measured " + std::to_string(measured) + " dB");
                    if (referenceKeyBin == 512)
                        requireSpectral(std::abs(measured) > 3.0, "physical high-frequency support collapsed into FFT bins");
                    engine.reset();
                    const auto fixed = render(engine, input, { 128 }, false, &key);
                    requireSpectral(output == fixed, "external-key spreading depends on callback partition");
                    bands[0].thresholdDb = -15.0f;
                    engine.setBands(bands);
                    engine.reset();
                    const auto gated = render(engine, input, { 128 }, false, &key);
                    checkDelayedIdentity(input, gated, engine.latencySamples(), 4.0e-7);
                }
        }
}

void stereoEnvelopeMatchesChannelRouting()
{
    constexpr auto sampleRate = 48000.0;
    auto input = signal(sampleRate, 8191);
    input[1] = input[0];
    Bands stereo {};
    Bands split {};
    for (std::size_t index = 0; index < 4; ++index)
    {
        auto& band = stereo[index];
        band.enabled = true;
        band.frequencyHz = 413.0f * static_cast<float>(index + 1);
        band.q = 0.53f + static_cast<float>(index);
        band.staticGainDb = 3.1f;
        band.rangeDb = index % 2 == 0 ? -7.5f : 5.7f;
        band.tiltDbPerOctave = -1.5f + static_cast<float>(index);
        band.attackMs = 0.7f;
        band.releaseMs = 39.1f;
        split[2 * index] = split[2 * index + 1] = band;
        split[2 * index].routing = SpectralDynamics::Routing::Left;
        split[2 * index + 1].routing = SpectralDynamics::Routing::Right;
    }

    SpectralDynamics stereoEngine;
    SpectralDynamics channelEngine;
    for (auto* engine : { &stereoEngine, &channelEngine })
        engine->prepare(sampleRate, 512);
    stereoEngine.setBands(stereo);
    channelEngine.setBands(split);
    for (const bool display : { false, true })
    {
        for (auto* engine : { &stereoEngine, &channelEngine })
        {
            engine->reset();
            engine->setDisplayEnabled(display);
        }
        const auto combined = render(stereoEngine, input, { 127, 512 });
        const auto individual = render(channelEngine, input, { 127, 512 });
        requireSpectral(combined == individual, "stereo spectral envelopes differ from independent channel envelopes");
        if (display)
        {
            std::array<float, SpectralDynamics::displayBinCount> curve {};
            std::array<float, SpectralDynamics::bandCount> stereoPeaks {}, channelPeaks {};
            stereoEngine.copyDisplay(curve, stereoPeaks);
            channelEngine.copyDisplay(curve, channelPeaks);
            for (std::size_t index = 0; index < 4; ++index)
                requireSpectral(stereoPeaks[index] == channelPeaks[2 * index]
                                && stereoPeaks[index] == channelPeaks[2 * index + 1]
                                && std::abs(stereoPeaks[index]) > 0.0f,
                                "stereo spectral peak differs from channel peaks");
        }
    }
}
void spreadReuseEquivalence()
{
    constexpr auto sampleRate = 48000.0;
    Audio input;
    Audio key;
    for (std::size_t channel = 0; channel < 2; ++channel)
    {
        input[channel].resize(32768);
        key[channel].resize(input[channel].size());
        for (std::size_t sample = 0; sample < input[channel].size(); ++sample)
        {
            const auto phase = 2.0 * std::numbers::pi * static_cast<double>(sample) / sampleRate;
            input[channel][sample] = 0.01 * (std::sin(1000.0 * phase) + std::sin(3500.0 * phase)
                + std::sin(7000.0 * phase));
            key[channel][sample] = 0.1 * std::sin((channel == 0 ? 1000.0 : 7000.0) * phase);
        }
    }
    for (int variation = 0; variation < 7; ++variation)
    {
        Bands bands {};
        bands[0].enabled = true;
        bands[0].externalSidechain = true;
        bands[0].frequencyHz = 1000.0f;
        bands[0].rangeDb = -9.0f;
        bands[0].tiltDbPerOctave = 0.0f;
        bands[0].attackMs = 0.0f;
        bands[0].releaseMs = 0.0f;
        bands[2] = bands[0];
        bands[2].frequencyHz = 3500.0f;
        bands[2].q = 0.5f;
        bands[2].rangeDb = 8.0f;
        if (variation == 1)
            bands[2].routing = SpectralDynamics::Routing::Right;
        if (variation == 2)
            bands[2].externalSidechain = false;
        if (variation == 3)
            bands[2].density = 0.85f;
        if (variation == 4)
            bands[2].tiltDbPerOctave = -6.0f;
        if (variation == 5 || variation == 6)
        {
            bands[2].automaticThreshold = false;
            bands[2].thresholdDb = variation == 5 ? -15.0f : -55.0f;
        }
        SpectralDynamics reused;
        reused.prepare(sampleRate, 128);
        reused.setBands(bands);
        const auto output = render(reused, input, { 128, 4096 }, false, &key);
        bands[1] = bands[0];
        bands[1].automaticThreshold = false;
        bands[1].thresholdDb = 12.0f;
        SpectralDynamics recomputed;
        recomputed.prepare(sampleRate, 128);
        recomputed.setBands(bands);
        const auto reference = render(recomputed, input, { 1, 257, 4096 }, false, &key);
        requireSpectral(output == reference, "spread reuse changes output for configuration " + std::to_string(variation));
    }
}
}

void runADIQSpectralDynamicsTests()
{
    bellAmplitudeTaper();
    vectorDetectorConversionOracle();
    spectralBellResponseOracle();
    vectorMagnitudeOracle();
    reconstructionAndPartitions();
    editsAtHighRateHopBoundary();
    overlappingStereoPlanes();
    deviceSampleRates();
    smallerClockAndDeferredBands();
    prepareAtSameClockResetsAudio();
    automaticSpectralBandsSeparateCompetingTones();
    manualShelfKeySelectivity(SpectralDynamics::Shape::LowShelf, 2, 600.0f, 1.6f, 0.15f, 515.625, 420.0, 90.0);
    manualShelfKeySelectivity(SpectralDynamics::Shape::HighShelf, 2, 7200.0f, 1.6f, 0.15f, 7640.625, 8056.0, 13000.0);
    manualShelfKeySelectivity(SpectralDynamics::Shape::HighShelf, 16, 7600.0f, 1.54f, 0.75f, 7968.75, 8160.0, 13000.0);
    externalKeyDrivesTheSelectedOutputFromEitherInput();
    linkedManualKeyFollowsTheLouderChannel();
    analyzerDeviceSampleRates();
    selectivityRoutingAndKey();
    staticResponseAndTransitions();
    signedAbsoluteTargetEndpoints();
    analyticalDynamicEndpoints();
    finiteBellReductionSpan();
    extremeAndTinyDynamicRanges();
    spectralSlopeResponses();
    displayedSpectralEndpoints();
    singleBandShouldersFollowAutomation();
    coalescedCurveUpdates();
    analyticalNoiseFloor(48000.0, SpectralDynamics::Resolution::Medium);
    for (const double rate : {705600.0, 768000.0})
        analyticalNoiseFloor(rate, SpectralDynamics::Resolution::High);
    detectorEndpointCalibration();
    analyticalFrequencySpreading();
    stereoEnvelopeMatchesChannelRouting();
    spreadReuseEquivalence();
    finiteExtremes();
    std::cout << "Spectral dynamics: reconstruction, latency, 44.1/48/96 kHz partitions, routing, key, analytical spreading, static response, transitions and extremes passed\n";
}
