#include "Dsp/StyleDispatch.h"
#include <iostream>
#include <memory>

namespace
{
void checkEnvelopeSpeakerGeometry()
{
    constexpr auto capacity = adil::BlockEngine::maximumFrames;
    for (const auto channels : {2U, 3U, 5U})
        for (const auto explicitLayout : {false, true})
        {
            auto mono = std::make_unique<adil::EngineBank>();
            auto stereo = std::make_unique<adil::EngineBank>();
            auto scalar = std::make_unique<adil::EngineBank>();
            auto blocked = std::make_unique<adil::EngineBank>();
            mono->prepare(48000.0, 1);
            stereo->prepare(48000.0, 2);
            scalar->prepare(48000.0, channels);
            blocked->prepare(48000.0, channels);
            adil::BlockEngine block(*blocked);
            block.prepare(channels);
            std::array<float, capacity> input{}, singleExpected{}, pairExpected{}, link{};
            const auto isPair = [=](std::size_t channel)
            {
                return explicitLayout ? channels > 2 && channel < 2 : channels == 2;
            };
            for (std::size_t first = 0, iteration = 0; first < 4096; ++iteration)
            {
                const auto frames = std::min<std::size_t>(4096 - first,
                    std::array<std::size_t, 4>{1, 9, 37, capacity}[iteration % 4]);
                if (explicitLayout)
                {
                    std::vector<adil::EngineBank::ChannelGroup> groups(channels);
                    const auto linked = iteration % 2 != 0;
                    for (std::size_t channel = 0; channel < channels; ++channel)
                        groups[channel] = {linked || isPair(channel) ? 0 : static_cast<int>(channel),
                                           linked, isPair(channel)};
                    scalar->setChannelGroups(groups);
                    blocked->setChannelGroups(groups);
                }
                for (std::size_t sample = 0; sample < frames; ++sample)
                {
                    const auto time = first + sample;
                    input[sample] = static_cast<float>((time / 137 % 3 == 0 ? 0.6 : 11.4) + 0.21 * std::sin(time * 0.023));
                    const auto value = adil::Frame(input[sample]);
                    singleExpected[sample] = mono->envelope(0, value, 0.017f, 0.23f, 0.72f, 1.31f, 0.08f, 0.04f)[0];
                    pairExpected[sample] = stereo->envelope(0, value, 0.017f, 0.23f, 0.72f, 1.31f, 0.08f, 0.04f)[0];
                    const auto output = scalar->envelope(0, value, 0.017f, 0.23f, 0.72f, 1.31f, 0.08f, 0.04f);
                    for (std::size_t channel = 0; channel < channels; ++channel)
                    {
                        const auto expected = isPair(channel) ? pairExpected[sample] : singleExpected[sample];
                        if (std::bit_cast<std::uint32_t>(output[channel]) != std::bit_cast<std::uint32_t>(expected))
                            throw std::runtime_error("Scalar envelope arithmetic must follow physical speaker pairing independently of links");
                    }
                }
                adil::blocked::Frame source;
                source.values = input.data();
                block.begin(frames, link.data(), link.data());
                const auto output = block.envelope(0, source, 0.017f, 0.23f, 0.72f, 1.31f, 0.08f, 0.04f);
                for (std::size_t sample = 0; sample < frames; ++sample)
                    for (std::size_t channel = 0; channel < channels; ++channel)
                    {
                        const auto expected = isPair(channel) ? pairExpected[sample] : singleExpected[sample];
                        if (std::bit_cast<std::uint32_t>(output.at(sample, channel)) != std::bit_cast<std::uint32_t>(expected))
                            throw std::runtime_error("Blocked envelope arithmetic must follow physical speaker pairing independently of links");
                    }
                first += frames;
            }
        }
    std::cout << "PASS singleton/mono and paired/stereo envelope invariance, default geometry, and changing detector links\n";
}

void checkIndependentSpeakerEnvelope()
{
    constexpr std::size_t channels = 12, capacity = 257;
    auto reference = std::make_unique<adil::EngineBank>();
    auto processor = std::make_unique<adil::EngineBank>();
    auto groups = std::array<adil::EngineBank::ChannelGroup, channels>{};
    for (std::size_t ch = 0; ch < channels; ++ch)
    {
        const bool pair = ch != 2 && ch != 3;
        groups[ch] = {pair ? static_cast<int>(ch / 2) : static_cast<int>(channels + ch), pair, pair};
    }
    for (auto* engine : {reference.get(), processor.get()})
    {
        engine->prepare(768000.0, channels);
        engine->setChannelGroups(groups);
    }
    adil::BlockEngine block(*processor);
    block.prepare(channels);
    std::array<float, capacity * channels> input{}, attack{};
    std::array<float, capacity> sharedRelease{}, link{};
    std::size_t elapsed = 0;
    for (const std::size_t count : {1, 63, 64, 65, 127, 128, 129, 257})
    {
        for (std::size_t frame = 0; frame < count; ++frame)
        {
            sharedRelease[frame] = 0.003f + static_cast<float>(frame % 33) * 0.0007f;
            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                const auto index = frame * channels + ch;
                input[index] = static_cast<float>(((elapsed + frame) * (31 + ch * 11)) % 979) / 123.0f;
                attack[index] = static_cast<float>((ch + frame) % 7) * 0.00018f;
            }
        }
        adil::blocked::Frame levels, attacks, releases;
        levels.values = input.data();
        levels.count = channels;
        attacks.values = attack.data();
        attacks.count = channels;
        releases.values = sharedRelease.data();
        block.begin(count, link.data(), link.data());
        const auto actual = block.envelope(0, levels, attacks, releases, 0.72f, 1.31f, 0.08f, 0.04f);
        for (std::size_t frame = 0; frame < count; ++frame)
        {
            auto scalarLevels = adil::Frame::channels(channels);
            auto scalarAttacks = adil::Frame::channels(channels);
            std::copy_n(input.data() + frame * channels, channels, scalarLevels.values.begin());
            std::copy_n(attack.data() + frame * channels, channels, scalarAttacks.values.begin());
            const auto expected = reference->envelope(0, scalarLevels, scalarAttacks, sharedRelease[frame], 0.72f, 1.31f, 0.08f, 0.04f);
            for (std::size_t ch = 0; ch < channels; ++ch)
                if (std::bit_cast<std::uint32_t>(actual.at(frame, ch)) != std::bit_cast<std::uint32_t>(expected[ch]))
                    throw std::runtime_error("Each physical speaker must retain its own envelope across odd block boundaries");
        }
        elapsed += count;
    }
}


void checkStereoDetectorLinking()
{
    auto engine = std::make_unique<adil::EngineBank>();
    engine->prepare(48000.0, 2);
    adil::BlockEngine block(*engine);
    block.prepare(2);
    std::array<float, adil::BlockEngine::maximumFrames * 2> audio{};
    std::array<float, adil::BlockEngine::maximumFrames> transient{}, release{};
    std::uint32_t random = 179037;
    for (int trial = 0; trial < 1024; ++trial)
    {
        const auto frames = static_cast<std::size_t>(1 + trial % adil::BlockEngine::maximumFrames);
        const auto style = trial % 8;
        const auto slot = (trial / 8) % 8;
        const auto shared = (trial / 64) % 2 != 0;
        engine->setLinkControls(style, 0.5f, 0.5f);
        const std::array<adil::EngineBank::ChannelGroup, 2> groups{{{0, shared, true}, {0, shared, true}}};
        engine->setChannelGroups(groups);
        for (std::size_t sample = 0; sample < frames; ++sample)
        {
            random = random * 1664525u + 1013904223u;
            transient[sample] = trial % 3 == 0 ? static_cast<float>(random & 0xffffu) / 65535.0f : 0.5f;
            release[sample] = trial % 5 == 0 ? static_cast<float>((random >> 16) & 0xffffu) / 65535.0f : 0.5f;
            for (std::size_t channel = 0; channel < 2; ++channel)
            {
                random = random * 1664525u + 1013904223u;
                auto bits = (random & 0x807fffffu) | ((112u + ((random >> 23) % 32u)) << 23);
                if ((random & 31u) == 0) bits &= 0x80000000u;
                audio[sample * 2 + channel] = std::bit_cast<float>(bits);
            }
        }
        adil::blocked::Frame input;
        input.count = 2;
        input.values = audio.data();
        block.begin(frames, transient.data(), release.data());
        const auto output = block.detector(slot, input, -180.0f, 0.0f, 0.0f, 100.0f, 1000.0f, 1, false);
        for (std::size_t sample = 0; sample < frames; ++sample)
        {
            const auto control = slot == 0 || (slot == 2 && style == 2) ? transient[sample]
                : slot == 3 && style != 5 ? 0.5f : release[sample];
            const auto pairAmount = std::min(2.0f * control, 1.0f);
            const auto sharedAmount = std::clamp(2.0f * control - 1.0f, 0.0f, 1.0f);
            const auto left = std::abs(audio[sample * 2]);
            const auto right = std::abs(audio[sample * 2 + 1]);
            const auto maximum = std::max(left, right);
            for (std::size_t channel = 0; channel < 2; ++channel)
            {
                const auto current = channel == 0 ? left : right;
                const auto paired = current + pairAmount * (maximum - current);
                const auto linked = shared ? paired + sharedAmount * (maximum - paired) : paired;
                const auto expected = std::clamp(adil::approximateDecibels(linked) + 180.0f, 0.0f, 1000.0f);
                if (std::bit_cast<std::uint32_t>(expected) != std::bit_cast<std::uint32_t>(output.at(sample, channel)))
                    throw std::runtime_error("Stereo link detector must retain scalar interpolation order");
            }
        }
    }
}

void checkSurroundDetectorLinking()
{
    constexpr std::size_t channels = 12, frames = 31;
    auto engine = std::make_unique<adil::EngineBank>();
    engine->prepare(768000.0, channels);
    adil::BlockEngine block(*engine);
    block.prepare(channels);
    std::array<adil::EngineBank::ChannelGroup, channels> groups{};
    std::array<float, frames * channels> audio{};
    std::array<float, frames> transient{}, release{};
    for (std::size_t sample = 0; sample < frames; ++sample)
    {
        transient[sample] = static_cast<float>(sample) / static_cast<float>(frames - 1);
        release[sample] = 1.0f - transient[sample];
        for (std::size_t channel = 0; channel < channels; ++channel)
            audio[sample * channels + channel] = static_cast<float>(static_cast<int>((sample * 19 + channel * 37) % 173) - 85) / 100.0f;
    }
    adil::blocked::Frame input;
    input.values = audio.data();
    input.count = channels;
    constexpr std::array<int, channels> grouped{83, 83, 83, -9, 0, 0, 19, 19, 121, -7, 121, -7};
    for (int configuration = 0; configuration < 7; ++configuration)
    {
        for (std::size_t channel = 0; channel < channels; ++channel)
        {
            const int pair = configuration < 2 ? static_cast<int>(channel) : configuration == 4 ? -33 : grouped[channel];
            const int assignedPair = configuration == 6 && channel != 2 && channel != 3
                ? static_cast<int>(channel / 2) : configuration == 6 ? static_cast<int>(channels + channel) : pair;
            groups[channel] = {assignedPair, (channel + static_cast<std::size_t>(configuration)) % 4 != 0, channel != 2 && channel != 3};
        }
        engine->setChannelGroups(groups);
        for (const int slot : {0, 1, 3})
        {
            engine->setLinkControls(0, 0.5f, 0.5f);
            block.begin(frames, transient.data(), release.data());
            const auto actual = block.detector(slot, input, -180.0f, 0.0f, 0.0f, 100.0f, 1000.0f, 1, false);
            for (std::size_t sample = 0; sample < frames; ++sample)
            {
                auto scalarInput = adil::Frame::channels(channels);
                std::copy_n(audio.data() + sample * channels, channels, scalarInput.values.begin());
                engine->setLinkControls(0, transient[sample], release[sample]);
                const auto expected = engine->detector(slot, scalarInput, -180.0f, 0.0f, 0.0f, 100.0f, 1000.0f, 1, false);
                for (std::size_t channel = 0; channel < channels; ++channel)
                    if (std::bit_cast<std::uint32_t>(actual.at(sample, channel)) != std::bit_cast<std::uint32_t>(expected[channel]))
                        throw std::runtime_error("Surround detector changed on a link or speaker group edit");
            }
        }
    }
}

void checkBlockEngine(int selectedStyle, std::size_t channels)
{
    const auto style = static_cast<adil::Style>(selectedStyle);
    auto reference = std::make_unique<adil::EngineBank>();
    auto candidate = std::make_unique<adil::EngineBank>();
    for (auto* engine : {reference.get(), candidate.get()})
    {
        engine->prepare(48000.0, channels);
        engine->setLinkControls(selectedStyle, 0.5f, 0.5f);
    }
    auto zero = adil::Frame::channels(channels);
    zero.setShadow(zero);
    const adil::programs::Controls initial{-0.001f, 0.25f, 0.5f, 0.04f};
    adil::processStyle(style, *reference, initial, zero, zero);
    adil::processStyle(style, *candidate, initial, zero, zero);
    reference->reset();
    candidate->reset();
    adil::BlockEngine block(*candidate);
    block.prepare(channels);
    constexpr std::size_t total = 8192;
    const auto capacity = adil::BlockEngine::maximumFrames;
    std::vector<float> key(capacity * channels), main(capacity * channels), expected(capacity * channels), shadow(expected), reductions(expected);
    std::array<std::array<float, capacity>, 6> controls;
    double squared = 0.0, maximum = 0.0, meterMaximum = 0.0;
    auto audio = adil::Frame::channels(channels);
    auto shadowFrame = audio;
    for (std::size_t first = 0, iteration = 0; first < total; ++iteration)
    {
        const auto frames = std::min(total - first, std::array<std::size_t, 4>{7, 31, 127, capacity}[iteration % 4]);
        for (std::size_t sample = 0; sample < frames; ++sample)
        {
            const auto time = first + sample;
            const auto weight = static_cast<float>(std::min<std::size_t>(2000, time > 3000 ? time - 3000 : 0)) / 2000.0f;
            controls[0][sample] = -0.001f - 3.0f * weight;
            controls[1][sample] = 0.25f + 0.1f * weight;
            controls[2][sample] = 0.5f + 0.4f * weight;
            controls[3][sample] = 0.04f;
            controls[4][sample] = 0.5f - 0.2f * weight;
            controls[5][sample] = 0.5f - 0.1f * weight;
            for (std::size_t channel = 0; channel < channels; ++channel)
            {
                const auto index = sample * channels + channel;
                key[index] = time < 1000 || time > 6500 ? 0.05f : static_cast<float>(1.8 * std::sin(time * 0.13 + channel * 0.3));
                main[index] = static_cast<float>(0.6 * std::sin(time * 0.071 + channel * 0.2));
                audio.values[channel] = key[index];
                shadowFrame.values[channel] = main[index];
            }
            audio.setShadow(shadowFrame);
            reference->setLinkControls(selectedStyle, controls[4][sample], controls[5][sample]);
            reference->beginFrame();
            const adil::programs::Controls current{controls[0][sample], controls[1][sample], controls[2][sample], controls[3][sample]};
            const auto value = adil::processStyle(style, *reference, current, audio, audio);
            for (std::size_t channel = 0; channel < channels; ++channel)
            {
                const auto index = sample * channels + channel;
                expected[index] = value[channel];
                shadow[index] = value.shadow(channel);
                reductions[index] = reference->getReduction(channel);
            }
        }
        adil::blocked::Frame audioBlock;
        audioBlock.values = key.data();
        audioBlock.shadowValues = main.data();
        audioBlock.hasShadow = true;
        audioBlock.count = channels;
        adil::blocked::Controls current;
        const std::array fields{&current.threshold_db, &current.attack_seconds, &current.release_seconds, &current.lookahead_fraction};
        for (std::size_t field = 0; field < fields.size(); ++field)
        {
            fields[field]->values = controls[field].data();
            if (std::all_of(controls[field].begin(), controls[field].begin() + frames,
                            [&](float value) { return value == controls[field][0]; }))
            {
                fields[field]->values = nullptr;
                fields[field]->scalar = controls[field][0];
            }
        }
        block.begin(frames, controls[4].data(), controls[5].data());
        const auto value = adil::processStyleBlock(style, block, current, audioBlock, audioBlock);
        for (std::size_t sample = 0; sample < frames; ++sample)
            for (std::size_t channel = 0; channel < channels; ++channel)
            {
                const auto index = sample * channels + channel;
                const auto audioDifference = static_cast<double>(expected[index]) - value.at(sample, channel);
                const auto shadowDifference = static_cast<double>(shadow[index]) - value.shadow(sample, channel);
                if (!std::isfinite(audioDifference) || !std::isfinite(shadowDifference))
                    throw std::runtime_error("Block engine must produce finite audio");
                maximum = std::max({maximum, std::abs(audioDifference), std::abs(shadowDifference)});
                squared += audioDifference * audioDifference + shadowDifference * shadowDifference;
                meterMaximum = std::max(meterMaximum, static_cast<double>(std::abs(reductions[index] - block.reduction(sample, channel))));
            }
        first += frames;
    }
    if (maximum > 1e-6 || std::sqrt(squared / (2 * total * channels)) > 1e-7 || meterMaximum > 1e-6)
        throw std::runtime_error("Block graph must preserve scalar audio, sidechain shadow, and reduction");
}
template<typename Expression>
std::size_t verifyBlockExpression(adil::BlockEngine& block, const Expression& expression, std::size_t frames)
{
    const auto result = block.capture(expression);
    const auto width = std::max<std::size_t>(1, expression.count);
    if (result.count != expression.count || result.hasShadow != expression.hasShadow)
        throw std::runtime_error("Expression metadata mismatch");
    for (std::size_t sample = 0; sample < frames; ++sample)
        for (std::size_t channel = 0; channel < width; ++channel)
        {
            if (std::bit_cast<std::uint32_t>(result.at(sample, channel)) != std::bit_cast<std::uint32_t>(expression.at(sample, channel)))
                throw std::runtime_error("Expression value is not bit-identical");
            if (expression.hasShadow && std::bit_cast<std::uint32_t>(result.shadow(sample, channel)) != std::bit_cast<std::uint32_t>(expression.shadow(sample, channel)))
                throw std::runtime_error("Expression shadow is not bit-identical");
        }
    return frames * width;
}

void checkBlockExpressions()
{
    std::size_t checked = 0;
    std::uint32_t random = 0x12945bafu;
    const auto next = [&]()
    {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        return static_cast<float>(static_cast<std::int32_t>(random)) / 2147483648.0f;
    };
    for (const auto width : {1U, 2U, 6U, 64U})
    {
        auto engine = std::make_unique<adil::EngineBank>();
        engine->prepare(48000.0, width);
        adil::BlockEngine block(*engine);
        block.prepare(width);
        std::array<float, adil::BlockEngine::maximumFrames> controls, link{};
        std::vector<float> primary(controls.size() * width), shadow(primary.size()), secondary(primary.size());
        for (int repeat = 0; repeat < 4; ++repeat)
            for (const auto frames : {1U, 7U, 127U, 511U, 512U})
            {
                for (auto& value : primary) value = next() * 10.0f;
                for (auto& value : shadow) value = next() * 3.0f;
                for (auto& value : secondary) value = next();
                for (auto& value : controls) value = next();
                primary[0] = repeat % 2 == 0 ? 0.0f : -0.0f;
                shadow[0] = repeat % 2 == 0 ? -0.0f : 0.0f;
                adil::blocked::Frame first, second, control;
                first.values = primary.data(); first.shadowValues = shadow.data(); first.count = width; first.hasShadow = true;
                second.values = secondary.data(); second.count = width;
                control.values = controls.data();
                block.begin(frames, link.data(), link.data());
                const auto bounded = adil::blocked::clip(adil::blocked::add32(adil::blocked::mul32(first, control), second), -1.0, 1.0);
                checked += verifyBlockExpression(block, bounded, frames);
                const auto merged = adil::blocked::minimum(adil::blocked::maximum(first, second), control);
                checked += verifyBlockExpression(block, merged, frames);
                const auto mixed = adil::blocked::linear_crossfade(adil::blocked::mul32(first, 0.713f), second, control);
                checked += verifyBlockExpression(block, mixed, frames);
                const auto preciseBound = adil::blocked::clip(first, -0.1234567890123, 0.987654321234);
                checked += verifyBlockExpression(block, preciseBound, frames);
                const auto audio = adil::blocked::add32(adil::blocked::mul32(first, control), second);
                checked += verifyBlockExpression(block, audio, frames);
            }
    }
    std::cout << "PASS " << checked << " expression values plus shadow, exact scalar order, stereo controls and multichannel fallback\n";
}

}

void runBlockEngineTests()
{
    checkEnvelopeSpeakerGeometry();
    checkIndependentSpeakerEnvelope();
    checkStereoDetectorLinking();
    checkSurroundDetectorLinking();
    checkBlockExpressions();
    auto engine = std::make_unique<adil::EngineBank>();
    engine->prepare(48000.0, 2);
    adil::BlockEngine block(*engine);
    block.prepare(2);
    std::array<float, adil::BlockEngine::maximumFrames> link{};
    link.fill(0.5f);
    block.begin(link.size(), link.data(), link.data());
    adil::blocked::Frame silence(0.0f);
    silence.count = 2;
    const auto captured = block.capture(adil::blocked::add32(silence, 0.0f));
    if (!captured.constant() || captured.count != 2 || captured.at(0, 1) != 0.0f)
        throw std::runtime_error("Constant expression capture must preserve channel dimensionality");
    const auto neutral = block.envelope(0, captured, 0.01f, 0.1f, 1.0f, 1.0f, 0.0f, 0.0f);
    if (!neutral.constant() || neutral.count != 2 || neutral.at(link.size() - 1, 1) != 0.0f)
        throw std::runtime_error("Neutral envelope blocks must remain stereo without materialization");
    for (int style = 0; style < 8; ++style)
        for (const auto channels : {1U, 2U, 6U, 64U}) checkBlockEngine(style, channels);
    std::cout << "PASS block graph equivalence for eight styles, odd blocks, automation, sidechain shadow, and 1/2/6/64 channels\n";
}
