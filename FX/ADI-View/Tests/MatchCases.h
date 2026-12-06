#pragma once
#include "FileAuditionCases.h"
#include <iostream>

namespace adi::view::tests
{
inline bool writeMatchTone(const juce::File &path, int rate)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> output = path.createOutputStream();
    auto writer = format.createWriterFor(
        output,
        juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
    if (!writer)
        return false;
    const int frames = rate / 10;
    juce::AudioBuffer<float> block(2, frames);
    for (int n = 0; n < frames; ++n)
    {
        const float v =
            static_cast<float>(.5 * std::sin(juce::MathConstants<double>::twoPi * 1000. * n / rate));
        block.setSample(0, n, v);
        block.setSample(1, n, -v);
    }
    return writer->writeFromAudioSampleBuffer(block, 0, frames);
}
inline bool matchAtRate(const juce::File &root, int rate)
{
    const auto file = root.getChildFile("match-" + juce::String(rate) + ".wav");
    if (!writeMatchTone(file, rate))
        return false;
    const auto path = file.getFullPathName();
    using State = FileAudition::MatchState;
    const auto check = [&](double ratio, int channels, bool partial, bool gated, State expected,
                           float target) {
        FileAudition monitor;
        const FileLoop loop = partial ? FileLoop{} : FileLoop{0, rate / 10};
        monitor.setGain(-12.);
        monitor.startMatch(path, rate, loop, false, false);
        if (!partial && !waitReady(monitor, rate))
            return false;
        int sent = 0;
        const auto began = std::chrono::steady_clock::now();
        auto packetStart = began;
        int packetFrames = 0;
        auto deadline = began + std::chrono::seconds(12);
        while (monitor.matchResult().state == State::measuring && std::chrono::steady_clock::now() < deadline)
        {
            const int frames = std::min(513, 5 * rate - sent);
            if (!frames || (!partial && monitor.bufferedFrames() < static_cast<size_t>(frames + 513)) ||
                (partial && !monitor.ready()))
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            juce::AudioBuffer<float> block(channels, frames);
            for (int n = 0; n < frames; ++n)
            {
                const double amp =
                    gated && sent + n > 2 * rate && sent + n < 4 * rate ? ratio * .00001 : ratio;
                const float a = static_cast<float>(
                    amp * .5 * std::sin(juce::MathConstants<double>::twoPi * 1000. * (sent + n) / rate));
                block.setSample(0, n, a);
                if (channels == 2)
                    block.setSample(1, n, -a);
            }
            juce::AudioBuffer<float> original;
            original.makeCopyOf(block);
            monitor.process(block, rate, false);
            for (int c = 0; c < channels; ++c)
                if (std::memcmp(block.getReadPointer(c), original.getReadPointer(c),
                                sizeof(float) * static_cast<size_t>(frames)))
                    return false;
            sent += frames;
            // A busy test machine may deliver five seconds of audio slowly.
            // Bound a stalled read or result while a progressing test completes.
            deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
            // Model real audio delivery in short batches. After a delayed wake-up,
            // a host doesn't replay the elapsed wall time as a burst of callbacks.
            packetFrames += frames;
            if (packetFrames >= rate / 50)
            {
                std::this_thread::sleep_until(packetStart + std::chrono::duration<double>(
                    static_cast<double>(packetFrames) / rate));
                packetStart = std::chrono::steady_clock::now();
                packetFrames = 0;
            }
        }
        const auto result = monitor.matchResult();
        monitor.cancelMatch();
        if (result.state != expected ||
            (expected == State::matched && std::abs(result.gainDb - target) > .049))
        {
            std::cerr << "rate " << rate << " pairs " << sent << " state " << static_cast<int>(result.state)
                      << " gain " << result.gainDb << " expected " << target << "\n";
            return false;
        }
        return !monitor.hearing() && monitor.matchResult().state == State::idle;
    };
    if (!check(.25, 2, false, false, State::matched, -12.f))
        return false;
    if (rate != 48000)
        return true;
    // Opposite-polarity B sums to silence on a mono bus. A short file and an
    // inaudible programme must leave the prior user trim alone.
    if (!check(.5, 1, false, false, State::belowGate, 0) ||
        !check(0., 2, false, false, State::belowGate, 0) || !check(1., 2, true, false, State::tooShort, 0) ||
        !check(4., 2, false, false, State::matched, 6) || !check(.01, 2, false, false, State::matched, -24))
        return false;
    if (!check(1., 2, false, true, State::matched, -.5f))
        return false;
    juce::ValueTree bank("pane");
    FileAudition::setSlotGain(bank, 6, 2.33);
    FileAudition::setSlotGain(bank, 1, -25.);
    const auto recalled = juce::ValueTree::fromXml(*bank.createXml());
    if (std::abs(FileAudition::slotGain(recalled, 6) - 2.3f) > .001 ||
        FileAudition::slotGain(recalled, 1) != -24.f)
        return false;
    FileLoop::clearSlot(bank, 1);
    if (FileAudition::slotGain(bank, 1) != 0.f || FileAudition::slotGain(bank, 0) != 0.f)
        return false;
    FileAudition monitor;
    monitor.setGain(-12.);
    monitor.configure(path, rate, {0, rate / 10}, true, false);
    if (!waitReady(monitor, rate))
        return false;
    juce::AudioBuffer<float> out(2, 3000);
    out.clear();
    monitor.process(out, rate, false);
    const float probe = out.getSample(0, 2412);
    if (std::abs(probe - .5f * std::pow(10.f, -12.f / 20.f)) > .00001f)
        return false;
    const float oldGain = std::pow(10.f, -12.f / 20.f);
    monitor.setGain(0.);
    juce::AudioBuffer<float> changing(2, 1024);
    changing.clear();
    monitor.process(changing, rate, false);
    for (const int sample : {12, 492, 972})
    {
        const float expected = -.5f * (oldGain + (1.f - oldGain) * std::min(1.f, (sample + 1) / 960.f));
        if (std::abs(changing.getSample(0, sample) - expected) > .00004f)
            return false;
    }
    monitor.startMatch(path, rate, {0, rate / 10}, true, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(2020));
    if (monitor.matchResult().state != State::interrupted)
        return false;
    monitor.reset();
    return monitor.matchResult().state == State::idle;
}
} // namespace adi::view::tests
