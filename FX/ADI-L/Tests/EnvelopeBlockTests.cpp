#include "Dsp/EnvelopePrimitives.h"
#include <iostream>

namespace
{
using View = adil::AdaptiveEnvelope::StereoBlockView;
using Controls = std::array<View, 7>;
using States = std::array<adil::AdaptiveEnvelope, 2>;

bool pairedAt(const Controls& controls, std::size_t sample)
{
    return controls[3].channels == 0 && controls[4].channels == 0
        && (std::abs(controls[3].at(sample, 0) - 1.0f) > adil::envelopeEpsilon
            || std::abs(controls[4].at(sample, 0) - 1.0f) > adil::envelopeEpsilon
            || controls[5].channels != 0 || controls[6].channels != 0
            || std::abs(controls[5].at(sample, 0)) > adil::envelopeEpsilon
            || std::abs(controls[6].at(sample, 0)) > adil::envelopeEpsilon);
}

Controls offsetControls(Controls controls, std::size_t offset)
{
    for (auto& view : controls)
        if (view.values != nullptr) view.values += offset * std::max<std::size_t>(1, view.channels);
    return controls;
}

void processScalar(States& states, std::size_t frames, const Controls& controls, float* output)
{
    for (std::size_t sample = 0; sample < frames; ++sample)
        for (std::size_t channel = 0; channel < states.size(); ++channel)
            output[sample * 2 + channel] = states[channel].process(controls[0].at(sample, channel),
                controls[1].at(sample, channel), controls[2].at(sample, channel), controls[3].at(sample, channel),
                controls[4].at(sample, channel), controls[5].at(sample, channel), controls[6].at(sample, channel), pairedAt(controls, sample),
                controls[3].channels == 0 && controls[4].channels == 0
                    && controls[5].channels == 0 && controls[6].channels == 0);
}

void processStereo(States& states, std::size_t frames, const Controls& controls, float* output)
{
    adil::AdaptiveEnvelope::processStereo(states[0], states[1], frames, controls[0], controls[1], controls[2],
        controls[3], controls[4], controls[5], controls[6], output);
}

void compare(const Controls& controls, std::size_t frames, double rate, std::size_t block)
{
    States scalar, stereo;
    for (auto& state : scalar) state.prepare(rate);
    for (auto& state : stereo) state.prepare(rate);
    std::vector<float> expected(frames * 2), actual(frames * 2);
    processScalar(scalar, frames, controls, expected.data());
    processStereo(stereo, 0, controls, nullptr);
    processScalar(stereo, 3, controls, actual.data());
    for (std::size_t offset = 3; offset < frames; offset += block)
    {
        const auto count = std::min(block, frames - offset);
        const auto current = offsetControls(controls, offset);
        if ((offset / block) % 13 == 3) processScalar(stereo, count, current, actual.data() + offset * 2);
        else processStereo(stereo, count, current, actual.data() + offset * 2);
    }
    for (std::size_t index = 0; index < expected.size(); ++index)
        if (std::bit_cast<std::uint32_t>(expected[index]) != std::bit_cast<std::uint32_t>(actual[index]))
            throw std::runtime_error("Stereo envelope must preserve scalar arithmetic and state exactly");
    for (auto& state : scalar) state.reset();
    for (auto& state : stereo) state.reset();
    processScalar(scalar, frames, controls, expected.data());
    processStereo(stereo, frames, controls, actual.data());
    for (std::size_t index = 0; index < expected.size(); ++index)
        if (std::bit_cast<std::uint32_t>(expected[index]) != std::bit_cast<std::uint32_t>(actual[index]))
            throw std::runtime_error("Stereo envelope reset and block boundaries must preserve scalar output exactly");
}
}

void runEnvelopeBlockTests()
{
    constexpr std::size_t frames = 4099;
    std::array<std::vector<float>, 7> data;
    for (auto& values : data) values.resize(frames * 2);
    std::uint32_t random = 0xc4b1e39du;
    for (std::size_t sample = 0; sample < frames; ++sample)
        for (std::size_t channel = 0; channel < 2; ++channel)
        {
            random = random * 1664525u + 1013904223u;
            const auto fraction = static_cast<float>(random >> 8) / 16777216.0f;
            const auto index = sample * 2 + channel;
            data[0][index] = sample < 32 ? 0.0f : fraction * 20.0f;
            data[1][index] = sample % 11 == 0 ? 0.0f : fraction * 0.2f;
            data[2][index] = sample % 13 == 0 ? 1000.0f : fraction * 2.0f;
            data[3][index] = sample % 127 < 64 ? 1.0f : 0.3f;
            data[4][index] = sample % 127 < 64 ? 1.0f : 0.85f;
            data[5][index] = sample % 131 < 64 ? 0.0f : 0.02f;
            data[6][index] = sample % 137 < 64 ? 0.0f : (fraction - 0.25f) * 0.04f;
        }
    for (const auto rate : {44100.0, 48000.0, 96000.0, 1536000.0, 3072000.0})
        for (int scenario = 0; scenario < 8; ++scenario)
            for (const std::size_t block : {1u, 7u, 128u, 1024u})
            {
                Controls controls{{{data[0].data(), 0.0f, 2}, {nullptr, 0.01f, 0}, {nullptr, 0.2f, 0},
                    {nullptr, 0.4f, 0}, {nullptr, 0.75f, 0}, {nullptr, 0.0f, 0}, {nullptr, 0.03f, 0}}};
                if (scenario == 1) controls[3].scalar = controls[4].scalar = 1.0f, controls[6].scalar = 0.0f;
                if (scenario >= 2)
                {
                    controls[1] = {data[1].data(), 0.0f, 2};
                    controls[2] = {data[2].data(), 0.0f, 2};
                    controls[6] = {data[6].data(), 0.0f, 2};
                }
                if (scenario >= 3)
                {
                    controls[3] = {data[3].data(), 0.0f, 0};
                    controls[4] = {data[4].data(), 0.0f, 0};
                    controls[5] = {data[5].data(), 0.0f, 0};
                    controls[6].channels = 0;
                }
                if (scenario == 4) controls[3].channels = 2;
                if (scenario == 5) controls[0].channels = 0;
                if (scenario == 6) controls[0] = {nullptr, 2.0f, 0};
                if (scenario == 7) controls[0] = {nullptr, 0.0f, 0};
                compare(controls, frames, rate, block);
            }
    std::cout << "PASS stereo envelope bitwise equivalence, automation, scalar handoff, reset and block-size invariance\n";
}
