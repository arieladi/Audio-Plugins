#include "LoudnessMeter.h"
#include <bit>
#include <iostream>

namespace
{
void compareLoudnessSnapshots(const adil::LoudnessMeter& stereo, const adil::LoudnessMeter& generic)
{
    const auto values = [](const auto& meter)
    {
        const auto snapshot = meter.snapshot();
        return std::array{snapshot.momentary, snapshot.shortTerm, snapshot.integrated, snapshot.range,
            snapshot.maxMomentary, snapshot.maxShortTerm, snapshot.peak};
    };
    const auto actual = values(stereo);
    const auto expected = values(generic);
    for (std::size_t index = 0; index < actual.size(); ++index)
        if (std::bit_cast<std::uint32_t>(actual[index]) != std::bit_cast<std::uint32_t>(expected[index]))
            throw std::runtime_error("Stereo loudness must equal generic ordered channel summation exactly");
}
}

void runStereoLoudnessTests()
{
    for (const auto rate : {8000.0, 44100.0, 48000.0, 96000.0, 192000.0})
        for (int scenario = 0; scenario < 4; ++scenario)
        {
            adil::LoudnessMeter stereo, generic;
            const auto excluded = scenario == 1 ? 1 : -1;
            stereo.prepare(rate, 2, excluded);
            generic.prepare(rate, 3, excluded);
            if (scenario == 2)
            {
                stereo.setChannelWeight(0, 1.41); generic.setChannelWeight(0, 1.41);
                stereo.setChannelWeight(1, 4.0); generic.setChannelWeight(1, 4.0);
            }
            std::array<std::array<float, 1025>, 3> samples{};
            const auto total = static_cast<int>(rate * 4.2);
            std::uint32_t random = 0x82a193df;
            int blockIndex = 0;
            for (int first = 0; first < total;)
            {
                constexpr std::array sizes{1, 7, 31, 128, 257, 1025};
                const auto count = std::min(total - first, sizes[blockIndex % sizes.size()]);
                for (int channel = 0; channel < 2; ++channel)
                    for (int sample = 0; sample < count; ++sample)
                    {
                        random = random * 1664525u + 1013904223u;
                        auto value = (static_cast<float>(random >> 8) / 16777216.0f - 0.5f)
                            * ((first + sample) % 17000 < 12000 ? 0.8f : 0.00003f);
                        if (scenario == 3 && (first + sample) % 17 == 0)
                        {
                            const std::array exceptional{0.0f, -0.0f, 1e-40f, -1e-40f,
                                std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                                std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::max()};
                            value = exceptional[((first + sample) / 17 + channel) % exceptional.size()];
                        }
                        samples[channel][sample] = value;
                    }
                const auto nullRight = scenario == 2 && blockIndex % 7 == 3;
                const std::array<const float*, 2> stereoInput{samples[0].data(), nullRight ? nullptr : samples[1].data()};
                const std::array<const float*, 3> genericInput{stereoInput[0], stereoInput[1], samples[2].data()};
                const auto recording = scenario != 2 || (first / 6000) % 3 != 1;
                stereo.process(stereoInput.data(), count, recording);
                generic.process(genericInput.data(), count, recording);
                compareLoudnessSnapshots(stereo, generic);
                if (scenario == 2 && blockIndex == 100)
                {
                    stereo.reset(); generic.reset();
                    compareLoudnessSnapshots(stereo, generic);
                }
                first += count;
                ++blockIndex;
            }
            stereo.process(nullptr, 257); generic.process(nullptr, 257);
            compareLoudnessSnapshots(stereo, generic);
            stereo.reset(); generic.reset();
            compareLoudnessSnapshots(stereo, generic);
        }
    std::cout << "PASS stereo versus generic loudness weighting, finite handling, partitions, pause and reset\n";
}
