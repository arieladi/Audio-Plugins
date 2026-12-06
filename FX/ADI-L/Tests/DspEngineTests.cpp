#include "../Source/DspEngine.h"
#include "../Source/Dsp/Latency.h"
#include "../Source/PluginProcessor.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <iomanip>
#include <cstdlib>
#include <limits>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace engineAllocationAudit
{
thread_local bool enabled = false;
thread_local std::size_t allocations = 0, deletions = 0;
}

void* operator new(std::size_t size)
{
    if (engineAllocationAudit::enabled) ++engineAllocationAudit::allocations;
    if (auto* memory = std::malloc(std::max<std::size_t>(1, size))) return memory;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* memory) noexcept
{
    if (memory && engineAllocationAudit::enabled) ++engineAllocationAudit::deletions;
    std::free(memory);
}
void operator delete[](void* memory) noexcept { ::operator delete(memory); }
void operator delete(void* memory, std::size_t) noexcept { ::operator delete(memory); }
void operator delete[](void* memory, std::size_t) noexcept { ::operator delete(memory); }
void* operator new(std::size_t size, std::align_val_t alignment)
{
    if (engineAllocationAudit::enabled) ++engineAllocationAudit::allocations;
    const auto aligned = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    auto* memory = _aligned_malloc(std::max<std::size_t>(1, size), aligned);
#else
    auto* memory = std::aligned_alloc(aligned, ((std::max<std::size_t>(1, size) + aligned - 1) / aligned) * aligned);
#endif
    if (memory) return memory;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
void operator delete(void* memory, std::align_val_t) noexcept
{
    if (memory && engineAllocationAudit::enabled) ++engineAllocationAudit::deletions;
#if defined(_WIN32)
    _aligned_free(memory);
#else
    std::free(memory);
#endif
}
void operator delete[](void* memory, std::align_val_t alignment) noexcept { ::operator delete(memory, alignment); }
void operator delete(void* memory, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(memory, alignment); }
void operator delete[](void* memory, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(memory, alignment); }

namespace
{
void requireEngine(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void renderWithoutAllocations(adil::DspEngine& engine, float* const* channels, const float* const* sidechain,
                              int count, const adil::EngineSettings& settings,
                              const adil::DspEngine::BlockContext* blockContext = nullptr)
{
    engineAllocationAudit::allocations = engineAllocationAudit::deletions = 0;
    engineAllocationAudit::enabled = true;
    if (blockContext != nullptr) engine.process(channels, sidechain, count, settings, *blockContext);
    else engine.process(channels, sidechain, count, settings);
    engineAllocationAudit::enabled = false;
    requireEngine(engineAllocationAudit::allocations == 0 && engineAllocationAudit::deletions == 0,
                  "Audio callback must not allocate or delete objects");
}

void testImpulseAndMeters()
{
    adil::DspEngine engine;
    adil::EngineSettings settings;
    settings.styleIndex = 0;
    engine.prepare(48000.0, 127, juce::AudioChannelSet::stereo(), settings);
    const auto latency = adil::processingLatency(adil::Style::transparent, 48000.0, 1, false);
    requireEngine(engine.latencySamples() == latency, "Initial engine latency must match its processing graph");
    std::array<std::vector<float>, 2> samples{std::vector<float>(4096), std::vector<float>(4096)};
    std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
    samples[0][0] = samples[1][0] = 0.01f;
    engine.process(pointers.data(), nullptr, 4096, settings);
    for (const auto& channel : samples)
    {
        const auto maximum = std::max_element(channel.begin(), channel.end(), [](float first, float second) { return std::abs(first) < std::abs(second); });
        requireEngine(std::distance(channel.begin(), maximum) == latency, "Actual impulse delay must equal reported latency");
        requireEngine(std::abs(*maximum - 0.01f) < 1.0e-5f, "Sub-threshold impulse must pass unchanged");
        requireEngine(std::all_of(channel.begin(), channel.end(), [](float value) { return std::isfinite(value); }), "Engine output must remain finite");
    }
    for (int block = 0; block < 12; ++block)
    {
        for (auto& channel : samples) std::fill(channel.begin(), channel.end(), 0.1f);
        engine.process(pointers.data(), nullptr, 4096, settings);
    }
    auto meter = engine.getMeterSnapshot();
    requireEngine(meter.channels == 2, "Meter channel count must follow prepared layout");
    requireEngine(std::abs(meter.inputPeak[0] + 20.0f) < 0.01f && std::abs(meter.outputPeak[0] + 20.0f) < 0.1f,
                  "Peak meters must report signal dBFS");
    requireEngine(meter.rms[0] > -21.0f && meter.rms[0] < -19.9f, "RMS meter must converge on a sustained signal");
    requireEngine(meter.truePeak[0] >= meter.outputPeak[0] - 0.01f && !meter.clipping, "True-peak display must include sample peaks");
    engine.setMeteringOptions(false, true);
    engine.resetMeters();
    engine.process(pointers.data(), nullptr, 4096, settings);
    meter = engine.getMeterSnapshot();
    requireEngine(meter.inputPeak[0] == -160.0f && meter.outputPeak[0] == -160.0f && !meter.clipping,
                  "Resetting paused meters must clear their published state");
}

void testWorkerTransitions()
{
    adil::DspEngine engine;
    adil::EngineSettings settings;
    settings.styleIndex = 0;
    engine.prepare(48000.0, 256, juce::AudioChannelSet::stereo(), settings);
    std::array<std::array<float, 256>, 2> samples{};
    std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
    auto render = [&]
    {
        const auto change = engine.pendingLatencyChange();
        if (change.token != 0) engine.acknowledgeLatencyChange(change.token);
        for (auto& channel : samples) channel.fill(0.05f);
        renderWithoutAllocations(engine, pointers.data(), nullptr, 256, settings);
        for (const auto& channel : samples)
            requireEngine(std::all_of(channel.begin(), channel.end(), [](float sample) { return std::isfinite(sample) && std::abs(sample) < 0.1f; }),
                          "Worker transitions must not create nonfinite or excessive output");
    };
    for (int block = 0; block < 24; ++block) render();
    settings.styleIndex = 2;
    settings.oversampling = 2;
    settings.truePeak = true;
    const auto targetLatency = adil::processingLatency(adil::Style::dynamic, 48000.0, 2, true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (engine.latencySamples() != targetLatency && std::chrono::steady_clock::now() < deadline)
    {
        render();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    requireEngine(engine.latencySamples() == targetLatency, "Worker-built structural configuration must become active");
    engine.reset();
    for (int block = 0; block < 80; ++block)
    {
        render();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    requireEngine(engine.latencySamples() == targetLatency, "Reset must preserve the selected processing latency");
    settings.styleIndex = 7;
    settings.oversampling = 8;
    render();
}

void testLatencyNotificationOrdering()
{
    adil::DspEngine engine, unchanged;
    adil::EngineSettings settings;
    settings.styleIndex = 0;
    const auto original = settings;
    engine.prepare(48000.0, 256, juce::AudioChannelSet::stereo(), settings);
    unchanged.prepare(48000.0, 256, juce::AudioChannelSet::stereo(), settings);
    std::array<std::array<float, 256>, 2> samples{}, comparison{};
    std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
    std::array<float*, 2> reference{comparison[0].data(), comparison[1].data()};
    int position = 0;
    auto render = [&](const adil::DspEngine::BlockContext* blockContext = nullptr)
    {
        for (int frame = 0; frame < 256; ++frame)
        {
            const auto value = 0.05f + 0.01f * static_cast<float>(std::sin((position + frame) * 0.13));
            for (int channel = 0; channel < 2; ++channel) samples[channel][frame] = comparison[channel][frame] = value;
        }
        position += 256;
        renderWithoutAllocations(engine, pointers.data(), nullptr, 256, settings, blockContext);
        renderWithoutAllocations(unchanged, reference.data(), nullptr, 256, original);
        return samples == comparison;
    };
    for (int block = 0; block < 32; ++block) requireEngine(render(), "Initial stationary graphs must agree");
    const auto oldLatency = engine.latencySamples();
    settings.styleIndex = 2;
    const auto targetLatency = adil::processingLatency(adil::Style::dynamic, 48000.0, 1, false);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (engine.pendingLatencyChange().token == 0 && std::chrono::steady_clock::now() < deadline)
    {
        requireEngine(render(), "New graph must not become audible before host notification");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto change = engine.pendingLatencyChange();
    requireEngine(change.token != 0 && change.samples == targetLatency, "Warm graph must request its exact new latency");
    engine.acknowledgeLatencyChange(change.token + (std::uint64_t{1} << 32));
    for (int block = 0; block < 32; ++block)
    {
        requireEngine(render(), "No message pump or stale acknowledgement must retain the prior output");
        requireEngine(engine.latencySamples() == oldLatency, "Unacknowledged latency must not become active");
    }
    for (const auto style : {7, 1, 2})
    {
        settings.styleIndex = style;
        requireEngine(render(), "Rapid structural changes cannot bypass the pending notification");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto hostLatency = change.samples;
    const auto blockContext = engine.beginBlock();
    engine.acknowledgeLatencyChange(change.token);
    for (int segment = 0; segment < 8; ++segment)
    {
        requireEngine(render(&blockContext), "An acknowledgement after block entry must not affect any segment of that block");
        requireEngine(engine.latencySamples() == oldLatency, "The current host block must retain its original latency");
    }
    bool newAudio = false;
    for (int block = 0; block < 16; ++block)
    {
        if (!render())
        {
            newAudio = true;
            requireEngine(hostLatency == targetLatency, "Host must know the new latency before any new audio");
        }
        for (const auto& channel : samples)
            requireEngine(std::all_of(channel.begin(), channel.end(), [](float value) { return value > 0.03f && value < 0.07f; }),
                          "Latency handshake must preserve gapless bounded crossfades");
    }
    requireEngine(newAudio && engine.latencySamples() == targetLatency && engine.pendingLatencyChange().token == 0,
                  "Acknowledged transition must finish and retire its notification");
    settings.styleIndex = 7;
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (engine.pendingLatencyChange().token == 0 && std::chrono::steady_clock::now() < deadline)
    {
        render();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto second = engine.pendingLatencyChange();
    requireEngine(second.token != 0 && second.token != change.token, "Every latency transaction needs a distinct token");
    engine.acknowledgeLatencyChange(change.token);
    for (int block = 0; block < 20; ++block) render();
    requireEngine(engine.latencySamples() == targetLatency && engine.pendingLatencyChange().token == second.token,
                  "An earlier transaction cannot acknowledge a later replacement");
    engine.reset();
    engine.acknowledgeLatencyChange(second.token);
    for (int block = 0; block < 32; ++block) render();
    requireEngine(engine.latencySamples() == second.samples, "Reset during a pending transaction must remain completable");
    engine.prepare(44100.0, 127, juce::AudioChannelSet::stereo(), original);
    engine.acknowledgeLatencyChange(second.token);
    requireEngine(engine.pendingLatencyChange().token == 0
                  && engine.latencySamples() == adil::processingLatency(adil::Style::transparent, 44100.0, 1, false),
                  "Reprepare must invalidate outstanding acknowledgements");
}

void testHeadlessProcessorLatencyOrdering()
{
    struct Listener final : juce::AudioProcessorListener
    {
        int reported = -1, changes = 0;
        void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged(juce::AudioProcessor* processor, const ChangeDetails& details) override
        {
            if (details.latencyChanged) { reported = processor->getLatencySamples(); ++changes; }
        }
    } listener;
    ADILAudioProcessor processor;
    auto set = [&](adil::ParameterIndex index, float value)
    {
        auto& parameter = processor.parameter(index);
        parameter.setValueNotifyingHost(parameter.convertTo0to1(value));
    };
    set(adil::style, 0.0f);
    set(adil::truePeak, 0.0f);
    processor.addListener(&listener);
    processor.prepareToPlay(48000.0, 256);
    adil::DspEngine reference;
    const auto original = processor.settings();
    reference.prepare(48000.0, 256, juce::AudioChannelSet::stereo(), original);
    juce::AudioBuffer<float> samples(2, 256);
    juce::MidiBuffer midi;
    std::array<std::array<float, 256>, 2> comparison{};
    std::array<float*, 2> pointers{comparison[0].data(), comparison[1].data()};
    int position = 0;
    auto render = [&]
    {
        for (int frame = 0; frame < 256; ++frame)
            for (int channel = 0; channel < 2; ++channel)
            {
                const auto value = 0.05f + 0.01f * static_cast<float>(std::sin((position + frame) * 0.13));
                samples.setSample(channel, frame, value);
                comparison[channel][frame] = value;
            }
        position += 256;
        reference.process(pointers.data(), nullptr, 256, original);
        processor.processBlock(samples, midi);
        for (int channel = 0; channel < 2; ++channel)
            for (int frame = 0; frame < 256; ++frame)
                if (samples.getSample(channel, frame) != comparison[channel][frame]) return true;
        return false;
    };
    for (int block = 0; block < 32; ++block) requireEngine(!render(), "Initial processor and reference must agree");
    set(adil::style, 2.0f);
    const auto expected = adil::processingLatency(adil::Style::dynamic, 48000.0, 1, false);
    bool changed = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!changed && std::chrono::steady_clock::now() < deadline)
    {
        changed = render();
        if (changed) requireEngine(listener.reported == expected && processor.getLatencySamples() == expected,
                                   "Headless message-thread render must notify the host before switching output");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    processor.removeListener(&listener);
    requireEngine(changed && listener.changes >= 2, "Headless processing without timer pumping must complete a latency change");
}

void testImmediateHotReset()
{
    for (const auto style : {2, 5})
        for (const auto oversampling : {1, 4})
        {
            adil::DspEngine engine;
            adil::EngineSettings settings;
            settings.styleIndex = style;
            settings.oversampling = oversampling;
            settings.truePeak = true;
            settings.lookaheadMs = 5.0f;
            engine.prepare(48000.0, 256, juce::AudioChannelSet::stereo(), settings);
            std::array<std::array<float, 256>, 2> samples{};
            std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
            for (int block = 0; block < 40; ++block)
            {
                for (auto& channel : samples) channel.fill(2.0f);
                renderWithoutAllocations(engine, pointers.data(), nullptr, 256, settings);
            }
            requireEngine(std::abs(samples[0].back()) > 0.1f, "Reset test must start with a nonzero output history");
            engine.reset();
            for (int block = 0; block < 32; ++block)
            {
                for (auto& channel : samples) channel.fill(0.0f);
                renderWithoutAllocations(engine, pointers.data(), nullptr, 256, settings);
                for (const auto& channel : samples)
                    requireEngine(std::all_of(channel.begin(), channel.end(), [](float sample) { return sample == 0.0f; }),
                                  "Reset must clear hot audio on the very next callback without a stale tail");
            }
        }
}

void testOfflineKernelSchedule()
{
    constexpr int eventFrame = 3072;
    constexpr int endFrame = 12000;
    const auto render = [&](int blockSize, bool change, bool offline = true)
    {
        adil::DspEngine engine;
        adil::EngineSettings settings;
        settings.styleIndex = 0;
        settings.lookaheadMs = 1.0f;
        settings.oversampling = 4;
        settings.externalSidechain = true;
        engine.setOfflineKernelClock(offline);
        engine.prepare(48000.0, 512, juce::AudioChannelSet::stereo(), settings);
        std::array<std::vector<float>, 2> audio, key;
        for (int channel = 0; channel < 2; ++channel)
        {
            audio[channel].resize(endFrame, 0.125f);
            key[channel].resize(endFrame);
            for (int i = 0; i < endFrame; ++i)
                key[channel][i] = static_cast<float>((i % 336 < 72 ? 2.2 : 0.3) * std::cos(i * 0.02186));
        }
        for (int first = 0; first < endFrame;)
        {
            if (first == eventFrame && change) settings.lookaheadMs = 0.2f;
            const int last = first < eventFrame ? eventFrame : endFrame;
            const int length = std::min(blockSize, last - first);
            float* channels[]{audio[0].data() + first, audio[1].data() + first};
            const float* detector[]{key[0].data() + first, key[1].data() + first};
            renderWithoutAllocations(engine, channels, detector, length, settings);
            first += length;
        }
        return audio[0];
    };
    const auto moved = render(512, true);
    const auto unchanged = render(512, false);
    requireEngine(moved != unchanged, "Offline editing must change the detector envelope");
    requireEngine(moved == render(384, true), "Aligned callback partitions must retain exact offline PCM");
    for (const int blockSize : {127, 509})
    {
        const auto partitioned = render(blockSize, true);
        requireEngine(partitioned == render(blockSize, true), "Repeated offline processing must be sample-identical");
        const auto control = render(blockSize, false);
        requireEngine(control == render(blockSize, false, false),
                      "Stationary offline and realtime detector paths must produce identical samples");
        // Odd SIMD tails already differ by a few last-place bits on a fixed
        // positive carrier. Bound this separately from exact repeatability.
        constexpr float peakTolerance = 4.0f * std::numeric_limits<float>::epsilon() * 0.125f;
        for (std::size_t i = 0; i < moved.size(); ++i)
            requireEngine(std::abs(moved[i] - partitioned[i]) <= peakTolerance
                          && std::abs(unchanged[i] - control[i]) <= peakTolerance,
                          "Odd callback partitions must retain the envelope to float precision");
    }
}

void testAllStylesAndControls()
{
    adil::DspEngine engine;
    adil::EngineSettings settings;
    std::array<std::array<float, 127>, 2> samples{}, key{};
    std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
    const std::array<const float*, 2> detector{key[0].data(), key[1].data()};
    for (int configuration = 0; configuration < 12; ++configuration)
    {
        settings = {};
        settings.styleIndex = configuration % 8;
        settings.oversampling = configuration < 8 ? 1 : (configuration < 10 ? 2 : 8);
        settings.truePeak = configuration >= 8;
        engine.prepare(48000.0, 127, juce::AudioChannelSet::stereo(), settings);
        for (int block = 0; block < 20; ++block)
        {
            settings.inputGainDb = static_cast<float>(block % 10);
            settings.outputGainDb = -0.25f * block;
            settings.attackMs = 7.0f + block * 67.0f;
            settings.releaseMs = 31.0f + block * 83.0f;
            settings.lookaheadMs = 0.125f + 0.2f * block;
            settings.transientLink = static_cast<float>(block % 5) * 0.25f;
            settings.releaseLink = 1.0f - settings.transientLink;
            settings.externalSidechain = (block & 1) != 0;
            settings.dcRemoval = (block & 2) != 0;
            settings.ditherBits = block % 3 == 0 ? 16 : 0;
            settings.noiseShape = block % 4;
            settings.bypass = block > 16;
            for (int channel = 0; channel < 2; ++channel)
                for (int frame = 0; frame < 127; ++frame)
                {
                    samples[channel][frame] = static_cast<float>(0.5 * std::sin((block * 127 + frame) * 0.17 + channel));
                    key[channel][frame] = static_cast<float>(0.9 * std::sin((block * 127 + frame) * 0.11));
                }
            if (block == 0 || block == 18)
            {
                samples[0][13] = std::numeric_limits<float>::quiet_NaN();
                samples[1][20] = std::numeric_limits<float>::infinity();
                key[1][17] = -std::numeric_limits<float>::infinity();
            }
            renderWithoutAllocations(engine, pointers.data(), detector.data(), 127, settings);
            for (const auto& channel : samples)
                requireEngine(std::all_of(channel.begin(), channel.end(), [](float sample) { return std::isfinite(sample); }),
                              "All style/control paths must sanitize nonfinite input");
        }
    }
}

void testExtendedSampleRates()
{
    adil::EngineSettings settings;
    settings.styleIndex = 0;
    adil::DspEngine engine;
    constexpr std::array rates{1234.5678, 44100.0, 48000.0, 88200.0, 96000.0,
                               176400.0, 192000.0, 352800.0, 384000.0, 705600.0, 768000.0};
    for (const auto rate : rates)
    {
        engine.prepare(rate, 127, juce::AudioChannelSet::mono(), settings);
        const int latency = engine.latencySamples();
        requireEngine(latency == adil::processingLatency(adil::Style::transparent, rate, 1, false),
                      "Each accepted host rate must use its own latency");
        std::vector<float> mono(static_cast<std::size_t>(latency) + 117);
        mono.front() = 0.05f;
        auto* pointer = mono.data();
        renderWithoutAllocations(engine, &pointer, nullptr, static_cast<int>(mono.size()), settings);
        const auto peak = std::max_element(mono.begin(), mono.end());
        requireEngine(std::distance(mono.begin(), peak) == latency && std::abs(*peak - .05f) < 1.0e-5f,
                      "Low-level input must emerge at the advertised sample, including fractional rates");
    }

    settings.oversampling = 32;
    settings.truePeak = true;
    engine.prepare(768000.0, 255, juce::AudioChannelSet::stereo(), settings);
    const auto peakLatency = engine.latencySamples();
    const auto length = peakLatency + 1024;
    std::array<std::vector<float>, 2> stereo{std::vector<float>(length), std::vector<float>(length)};
    stereo[0][0] = .8f;
    stereo[1][0] = -.4f;
    std::array<float*, 2> pointers{stereo[0].data(), stereo[1].data()};
    renderWithoutAllocations(engine, pointers.data(), nullptr, length, settings);
    requireEngine(peakLatency == adil::processingLatency(adil::Style::transparent, 768000.0, 32, true),
                  "Maximum rate with true peak and 32x must retain its actual signal path");
    for (const auto& channel : stereo)
        requireEngine(std::all_of(channel.begin(), channel.end(), [](float sample) { return std::isfinite(sample); })
                          && std::any_of(channel.begin(), channel.end(), [](float sample) { return std::abs(sample) > .01f; }),
                      "Maximum-quality callbacks must deliver finite signal on both channels");

    for (const auto rate : {0.0, 999.0, 768001.0, std::numeric_limits<double>::infinity(),
                            std::numeric_limits<double>::quiet_NaN()})
    {
        bool rejected = false;
        try { engine.prepare(rate, 256, juce::AudioChannelSet::mono(), settings); }
        catch (const std::invalid_argument&) { rejected = true; }
        requireEngine(rejected, "Out-of-range and non-finite host rates must be rejected");
    }
}

void testPreparationAndLayout()
{
    adil::DspEngine engine;
    adil::EngineSettings settings;
    settings.styleIndex = 0;
    engine.prepare(44100.0, 31, juce::AudioChannelSet::mono(), settings);
    requireEngine(engine.latencySamples() == adil::processingLatency(adil::Style::transparent, 44100.0, 1, false),
                  "Repeated preparation must update sample rate and latency");
    engine.prepare(48000.0, 256, juce::AudioChannelSet::stereo(), settings);
    requireEngine(engine.getMeterSnapshot().channels == 2, "Reprepare must reset meter channel count");
    bool rejected = false;
    try { engine.prepare(48000.0, 256, juce::AudioChannelSet::discreteChannels(2), settings); }
    catch (const std::invalid_argument&) { rejected = true; }
    requireEngine(rejected, "Unclassified speaker layouts must not be silently accepted");
}
}

void runDspEngineTests()
{
    testImpulseAndMeters();
    testWorkerTransitions();
    testLatencyNotificationOrdering();
    testHeadlessProcessorLatencyOrdering();
    testImmediateHotReset();
    testOfflineKernelSchedule();
    testAllStylesAndControls();
    testPreparationAndLayout();
    testExtendedSampleRates();
    std::cout << "PASS engine impulse/latency, notification ordering, metering, worker transitions, reset and layout lifecycle\n";
}

void runDspEngineBenchmark()
{
    struct Configuration { int style, oversampling, rate; float lookahead; };
    for (const auto configuration : {Configuration{0, 1, 48000, 0.2f}, Configuration{5, 1, 48000, 0.2f},
                                    Configuration{5, 4, 48000, 0.2f}, Configuration{5, 32, 48000, 0.2f},
                                    Configuration{2, 32, 48000, 5.0f}, Configuration{2, 32, 96000, 5.0f}})
    {
        adil::DspEngine engine;
        adil::EngineSettings settings;
        settings.styleIndex = configuration.style;
        settings.oversampling = configuration.oversampling;
        settings.lookaheadMs = configuration.lookahead;
        const auto prepareStart = std::chrono::steady_clock::now();
        engine.prepare(configuration.rate, 256, juce::AudioChannelSet::stereo(), settings);
        const auto prepared = std::chrono::steady_clock::now();
        engine.setMeteringOptions(false, false);
        std::array<std::array<float, 256>, 2> samples{};
        std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
        auto render = [&]
        {
            for (int channel = 0; channel < 2; ++channel)
                for (int frame = 0; frame < 256; ++frame)
                    samples[channel][frame] = static_cast<float>(1.7 * std::sin(frame * 0.13 + channel * 0.4));
            renderWithoutAllocations(engine, pointers.data(), nullptr, 256, settings);
        };
        for (int block = 0; block < 16; ++block) render();
        constexpr int measuredBlocks = 32;
        const auto start = std::chrono::steady_clock::now();
        for (int block = 0; block < measuredBlocks; ++block) render();
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        const auto prepareSeconds = std::chrono::duration<double>(prepared - prepareStart).count();
        const auto signalSeconds = measuredBlocks * 256.0 / configuration.rate;
        std::cout << std::setprecision(8) << "BENCH style=" << configuration.style << " rate=" << configuration.rate << " channels=2 block=256 OS="
                  << configuration.oversampling << " lookaheadMs=" << configuration.lookahead << " TP=off meterTP=off meterRMS_LUFS=on seconds=" << elapsed
                  << " signalSeconds=" << signalSeconds << " realtimeRatio=" << elapsed / signalSeconds
                  << " prepareSeconds=" << prepareSeconds << " latency=" << engine.latencySamples() << '\n';
    }
}
