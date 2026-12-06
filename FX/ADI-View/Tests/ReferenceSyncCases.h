#pragma once
#include "FileAuditionCases.h"

namespace adi::view::tests
{
inline float syncWave(std::int64_t feature, bool periodic = false)
{
    if (periodic)
        feature %= 173;
    auto x = static_cast<std::uint32_t>(feature);
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return static_cast<float>(static_cast<int>(x >> 16) - 32768) / 65536.f;
}
inline bool writeSyncFixture(const juce::File &file, bool periodic)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto out = format.createWriterFor(
        stream,
        juce::AudioFormatWriterOptions{}.withSampleRate(16000).withNumChannels(2).withBitsPerSample(24));
    if (!out)
        return false;
    juce::AudioBuffer<float> data(2, 8000);
    for (int at = 0; at < 35 * 16000; at += data.getNumSamples())
    {
        for (int n = 0; n < data.getNumSamples(); ++n)
        {
            const float sample = syncWave((at + n) / 8, periodic);
            data.setSample(0, n, sample);
            data.setSample(1, n, sample * .625f);
        }
        if (!out->writeFromAudioSampleBuffer(data, 0, data.getNumSamples()))
            return false;
    }
    return true;
}
inline bool syncAtRate(const juce::File &file, int hz, bool periodic = false, bool silence = false,
                       int queryFeature = 44690, int hostSeconds = 19, bool unrelated = false,
                       bool energyOnly = false)
{
    // Ten seconds from 22.345 s in the reference correspond to 19 s on the host timeline.
    ReferenceSync measurement;
    measurement.start(file.getFullPathName(), hz);
    juce::AudioBuffer<float> block(2, 1024);
    for (int frame = 0; frame < 10 * hz;)
    {
        const auto n = std::min(1024, 10 * hz - frame);
        block.setSize(2, n, false, false, true);
        for (int k = 0; k < n; ++k)
        {
            const auto index = (static_cast<std::int64_t>(frame + k) * 2000) / hz;
            const float phase = energyOnly && (index & 1) != 0 ? -1.f : 1.f;
            const float val = silence ? 0.f : -.34f * phase * syncWave(queryFeature + index, periodic);
            block.setSample(0, k, val);
            block.setSample(1, k, silence ? 0.f : val + .04f * syncWave(index + 99237));
        }
        measurement.capture(block, hz, static_cast<std::int64_t>(hostSeconds) * hz + frame);
        frame += n;
    }
    using State = ReferenceSync::State;
    auto r = measurement.poll();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (r.state == State::searching && std::chrono::steady_clock::now() < until)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        r = measurement.poll();
    }
    const double expectedOffset = static_cast<double>(queryFeature) / 2000. - hostSeconds;
    const bool ok = (periodic || silence || unrelated)
                        ? r.state == State::noMatch
                        : r.state == State::matched && std::abs(r.offsetSeconds - expectedOffset) < .00051;
    if (!ok)
        std::cerr << "sync rate " << hz << " state " << static_cast<int>(r.state) << " offset "
                  << r.offsetSeconds << "\n";
    return ok;
}
inline bool syncTransport(const juce::File &file)
{
    const auto path = file.getFullPathName();
    constexpr int hz = 48000;
    juce::ValueTree node("reference");
    FileLoop::write(node, 0, 0, {100, 400});
    FileLoop::select(node, 0, 0);
    FileAudition::setSlotOffset(node, 0, .125);
    const auto recalled = juce::ValueTree::fromXml(*node.createXml());
    if (FileLoop::selected(recalled, 0) != -1 || FileAudition::slotOffset(recalled, 0) != .125 ||
        !FileLoop::read(recalled, 0, 0).valid() || FileAudition::slotOffset(recalled, 1))
        return false;
    FileLoop::select(node, 0, 0);
    if (FileAudition::slotOffset(node, 0))
        return false;
    FileAudition monitor;
    monitor.configure(path, hz, {}, true, false, .125);
    juce::AudioBuffer<float> audio(2, 96);
    std::int64_t last = 0;
    for (auto origin : {480000LL, 120000LL, 870000LL})
    {
        audio.clear();
        monitor.process(audio, hz, false, origin);
        // The reader services seek asynchronously. Give it time even when an old page is still published.
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (monitor.bufferedFrames() < 5100 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto at = origin + 96;
        while (at < origin + 4000)
        {
            audio.clear();
            monitor.process(audio, hz, false, at);
            if (at > origin + 3500)
                for (int k = 0; k < audio.getNumSamples(); k += 24)
                {
                    const auto feature = (at + k + hz / 8) / 24;
                    if (std::abs(audio.getSample(0, k + 12) - syncWave(feature)) > 1e-5f)
                        return false;
                }
            at += audio.getNumSamples();
        }
        last = at;
    }
    for (int i = 0; i < 50; ++i)
    {
        audio.clear();
        monitor.process(audio, hz, false, {});
    }
    if (audio.getMagnitude(0, audio.getNumSamples()) != 0.f)
        return false;
    ReferenceSync measurement;
    measurement.start(path, hz);
    measurement.capture(audio, hz, last);
    measurement.capture(audio, hz, last + 400);
    if (measurement.poll().state != ReferenceSync::State::interrupted)
        return false;
    measurement.cancel();
    return !measurement.armed();
}
} // namespace adi::view::tests
