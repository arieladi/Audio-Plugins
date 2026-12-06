#include "../Source/SpectralShelfRate.h"
#include "../Source/SpectralShelfCascade.h"

#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace
{
using Route = SpectralDynamics::Routing;
using Resolution = SpectralDynamics::Resolution;
using Processor = adi_q::spectral_internal::SpectralShelfRate;

void requireShelf(bool value, const char* reason)
{
    if (!value) throw std::runtime_error(reason);
}

SpectralDynamics::Band manualShelf(Route route = Route::Stereo)
{
    SpectralDynamics::Band band;
    band.enabled = true;
    band.externalSidechain = true;
    band.automaticThreshold = false;
    band.shape = SpectralDynamics::Shape::LowShelf;
    band.frequencyHz = 2400.0f;
    band.q = 0.8f;
    band.order = 8;
    band.thresholdDb = -40.0f;
    band.rangeDb = -12.0f;
    band.tiltDbPerOctave = 0.0f;
    band.routing = route;
    return band;
}

void checkDelayAndIsolation(double rate, Resolution resolution, int factor)
{
    Processor processor(rate, resolution);
    processor.setBand(manualShelf(Route::Side), 0.0f, 0.0f);
    const int delay = processor.delay();
    requireShelf(delay == (2048 * (1 << static_cast<int>(resolution)) + 1024) * factor,
                 "Unexpected spectral processing delay");
    const int count = delay + 1921;
    for (int frame = 0; frame < count; ++frame)
    {
        const double value = static_cast<double>(frame + 1) * 0.00001;
        const std::array<double, 2> input { value, value };
        const auto result = processor.process(input, {0.7f, -0.4f});
        const double expected = frame < delay ? 0.0 : static_cast<double>(frame + 1 - delay) * 0.00001;
        requireShelf(result[0] == expected && result[1] == expected, "Side processing changed the mid signal");
    }
    processor.reset();
    for (int frame = 0; frame <= delay + 128; ++frame)
    {
        const float key = frame == 13 ? std::numeric_limits<float>::infinity() : 0.0f;
        const double sample = frame == 8 ? std::numeric_limits<double>::quiet_NaN() : (frame == 7 ? 0.75 : 0.0);
        const auto result = processor.process({ sample, -sample }, { key, -key }, true);
        const double expected = frame == delay + 7 ? 0.75 : 0.0;
        requireShelf(result[0] == expected && result[1] == -expected, "Reset or bypass lost the original dry sample");
    }
}

void checkIndependentKeyAndPlacement()
{
    constexpr int rate = 48000;
    Processor left(rate, Resolution::Medium), dry(rate, Resolution::Medium);
    auto band = manualShelf(Route::Left);
    left.setBand(band, 0.0f, 0.0f);
    dry.setBand(band, 0.0f, 0.0f);
    double wetEnergy = 0.0, dryEnergy = 0.0;
    for (int sample = 0; sample < rate; ++sample)
    {
        const double phase = sample * (2.0 * std::numbers::pi * 937.5 / rate);
        const double programme = 0.005 * std::sin(phase);
        const float key = static_cast<float>(0.2 * std::cos(phase));
        const std::array<double, 2> stereo { programme, -programme };
        const auto changed = left.process(stereo, { 0.0f, key });
        const auto reference = dry.process(stereo, {});
        requireShelf(changed[1] == reference[1], "A left-only band changed the right output");
        if (sample > rate / 2)
        {
            wetEnergy += changed[0] * changed[0];
            dryEnergy += reference[0] * reference[0];
        }
    }
    requireShelf(wetEnergy < 0.11 * dryEnergy && wetEnergy > 0.045 * dryEnergy,
                 "An external key on the other channel did not apply the requested reduction");
}

void checkTwoShelvesShareAFilter()
{
    using Setting = adi_q::spectral_internal::SpectralShelfFIR::BandSettings;
    constexpr int rate = 48000;
    Processor group(rate, Resolution::Medium, 2), reversed(rate, Resolution::Medium, 2);
    Processor first(rate, Resolution::Medium), second(rate, Resolution::Medium);
    std::array<Setting, 2> settings;
    settings[0] = {manualShelf(), 0.12f, 0.6f, 19};
    settings[1] = {manualShelf(), 0.45f, 0.3f, 2};
    settings[0].band.frequencyHz = 2100.0f;
    settings[0].band.rangeDb = -8.0f;
    settings[1].band.frequencyHz = 1800.0f;
    settings[1].band.rangeDb = 6.0f;
    requireShelf(group.setBands(settings) && reversed.setBands(settings), "Two compatible shelves were refused");
    requireShelf(!first.setBands(settings), "A group accepted more bands than its capacity");
    auto invalid = settings;
    invalid[1].id = invalid[0].id;
    requireShelf(!group.setBands(invalid), "A duplicate band identity was accepted");
    invalid = settings;
    invalid[1].band.routing = Route::Side;
    requireShelf(!group.setBands(invalid), "Incompatible placements changed a shared filter");
    first.setBand(settings[0].band, settings[0].attack, settings[0].release);
    second.setBand(settings[1].band, settings[1].attack, settings[1].release);
    requireShelf(group.delay() == first.delay(), "A second shelf added another delay");
    double combinedPower = 0.0, firstPower = 0.0, secondPower = 0.0, inputPower = 0.0;
    for (int sample = 0; sample < rate * 2; ++sample)
    {
        const double phase = sample * (2.0 * std::numbers::pi * 937.5 / rate);
        const double signal = 0.008 * std::sin(phase);
        const std::array<double, 2> programme {signal, 0.5 * signal};
        const std::array<float, 2> key {0.22f * static_cast<float>(std::cos(phase)), 0.0f};
        if (sample == 19037)
        {
            std::swap(settings[0], settings[1]);
            requireShelf(reversed.setBands(settings), "Reordered band identities were refused");
        }
        const auto merged = group.process(programme, key);
        const auto reference = reversed.process(programme, key);
        requireShelf(merged == reference, "Reordering two shelves restarted their detectors");
        const auto a = first.process(programme, key), b = second.process(programme, key);
        if (sample >= rate)
        {
            combinedPower += merged[0] * merged[0];
            firstPower += a[0] * a[0];
            secondPower += b[0] * b[0];
            inputPower += signal * signal;
        }
    }
    const double expected = firstPower * secondPower / (inputPower * inputPower);
    requireShelf(std::abs(combinedPower / inputPower - expected) < 0.0001,
                 "The combined response did not apply both shelf gains");
}

void checkCascadeKeepsTheDetectorClock()
{
    constexpr int rate = 48000;
    adi_q::spectral_internal::SpectralShelfCascade cascade(rate, Resolution::Low, 1);
    Processor physical(rate, Resolution::Low), spatial(rate, Resolution::Low);
    auto front = manualShelf(Route::Left), back = manualShelf(Route::Side);
    back.externalSidechain = false;
    back.rangeDb = 9.0f;
    cascade.physicalChannels().setBand(front, 0.1f, 0.3f);
    cascade.midSideChannels().setBand(back, 0.4f, 0.6f);
    physical.setBand(front, 0.1f, 0.3f);
    back.externalSidechain = true;
    spatial.setBand(back, 0.4f, 0.6f);
    auto sideAt = [](int frame)
    {
        if (frame < 0) return 0.0f;
        const double phase = frame * (2.0 * std::numbers::pi * 937.5 / rate);
        return 0.5f * (static_cast<float>(0.08 * std::sin(phase))
                        - static_cast<float>(0.046 * std::cos(phase)));
    };
    requireShelf(cascade.delay() == physical.delay() + spatial.delay(), "A channel-basis cascade reported the wrong delay");
    for (int frame = 0; frame < rate; ++frame)
    {
        const double phase = frame * (2.0 * std::numbers::pi * 937.5 / rate);
        const std::array<double, 2> input {0.08 * std::sin(phase), 0.046 * std::cos(phase)};
        const std::array<float, 2> key {frame < 14000 ? 0.0f : static_cast<float>(0.16 * std::cos(phase)), 0.0f};
        const auto side = sideAt(frame - physical.delay());
        const auto expected = spatial.process(physical.process(input, key), {side, side});
        requireShelf(cascade.process(input, key) == expected, "A cascaded detector followed the filtered programme or wrong frame");
    }
    cascade.reset();
    for (int frame = 0; frame <= cascade.delay(); ++frame)
    {
        const std::array<double, 2> input {frame == 0 ? 0.7 : 0.0, frame == 0 ? -0.4 : 0.0};
        const auto value = cascade.process(input, {}, true);
        const std::array<double, 2> expected {frame == cascade.delay() ? 0.7 : 0.0,
                                              frame == cascade.delay() ? -0.4 : 0.0};
        requireShelf(value == expected, "Reset or bypass failed across the two channel bases");
    }
}

void checkResolutionChangesClearSharedHistories()
{
    constexpr int rate = 48000, block = 173;
    std::array<SpectralDynamics::Band, SpectralDynamics::bandCount> bands {};
    bands[0] = manualShelf(Route::Left);
    bands[1] = manualShelf(Route::Mid);
    bands[1].externalSidechain = false;
    bands[1].rangeDb = 9.0f;
    SpectralDynamics changing;
    changing.prepare(rate, block);
    changing.setBands(bands);
    for (const auto mode : {Resolution::High, Resolution::Low, Resolution::Medium, Resolution::High})
    {
        changing.setResolution(mode);
        SpectralDynamics fresh;
        fresh.prepare(rate, block);
        fresh.setResolution(mode);
        fresh.setBands(bands);
        requireShelf(changing.latencySamples() == fresh.latencySamples(), "Resolution change lost the cascade delay");
        for (int offset = 0; offset < 3 * fresh.latencySamples(); offset += block)
        {
            std::array<double, block> left {}, right {};
            std::array<float, block> key {};
            for (int i = 0; i < block; ++i)
            {
                const auto phase = (offset + i) * (2.0 * std::numbers::pi * 1138.7 / rate);
                left[i] = 0.15 * std::sin(phase);
                right[i] = 0.09 * std::cos(1.13 * phase);
                key[i] = static_cast<float>(0.18 * std::cos(0.57 * phase));
            }
            auto referenceLeft = left, referenceRight = right;
            double* actual[] {left.data(), right.data()};
            double* reference[] {referenceLeft.data(), referenceRight.data()};
            const float* detector[] {key.data(), key.data()};
            changing.processWithFloatKey(actual, detector, 2, block, false);
            fresh.processWithFloatKey(reference, detector, 2, block, false);
            requireShelf(left == referenceLeft && right == referenceRight, "A resolution change replayed earlier audio or key history");
        }
    }
}

void checkBankArbitrationAndVisibleResponse()
{
    SpectralDynamics processor;
    processor.prepare(48000.0, 127);
    processor.setDisplayEnabled(true);
    std::array<SpectralDynamics::Band, SpectralDynamics::bandCount> bands {};
    bands[8] = manualShelf(Route::Left);
    bands[8].frequencyHz = 1700.0f;
    processor.setBands(bands);
    const int oneStage = processor.latencySamples();
    requireShelf(oneStage == 5120 && processor.needsExternalKey(), "The active manual shelf did not acquire a physical key or its delay");
    // A neutral or bypassed incompatible band must leave the audible filter in place.
    bands[0].enabled = true;
    bands[0].rangeDb = 0.0f;
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == oneStage, "A neutral bell changed an audible shelf");
    bands[0].rangeDb = -8.0f;
    bands[0].bypassed = true;
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == oneStage, "A bypassed bell changed an audible shelf");
    bands[0] = bands[8];
    bands[0].routing = Route::Mid;
    bands[0].bypassed = true;
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == oneStage, "A bypassed shelf added a second channel-basis delay");
    bands[0].bypassed = false;
    bands[0].rangeDb = 0.0f;
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == oneStage, "A neutral shelf acquired another processing stage");
    bands[0] = {};
    bands[0].enabled = true;
    bands[0].rangeDb = -8.0f;
    bands[0].bypassed = true;
    bands[12] = bands[8];
    bands[12].routing = Route::Side;
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == 2 * oneStage, "Mixed channel bases did not disclose the second delay");
    bands[12] = {};
    bands[0].bypassed = false;
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == processor.fftSize(), "An incompatible active bank did not select its complete processor");
    bands[0] = {};
    processor.setBands(bands);
    requireShelf(processor.latencySamples() == oneStage, "Returning to the original settings did not restore the shelf delay");
    std::array<double, 127> left {}, right {};
    std::array<float, 127> key {};
    double* audio[] {left.data(), right.data()};
    const float* detector[] {key.data(), key.data()};
    for (int offset = 0; offset < 48000; offset += 127)
    {
        for (int i = 0; i < 127; ++i)
        {
            key[i] = static_cast<float>(0.25 * std::cos((offset + i) * (2.0 * std::numbers::pi * 937.5 / 48000.0)));
            left[i] = right[i] = 0.005 * key[i];
        }
        processor.processWithFloatKey(audio, detector, 2, 127, false);
    }
    std::array<float, SpectralDynamics::displayBinCount> display;
    std::array<float, SpectralDynamics::bandCount> peaks;
    processor.copyDisplay(display, peaks);
    requireShelf(peaks[8] < -6.0f && peaks[0] == 0.0f && *std::min_element(display.begin(), display.end()) < -6.0f,
                 "A visible manual shelf failed to publish its applied reduction");
}
}

void runADIQShelfFIRTests()
{
    checkDelayAndIsolation(44100, Resolution::Low, 1);
    checkDelayAndIsolation(96000, Resolution::Medium, 2);
    checkDelayAndIsolation(768000, Resolution::High, 16);
    checkIndependentKeyAndPlacement();
    checkTwoShelvesShareAFilter();
    checkCascadeKeepsTheDetectorClock();
    checkResolutionChangesClearSharedHistories();
    checkBankArbitrationAndVisibleResponse();
}
