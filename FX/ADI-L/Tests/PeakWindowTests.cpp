#include "Dsp/BlockEngine.h"
#include <iostream>
#include <memory>

namespace
{
class ReferencePeak
{
public:
    explicit ReferencePeak(std::size_t maximum) : values(maximum + 1), maximum(maximum) {}
    void reset() { std::fill(values.begin(), values.end(), 0u); cursor = count = 0; }
    float process(float input, std::size_t window)
    {
        const auto raw = std::bit_cast<std::uint32_t>(input) & 0x7fffffffu;
        values[cursor] = raw < 0x7f800000u ? raw : 0u;
        const auto current = cursor;
        cursor = (cursor + 1) % values.size();
        count = std::min(count + 1, values.size());
        const auto available = std::min(std::min(window, maximum) + 1, count);
        auto selected = values[(current + values.size() - (available - 1)) % values.size()];
        for (auto age = available - 1; age != 0;)
        {
            --age;
            const auto value = values[(current + values.size() - age) % values.size()];
            const volatile bool replace = std::bit_cast<float>(selected) <= std::bit_cast<float>(value);
            if (replace) selected = value;
        }
        return std::bit_cast<float>(selected);
    }

private:
    std::vector<std::uint32_t> values;
    std::size_t maximum, cursor = 0, count = 0;
};

void equal(float actual, float expected)
{
    if (std::bit_cast<std::uint32_t>(actual) != std::bit_cast<std::uint32_t>(expected))
        throw std::runtime_error("Peak output must preserve exact window chronology and float bits");
}

float signal(std::size_t position)
{
    constexpr std::array<std::uint32_t, 16> patterns{0, 0x80000000u, 1, 0x80000001u,
        0x007fffffu, 0x807fffffu, 0x00800000u, 0x3f800000u, 0xbf800000u, 0x40000000u,
        0x7f800000u, 0xff800000u, 0x7fc00001u, 0xff800001u, 0x3e800000u, 0x3f800000u};
    return std::bit_cast<float>(patterns[(position / 3 + position / 19) % patterns.size()]);
}

struct FloatMode
{
#if defined(__SSE2__) || defined(_M_X64)
    unsigned original = _mm_getcsr();
    explicit FloatMode(bool flush) { _mm_setcsr((original & ~0x8040u) | (flush ? 0x8040u : 0)); }
    ~FloatMode() { _mm_setcsr(original); }
#else
    explicit FloatMode(bool) {}
#endif
};

struct MutableSource
{
    using ExpressionTag = void;
    std::size_t count = 0;
    bool hasShadow = true;
    std::uint64_t* calls = nullptr;
    std::uint64_t* shadowCalls = nullptr;
    bool constant() const noexcept { return false; }
    float at(std::size_t sample, std::size_t channel) const noexcept
    {
        ++*calls;
        return static_cast<float>((*calls * 17 + sample + channel * 3) % 127) * 0.015625f;
    }
    float shadow(std::size_t sample, std::size_t channel) const noexcept
    {
        ++*shadowCalls;
        return at(sample, channel);
    }
#if defined(__SSE2__) || defined(_M_X64)
    bool canVector(std::size_t) const noexcept { return false; }
    __m128 vectorAt(std::size_t, std::size_t, bool) const noexcept { return _mm_setzero_ps(); }
#endif
};
}

void runPeakWindowTests()
{
    // A decreasing series of alternating peaks fills the monotone queue to
    // its maximum occupancy and forces its indices around the storage ring.
    for (const auto maximum : {0U, 1U, 2U, 30U, 31U, 32U, 1023U, 1024U})
    {
        adil::PeakWindow scalar, blocked;
        scalar.prepare(maximum);
        blocked.prepare(maximum);
        ReferencePeak reference(maximum);
        adil::PeakWindow::Scratch scratch;
        std::array<float, 29> input{}, output{};
        for (unsigned offset = 0; offset < 4096; offset += static_cast<unsigned>(input.size()))
        {
            const auto window = offset % 3 == 0 ? maximum : maximum / 2;
            for (std::size_t i = 0; i < input.size(); ++i)
                input[i] = (offset + i) % 2 == 0 ? static_cast<float>(8192 - offset - i) : 0.0f;
            blocked.processBuffer(input.data(), 1, output.data(), 1, input.size(), window, scratch);
            for (std::size_t i = 0; i < input.size(); ++i)
            {
                const auto expected = reference.process(input[i], window);
                equal(scalar.process(input[i], window), expected);
                equal(output[i], expected);
            }
        }
    }
    for (const auto flush : {false, true})
    {
        FloatMode mode(flush);
        for (const auto maximum : {0U, 1U, 17U, 127U})
            for (const auto stride : {1U, 2U, 6U})
                for (const auto blockSize : {1U, 7U, 512U, 1024U})
                {
                    adil::PeakWindow peak;
                    peak.prepare(maximum);
                    ReferencePeak reference(maximum);
                    adil::PeakWindow::Scratch scratch;
                    std::vector<float> input(1031 * stride), output(input.size()), expected(input.size());
                    for (std::size_t sample = 0; sample < 1031; ++sample) input[sample * stride] = signal(sample);
                    for (std::size_t offset = 0; offset < 1031;)
                    {
                        const auto frames = std::min<std::size_t>(blockSize, 1031 - offset);
                        const auto window = offset % 5 == 0 ? maximum : maximum / 2;
                        for (std::size_t sample = 0; sample < frames; ++sample)
                            expected[(offset + sample) * stride] = reference.process(input[(offset + sample) * stride], window);
                        peak.processBuffer(input.data() + offset * stride, stride, output.data() + offset * stride,
                            stride, frames, window, scratch);
                        for (std::size_t sample = 0; sample < frames; ++sample)
                            equal(output[(offset + sample) * stride], expected[(offset + sample) * stride]);
                        offset += frames;
                    }
                    for (std::size_t sample = 0; sample < 257; ++sample)
                        equal(peak.process(signal(sample), sample % 173), reference.process(signal(sample), sample % 173));
                    peak.reset();
                    reference.reset();
                    peak.processBuffer(nullptr, 0, nullptr, 0, 0, maximum, scratch);
                    for (std::size_t sample = 0; sample < 1031; ++sample)
                        expected[sample * stride] = reference.process(input[sample * stride], maximum);
                    peak.processBuffer(input.data(), stride, input.data(), stride, 1031, maximum, scratch);
                    for (std::size_t sample = 0; sample < 1031; ++sample) equal(input[sample * stride], expected[sample * stride]);
                    peak.reset();
                    reference.reset();
                    peak.processConstantBuffer(0.0f, output.data(), stride, 1031, maximum, scratch);
                    for (std::size_t sample = 0; sample < 1031; ++sample)
                        equal(output[sample * stride], reference.process(0.0f, maximum));
                    equal(peak.process(2.0f, maximum), reference.process(2.0f, maximum));
                }
    }
    std::cout << "PASS peak spans, exact ties, sanitization, history growth/shrink, reset, overlap and continuation\n";
}

void runPeakAdapterTests()
{
    for (const auto flush : {false, true})
    {
        FloatMode mode(flush);
        for (const auto channelCount : {1U, 2U, 6U, 64U})
        {
            auto engine = std::make_unique<adil::EngineBank>();
            engine->prepare(48000.0, channelCount);
            adil::BlockEngine block(*engine);
            block.prepare(channelCount);
            std::array<float, adil::BlockEngine::maximumFrames> links{};
            std::vector<float> input(links.size() * channelCount), expected(input.size());
            for (std::size_t index = 0; index < input.size(); ++index) input[index] = signal(index);
            for (const auto shared : {false, true})
                for (const auto frames : {1U, 7U, 31U, 512U})
                {
                    engine->reset();
                    adil::blocked::Frame source;
                    source.count = shared ? 0 : channelCount;
                    source.values = input.data();
                    source.shadowValues = input.data();
                    source.hasShadow = true;
                    const auto expression = adil::blocked::maximum(
                        adil::blocked::mul32(source, 0.75f), adil::blocked::clip(adil::blocked::add32(source, 0.125f), -2.0, 2.0));
                    for (std::size_t channel = 0; channel < channelCount; ++channel)
                    {
                        ReferencePeak reference(2408);
                        for (std::size_t sample = 0; sample < frames; ++sample)
                            expected[sample * channelCount + channel] = reference.process(expression.at(sample, channel), 9);
                    }
                    block.begin(frames, links.data(), links.data());
                    const auto result = block.peak(0, expression, 0.2f);
                    for (std::size_t sample = 0; sample < frames; ++sample)
                        for (std::size_t channel = 0; channel < channelCount; ++channel)
                            equal(result.at(sample, channel), expected[sample * channelCount + channel]);

                    engine->reset();
                    std::uint64_t calls = 0, shadowCalls = 0, expectedCalls = 0, expectedShadowCalls = 0;
                    const MutableSource actual{source.count, true, &calls, &shadowCalls};
                    const MutableSource referenceSource{source.count, true, &expectedCalls, &expectedShadowCalls};
                    const auto nested = adil::blocked::maximum(actual, -1.0f);
                    const auto referenceExpression = adil::blocked::maximum(referenceSource, -1.0f);
                    for (std::size_t channel = 0; channel < channelCount; ++channel)
                    {
                        ReferencePeak reference(2408);
                        for (std::size_t sample = 0; sample < frames; ++sample)
                            expected[sample * channelCount + channel] = reference.process(referenceExpression.at(sample, channel), 9);
                    }
                    block.begin(frames, links.data(), links.data());
                    const auto opaqueResult = block.peak(0, nested, 0.2f);
                    for (std::size_t sample = 0; sample < frames; ++sample)
                        for (std::size_t channel = 0; channel < channelCount; ++channel)
                            equal(opaqueResult.at(sample, channel), expected[sample * channelCount + channel]);
                    if (calls != expectedCalls || shadowCalls != 0)
                        throw std::runtime_error("Opaque peak expressions must retain lazy chronology without shadow evaluation");
                }
        }
    }
    std::cout << "PASS peak adapter raw stock expressions, 1/2/6/64 channels and opaque mutable fallback\n";
}
