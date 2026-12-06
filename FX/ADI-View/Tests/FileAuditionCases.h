#pragma once
#include "../Source/Processor.h"
#include "../Source/Layout.h"
#include <array>
#include <chrono>
#include <thread>

namespace adi::view::tests
{
inline bool waitReady(const FileAudition &monitor, int hz)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while ((!monitor.ready() || monitor.bufferedFrames() < static_cast<size_t>(hz * .105)) &&
           monitor.error().isEmpty() && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return monitor.ready() && monitor.bufferedFrames() >= static_cast<size_t>(hz * .105);
}
inline bool writeAuditionFile(const juce::File &file)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
    if (!writer)
        return false;
    juce::AudioBuffer<float> audio(2, 9600);
    for (int n = 0; n < audio.getNumSamples(); ++n)
    {
        float v =
            n < 960 ? .25f : static_cast<float>(.5 * std::sin(juce::MathConstants<double>::twoPi * n / 64.));
        if (n >= 480 && n < 483)
            v = std::array<float, 3>{.25f, .5f, -.25f}[static_cast<size_t>(n - 480)];
        audio.setSample(0, n, v);
        audio.setSample(1, n, -v);
    }
    return writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}
inline bool auditionAtRate(const juce::File &file, int hz)
{
    juce::MidiBuffer midi;
    Processor view(false);
    view.prepareToPlay(hz, 127);
    const auto dry = [&](int frames)
    {
        juce::AudioBuffer<float> block(2, frames);
        for (int i = 0; i < frames; ++i)
        {
            block.setSample(0, i, i % 2 == 0 ? -.0f : .8125f);
            block.setSample(1, i, i % 2 == 0 ? -.625f : .0f);
        }
        juce::AudioBuffer<float> before;
        before.makeCopyOf(block);
        view.processBlock(block, midi);
        for (int c = 0; c < 2; ++c)
            if (std::memcmp(before.getReadPointer(c), block.getReadPointer(c),
                            static_cast<size_t>(frames) * sizeof(float)))
                return false;
        return true;
    };
    if (!dry(127) || view.fileAudition.ready())
        return false;
    const auto path = file.getFullPathName();
    const FileLoop tone{64 * 17, 64 * 23};
    view.fileAudition.configure(path, hz, tone, true, false);
    if (!waitReady(view.fileAudition, hz))
        return false;
    const int fade = static_cast<int>(std::lround(.035 * hz));
    int done = 0;
    while (done < fade + 1330)
    {
        const int n = std::min(done % 2 == 0 ? 127 : 193, fade + 1330 - done);
        juce::AudioBuffer<float> block(2, n);
        block.clear();
        view.processBlock(block, midi);
        for (int j = 0; j < n; ++j)
        {
            const auto t = (done + j) * 48000. / hz;
            const auto v = .5 * std::sin(juce::MathConstants<double>::twoPi * t / 64.) *
                           std::min(1., (done + j + 1.) / fade);
            if (std::abs(block.getSample(0, j) - v) > .00020 || std::abs(block.getSample(1, j) + v) > .00020)
                return false;
        }
        done += n;
    }
    view.setNonRealtime(true);
    if (!dry(193))
        return false;
    view.setNonRealtime(false);
    view.fileAudition.configure(path, hz, {10, 390}, true, false);
    if (!waitReady(view.fileAudition, hz))
        return false;
    juce::AudioBuffer<float> steady(2, fade + 3);
    steady.clear();
    view.processBlock(steady, midi);
    if (std::abs(steady.getSample(0, fade) - .25f) > 1e-6)
        return false;
    view.fileAudition.configure(path, hz, {10, 390}, false, false);
    steady.clear();
    view.processBlock(steady, midi);
    if (std::abs(steady.getSample(0, 0) - .25 * (1. - 1. / fade)) > 1e-6 ||
        std::abs(steady.getSample(0, fade / 2) - .25 * (1. - (fade / 2 + 1.) / fade)) > 1e-5 || !dry(127))
        return false;
    if (hz == 48000)
    {
        // A stays bit-identical while the file's playback cursor supplies Live B.
        view.fileAudition.configure(path, hz, tone, false, true);
        view.fileAudition.showLiveCurve(true);
        if (!waitReady(view.fileAudition, hz) || !dry(4608))
            return false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        std::shared_ptr<const FileAudition::Curve> curve;
        while (!(curve = view.fileAudition.liveCurve()) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!curve || curve->endFrame != 4608)
            return false;
        const auto peak = std::max_element(curve->db.begin(), curve->db.end());
        if (*peak < -6.3f || *peak > -5.8f ||
            std::abs(FileProfile::frequency(static_cast<size_t>(peak - curve->db.begin())) - 750.) > 30.)
            return false;
        view.fileAudition.configure(path, hz, tone, false, false);
        if (!dry(123) || view.fileAudition.liveCurve()->endFrame != 4608)
            return false;
        view.fileAudition.configure(path, hz, {480, 483}, true, false);
        if (!waitReady(view.fileAudition, hz))
            return false;
        juce::AudioBuffer<float> block(2, fade + 203);
        block.clear();
        view.processBlock(block, midi);
        for (int n = fade; n < block.getNumSamples(); ++n)
            if (block.getSample(0, n) != std::array<float, 3>{.25f, .5f, -.25f}[static_cast<size_t>(n % 3)])
                return false;
    }
    juce::MemoryBlock saved;
    view.getStateInformation(saved);
    Processor reopened(false);
    if (!reopened.restoreState(saved.getData(), static_cast<int>(saved.getSize())) ||
        reopened.fileAudition.hearing())
        return false;
    view.fileAudition.close();
    juce::AudioBuffer<float> tail(2, fade + 2);
    tail.clear();
    view.processBlock(tail, midi);
    return !view.fileAudition.hearing() && dry(193);
}
inline bool loopRecall()
{
    auto p = pane("Reference");
    for (int slot = 0; slot < 8; ++slot)
    {
        for (int letter = 0; letter < 4; ++letter)
        {
            const auto start = 12345678901ll + slot * 512 + letter * 37;
            FileLoop::write(p, slot, letter, {start, start + 23});
        }
        FileLoop::select(p, slot, slot % 4);
    }
    auto restored = juce::ValueTree::fromXml(*p.createXml());
    for (int slot = 0; slot < 8; ++slot)
    {
        if (FileLoop::selected(restored, slot) != slot % 4)
            return false;
        for (int letter = 0; letter < 4; ++letter)
        {
            const auto start = 12345678901ll + slot * 512 + letter * 37;
            if (FileLoop::read(restored, slot, letter) != FileLoop{start, start + 23})
                return false;
        }
    }
    FileLoop::clearSlot(restored, 3);
    for (int letter = 0; letter < 4; ++letter)
        if (FileLoop::read(restored, 3, letter).valid())
            return false;
    return FileLoop::selected(restored, 3) == -1 && FileLoop::selected(restored, 4) == 0;
}
} // namespace adi::view::tests
