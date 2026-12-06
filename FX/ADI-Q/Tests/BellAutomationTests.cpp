#include "dsp/filter/iir_filter/tdf/tdf.hpp"

#include <array>
#include <cmath>
#include <stdexcept>

void runADIQBellAutomationTests()
{
    using namespace zldsp::filter;
    const FilterParameters start{kPeak, 2, 1000.0, 0.0, 1.0};
    auto controls = start;
    controls.gain = 6.0;
    controls.freq = 2000.0;
    controls.q = 4.0;

    ManualBandRamp ramp;
    ramp.start(start);
    ramp.setTarget(controls, 48000.0);
    ramp.advance(1920);
    if (std::abs(ramp.current().gain - 3.086) > 0.01
        || std::abs(ramp.current().freq - 1325.0) > 5.0
        || std::abs(ramp.current().q - 2.29) > 0.01)
        throw std::runtime_error("Bell frequency, gain and Q must progress independently on their own scales");

    ManualBandRamp cutRamp;
    auto cutStart = start;
    cutStart.filter_type = kHighPass;
    cutStart.q /= std::numbers::sqrt2;
    auto cutTarget = cutStart;
    cutTarget.q = controls.q / std::numbers::sqrt2;
    cutRamp.start(cutStart);
    cutRamp.setTarget(cutTarget, 48000.0);
    cutRamp.advance(1920);
    if (std::abs(cutRamp.current().q * std::numbers::sqrt2 - ramp.current().q) > 1.e-12)
        throw std::runtime_error("Low-cut Q movement must follow the displayed Q trajectory");

    const auto halfway = ramp.current();
    controls.gain = -2.0;
    ramp.setTarget(controls, 48000.0);
    if (ramp.current().gain != halfway.gain || ramp.current().freq != halfway.freq)
        throw std::runtime_error("A new target must start from the current audio position");
    ramp.advance(48000);
    if (ramp.moving() || ramp.current().gain != -2.0 || ramp.current().freq != 2000.0 || ramp.current().q != 4.0)
        throw std::runtime_error("A completed bell move must land exactly on all three target values");

    TDF<double, 8> filter;
    filter.prepare(48000.0, 2, 128);
    filter.forceUpdate(start);
    controls = start;
    controls.gain = 6.0;
    filter.setManualBand(controls);
    std::array<std::array<double, 128>, 2> audio{};
    std::array<double*, 2> channels {audio[0].data(), audio[1].data()};
    audio[0].fill(0.125);
    audio[1].fill(-0.125);
    audio[0][32] = 0.25;
    audio[1][32] = -0.25;
    filter.process(channels, 128);
    for (std::size_t s = 0; s < 32; ++s)
        if (audio[0][s] != 0.125 || audio[1][s] != -0.125)
            throw std::runtime_error("A manual bell must start from its existing coefficients");
    if (std::abs(audio[0][32] - 0.25) < 1.e-6 || std::abs(audio[0][32] + audio[1][32]) > 1.e-12)
        throw std::runtime_error("A manual bell must present the next coefficient step to both channels");
    filter.finishManualBand();
    if (filter.getGain() != controls.gain)
        throw std::runtime_error("Changing processing modes must commit the latest manual controls");

    filter.setManualBand(start);
    FilterParameters cut{kLowPass, 2, 2000.0, 0.0, 0.707};
    filter.updateParas(cut);
    filter.process(channels, 128);
    if (filter.getFilterType() != kLowPass)
        throw std::runtime_error("An unfinished bell move must never overwrite a new filter shape");

    // Independent direct-form recurrence across both sides of an automation
    // boundary, including the shortest host callback and a bypassed interval.
    const auto verifySection = [&](FilterType shape) {
        filter.reset();
        const FilterParameters initial{shape, 2, 1000.0, 0.0, 1.0};
        filter.forceUpdate(initial);
        TDF<double, 8> coefficientSource;
        coefficientSource.prepare(48000.0, 2, 128);
        ManualBandRamp trajectory;
        trajectory.start(initial);
        controls = initial;
        std::array<double, 2> x1{}, x2{}, y1{}, y2{};
        size_t frame = 0;
        constexpr std::array<size_t, 9> sizes{127, 1, 2, 15, 33, 32, 7, 128, 97};
        for (size_t block = 0; block < 90; ++block) {
            if (block == 1 || block == 26) {
                controls.freq = block == 1 ? 2300.0 : 750.0;
                controls.gain = block == 1 ? 7.0 : -4.0;
                controls.q = block == 1 ? 2.6 : 0.9;
                filter.setManualBand(controls);
                trajectory.setTarget(controls, 48000.0);
            }
            if (block == 48 || block == 65) {
                // First recall interrupts a ramp. The second follows a settled
                // one-sample block, so its history straddles two host callbacks.
                controls.freq = block == 48 ? 3700.0 : 1240.0;
                controls.q = block == 48 ? 4.0 : 1.1;
                filter.restoreParameters(controls);
                trajectory.start(controls);
            }
            const size_t length = sizes[block % sizes.size()];
            std::array<std::array<double, 128>, 2> expected{};
            for (size_t offset = 0; offset < length; offset += 32) {
                const size_t count = std::min<size_t>(32, length - offset);
                coefficientSource.forceUpdate(trajectory.current());
                const auto& coeff = coefficientSource.getCoeff()[0];
                for (size_t j = 0; j < count; ++j, ++frame) {
                    for (size_t c = 0; c < 2; ++c) {
                        const double input = 0.25 * std::sin(static_cast<double>(frame) *
                                                            (c == 0 ? 0.1245 : 0.398));
                        const double output = coeff[2] * input + coeff[3] * x1[c] + coeff[4] * x2[c]
                                              - coeff[0] * y1[c] - coeff[1] * y2[c];
                        x2[c] = x1[c];
                        x1[c] = input;
                        y2[c] = y1[c];
                        y1[c] = output;
                        audio[c][offset + j] = input;
                        expected[c][offset + j] = block % 7 == 0 ? input : output;
                    }
                }
                trajectory.advance(static_cast<int>(count));
            }
            if (block % 7 == 0)
                filter.process<true>(channels, length);
            else
                filter.process(channels, length);
            for (size_t c = 0; c < 2; ++c)
                for (size_t j = 0; j < length; ++j)
                    if (std::abs(audio[c][j] - expected[c][j]) > 1.e-10)
                        throw std::runtime_error("Manual band processing lost the signal history at a control boundary");
        }
    };
    for (const auto shape : {kPeak, kLowShelf, kHighShelf, kHighPass})
        verifySection(shape);
}
