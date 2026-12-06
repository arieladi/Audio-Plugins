#include "PluginEditor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
void requireMode(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename Type, typename Predicate>
Type* findModeControl(juce::Component& component, Predicate predicate)
{
    if (auto* candidate = dynamic_cast<Type*>(&component))
        if (predicate(*candidate)) return candidate;
    for (auto* child : component.getChildren())
        if (auto* candidate = findModeControl<Type>(*child, predicate)) return candidate;
    return nullptr;
}

void setModeParameter(ADIQAudioProcessor& processor, const juce::String& identifier, float value)
{
    auto* parameter = processor.parameters.getParameter(identifier);
    requireMode(parameter != nullptr, "Mode test parameter is missing");
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
}

std::vector<float> modeSnapshot(const ADIQAudioProcessor& processor)
{
    std::vector<float> values;
    for (auto* parameter : processor.getParameters()) values.push_back(parameter->getValue());
    return values;
}

void selectModeBand(juce::Component& graph, float gain)
{
    const auto area = graph.getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const auto halfHeight = std::floor(area.getHeight() * 0.4f);
    const juce::Point<float> position { area.getX() + std::log(100.0f) / std::log(3000.0f) * area.getWidth(),
        area.getY() + halfHeight - gain / 12.0f * halfHeight };
    const auto now = juce::Time::getCurrentTime();
    const juce::MouseEvent event { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &graph, &graph, now, position, now, 1, false };
    graph.mouseDown(event);
    graph.mouseUp(event);
}

void testIndependentModeFlags()
{
    for (const auto gain : { -11.5f, -6.0f, 0.0f, 6.0f, 11.5f })
        for (const auto range : { 0.0f, 3.0f })
            for (const bool initialDynamic : { false, true })
                for (const bool initialSpectral : { false, true })
                {
                    auto processor = std::make_unique<ADIQAudioProcessor>();
                    setModeParameter(*processor, "filter_status0", 2.0f);
                    setModeParameter(*processor, "freq0", 1000.0f);
                    setModeParameter(*processor, "gain0", gain);
                    setModeParameter(*processor, "target_gain0", gain + range);
                    setModeParameter(*processor, "threshold0", -20.0f);
                    setModeParameter(*processor, "spectral_auto0", 0.0f);
                    setModeParameter(*processor, "dynamic_on0", initialDynamic ? 1.0f : 0.0f);
                    setModeParameter(*processor, "spectral_on0", initialSpectral ? 1.0f : 0.0f);
                    auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
                    editor->setVisible(true);
                    requireMode(editor->getPeer() == nullptr, "Mode hit tests must remain offscreen without a native peer");
                    auto* graph = findModeControl<juce::Component>(*editor,
                        [](const auto& component) { return component.getName() == "EQ graph"; });
                    requireMode(graph != nullptr, "Mode test graph is missing");
                    selectModeBand(*graph, gain);
                    std::array<juce::TextButton*, 8> controls {};
                    const std::array<juce::String, 8> labels { "Dynamic", "Spectral", "Active", "Listen", "<", ">", "More", "Delete" };
                    for (size_t index = 0; index < labels.size(); ++index)
                    {
                        controls[index] = findModeControl<juce::TextButton>(*editor,
                            [&](const auto& button) { return button.getButtonText() == labels[index]; });
                        requireMode(controls[index] != nullptr && controls[index]->isVisible(), "Mode button is missing");
                    }
                    requireMode(controls[0]->getToggleState() == initialDynamic
                        && controls[1]->getToggleState() == initialSpectral, "Mode buttons must display their independent flags");
                    for (size_t action = 0; action < 2; ++action)
                    {
                        processor->history.clear();
                        const auto before = modeSnapshot(*processor);
                        std::array<juce::Rectangle<int>, 8> positions;
                        for (size_t index = 0; index < controls.size(); ++index)
                            positions[index] = editor->getLocalArea(controls[index], controls[index]->getLocalBounds());
                        const auto* identifier = action == 0 ? "dynamic_on0" : "spectral_on0";
                        auto* changedParameter = processor->parameters.getParameter(identifier);
                        requireMode(editor->getComponentAt(positions[action].getCentre()) == controls[action],
                            "The initial mode button position must be hittable in the visible offscreen component tree");
                        controls[action]->onClick();
                        const auto after = modeSnapshot(*processor);
                        for (int index = 0; index < processor->getParameters().size(); ++index)
                        {
                            if (processor->getParameters()[index] == changedParameter)
                                requireMode(after[static_cast<size_t>(index)] == 1.0f - before[static_cast<size_t>(index)],
                                    "A mode click must toggle exactly its own flag");
                            else
                                requireMode(after[static_cast<size_t>(index)] == before[static_cast<size_t>(index)],
                                    "Mode clicks must preserve all other parameters, including zero range and threshold preference");
                        }
                        for (size_t index = 0; index < controls.size(); ++index)
                            requireMode(positions[index] == editor->getLocalArea(controls[index], controls[index]->getLocalBounds()),
                                "Band-panel button positions must remain fixed when dynamic controls appear or disappear");
                        requireMode(editor->getComponentAt(positions[action].getCentre()) == controls[action],
                            "A repeated click at the same location must still hit the same mode button");
                        requireMode(processor->history.undo() && modeSnapshot(*processor) == before && !processor->history.canUndo(),
                            "One mode click must undo as one action without changing the other mode");
                        requireMode(processor->history.redo() && modeSnapshot(*processor) == after,
                            "Mode redo must restore exactly the changed flag");
                        controls[action]->onClick();
                        requireMode(modeSnapshot(*processor) == before, "A second mode click must return to the original independent state");
                    }
                }
}

std::vector<float> renderMode(bool spectral, bool dynamic, float targetGain)
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    setModeParameter(*processor, "filter_status0", 2.0f);
    setModeParameter(*processor, "freq0", 1000.0f);
    setModeParameter(*processor, "gain0", 0.0f);
    setModeParameter(*processor, "target_gain0", targetGain);
    setModeParameter(*processor, "threshold0", -60.0f);
    setModeParameter(*processor, "spectral_auto0", 0.0f);
    setModeParameter(*processor, "dynamic_on0", dynamic ? 1.0f : 0.0f);
    setModeParameter(*processor, "spectral_on0", spectral ? 1.0f : 0.0f);
    processor->setRateAndBufferSizeDetails(48000.0, 256);
    processor->prepareToPlay(48000.0, 256);
    std::vector<float> output;
    juce::AudioBuffer<float> buffer(2, 256);
    juce::MidiBuffer midi;
    for (int offset = 0; offset < 32768; offset += buffer.getNumSamples())
    {
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        {
            const auto value = static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * 1000.0 * (offset + sample) / 48000.0));
            for (int channel = 0; channel < buffer.getNumChannels(); ++channel) buffer.setSample(channel, sample, value);
        }
        processor->processBlock(buffer, midi);
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        {
            requireMode(std::isfinite(buffer.getSample(0, sample)), "Every mode combination must produce finite audio");
            if (offset >= 16384) output.push_back(buffer.getSample(0, sample));
        }
    }
    return output;
}

void testModeAudioGating()
{
    for (const bool spectral : { false, true })
    {
        const auto staticCutTarget = renderMode(spectral, false, -12.0f);
        const auto staticBoostTarget = renderMode(spectral, false, 12.0f);
        requireMode(staticCutTarget == staticBoostTarget,
            "Dynamics off must ignore the target gain in both ordinary and spectral processing");
        const auto dynamicCutTarget = renderMode(spectral, true, -12.0f);
        double squaredDifference = 0.0;
        for (size_t sample = 0; sample < staticCutTarget.size(); ++sample)
        {
            const auto difference = static_cast<double>(dynamicCutTarget[sample] - staticCutTarget[sample]);
            squaredDifference += difference * difference;
        }
        requireMode(squaredDifference > 0.01,
            "Dynamics on must enable the target range for the selected ordinary or spectral algorithm");
    }
}

void configureAudioMode(ADIQAudioProcessor& processor, bool spectral, bool dynamic, int resolution,
                        float gain = 0.0f, float target = 0.0f)
{
    setModeParameter(processor, "filter_status0", 2.0f);
    setModeParameter(processor, "filter_type0", 0.0f);
    setModeParameter(processor, "freq0", 1000.0f);
    setModeParameter(processor, "q0", 1.5f);
    setModeParameter(processor, "gain0", gain);
    setModeParameter(processor, "target_gain0", target);
    setModeParameter(processor, "threshold0", -36.0f);
    setModeParameter(processor, "attack0", 10.0f);
    setModeParameter(processor, "release0", 100.0f);
    setModeParameter(processor, "spectral_density0", 50.0f);
    setModeParameter(processor, "spectral_tilt0", 0.0f);
    setModeParameter(processor, "spectral_auto0", 0.0f);
    setModeParameter(processor, "dynamic_on0", dynamic ? 1.0f : 0.0f);
    setModeParameter(processor, "spectral_on0", spectral ? 1.0f : 0.0f);
    setModeParameter(processor, "spectral_resolution", static_cast<float>(resolution));
}

int expectedModeLatency(double sampleRate, bool spectral, int resolution)
{
    return spectral ? (sampleRate > 48000.0 ? 2048 : 1024) * (1 << resolution) : 0;
}

void flushModeHostMessages()
{
    requireMode(juce::MessageManager::getInstance()->isThisTheMessageThread(),
        "Mode latency host updates must be dispatched on the test message thread");
#if JUCE_WINDOWS || JUCE_MODAL_LOOPS_PERMITTED
    const auto delivered = std::make_shared<std::atomic<bool>>(false);
    requireMode(juce::MessageManager::callAsync([delivered] { delivered->store(true); }),
        "Could not post the mode latency host-update synchronization message");
    const auto started = juce::Time::getMillisecondCounterHiRes();
    int iterations = 0;
    while (!delivered->load() && juce::Time::getMillisecondCounterHiRes() - started < 100.0
        && ++iterations <= 10000)
    {
#if JUCE_WINDOWS
        MSG message {};
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0)
        {
            if (message.message == WM_QUIT)
            {
                PostQuitMessage(static_cast<int>(message.wParam));
                requireMode(false, "Test process quit before the mode latency host update was dispatched");
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        else
            juce::Thread::sleep(1);
#else
        requireMode(juce::MessageManager::getInstance()->runDispatchLoopUntil(1),
            "Test message loop stopped before the mode latency host update was dispatched");
#endif
    }
    requireMode(delivered->load(), "Timed out dispatching the mode latency host update");
#else
    requireMode(false, "Mode latency transition tests require a supported test-process message pump");
#endif
}

template <typename Sample>
void checkModeImpulse(ADIQAudioProcessor& processor, int expectedLatency)
{
    constexpr int impulsePosition = 17;
    const auto length = expectedLatency + 4096;
    juce::MidiBuffer midi;
    int peakPosition = -1;
    auto peak = 0.0;
    for (int offset = 0; offset < length; offset += 256)
    {
        const auto count = std::min(256, length - offset);
        juce::AudioBuffer<Sample> buffer(2, count);
        buffer.clear();
        if (offset == 0)
        {
            buffer.setSample(0, impulsePosition, static_cast<Sample>(0.25));
            buffer.setSample(1, impulsePosition, static_cast<Sample>(-0.25));
        }
        processor.processBlock(buffer, midi);
        for (int sample = 0; sample < count; ++sample)
        {
            const auto position = offset + sample;
            const auto expected = position == impulsePosition + expectedLatency ? 0.25 : 0.0;
            const auto actual = static_cast<double>(buffer.getSample(0, sample));
            if (std::abs(actual) > peak)
            {
                peak = std::abs(actual);
                peakPosition = position;
            }
            requireMode(std::isfinite(actual) && std::abs(actual - expected) < 2.0e-6,
                "Mode impulse audio does not match the analytically expected delayed identity");
            requireMode(std::abs(static_cast<double>(buffer.getSample(1, sample)) + expected) < 2.0e-6,
                "Mode impulse latency must preserve antisymmetric stereo");
        }
    }
    requireMode(peakPosition - impulsePosition == expectedLatency,
        "Measured impulse peak latency must equal the expected mode latency");
    requireMode(processor.getLatencySamples() == expectedLatency,
        "Host-reported mode latency must equal the measured audio delay");
}

void testModeAudioLatency()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (int resolution = 0; resolution < 3; ++resolution)
            for (const bool spectral : { false, true })
                for (const bool dynamic : { false, true })
                {
                    auto processor = std::make_unique<ADIQAudioProcessor>();
                    configureAudioMode(*processor, spectral, dynamic, resolution);
                    processor->setRateAndBufferSizeDetails(sampleRate, 256);
                    processor->prepareToPlay(sampleRate, 256);
                    const auto latency = expectedModeLatency(sampleRate, spectral, resolution);
                    requireMode(processor->getLatencySamples() == latency,
                        "prepareToPlay must report spectral latency without requiring an editor");
                    checkModeImpulse<float>(*processor, latency);
                    checkModeImpulse<double>(*processor, latency);
                    std::cout << "Mode audio latency: rate=" << sampleRate << ", resolution=" << resolution
                        << ", dynamic=" << dynamic << ", spectral=" << spectral
                        << ", reported=impulse=" << latency << " samples ("
                        << 1000.0 * latency / sampleRate << " ms), float+double PASS\n";
                    processor->releaseResources();
                }

    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        configureAudioMode(*processor, false, false, 1);
        processor->setRateAndBufferSizeDetails(sampleRate, 256);
        processor->prepareToPlay(sampleRate, 256);
        const std::array<std::array<bool, 2>, 7> states {{
            { true, false }, { true, true }, { false, true }, { false, false },
            { true, true }, { true, false }, { false, false }
        }};
        for (const auto& state : states)
        {
            setModeParameter(*processor, "spectral_on0", state[0] ? 1.0f : 0.0f);
            setModeParameter(*processor, "dynamic_on0", state[1] ? 1.0f : 0.0f);
            juce::AudioBuffer<float> silence(2, 256);
            silence.clear();
            juce::MidiBuffer midi;
            processor->processBlock(silence, midi);
            flushModeHostMessages();
            checkModeImpulse<float>(*processor, expectedModeLatency(sampleRate, state[0], 1));
        }
        processor->releaseResources();
        std::cout << "Live mode latency transitions: rate=" << sampleRate
            << ", 7 transitions, audio-block synchronization + host message dispatch PASS\n";
    }
}

struct ModeToneResult
{
    double gainDb = 0.0;
    double maximumSpectralDifference = 0.0;
};

ModeToneResult renderModeTone(double sampleRate, bool spectral, bool dynamic, double amplitude)
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    configureAudioMode(*processor, spectral, dynamic, 1, 3.0f, -9.0f);
    processor->setRateAndBufferSizeDetails(sampleRate, 256);
    processor->prepareToPlay(sampleRate, 256);
    const auto read = [&](const char* identifier) { return processor->parameters.getRawParameterValue(identifier)->load(); };
    std::array<SpectralDynamics::Band, SpectralDynamics::bandCount> bands {};
    auto& band = bands[0];
    band.enabled = spectral;
    band.automaticThreshold = false;
    band.frequencyHz = read("freq0");
    band.q = read("q0");
    band.staticGainDb = read("gain0");
    band.rangeDb = dynamic ? read("target_gain0") - band.staticGainDb : 0.0f;
    band.thresholdDb = read("threshold0");
    band.density = read("spectral_density0") * 0.01f;
    band.tiltDbPerOctave = 0.0f;
    band.attackMs = read("attack0");
    band.releaseMs = read("release0");
    SpectralDynamics spectralOnly;
    spectralOnly.prepare(sampleRate, 256);
    spectralOnly.setResolution(SpectralDynamics::Resolution::Medium);
    spectralOnly.setBands(bands);

    const auto length = static_cast<int>(sampleRate);
    const auto latency = expectedModeLatency(sampleRate, spectral, 1);
    auto inputEnergy = 0.0;
    auto outputEnergy = 0.0;
    ModeToneResult result;
    juce::MidiBuffer midi;
    for (int offset = 0; offset < length; offset += 256)
    {
        const auto count = std::min(256, length - offset);
        juce::AudioBuffer<double> buffer(2, count);
        juce::AudioBuffer<double> reference(2, count);
        for (int sample = 0; sample < count; ++sample)
        {
            const auto value = amplitude * std::sin(2.0 * std::numbers::pi * band.frequencyHz * (offset + sample) / sampleRate);
            buffer.setSample(0, sample, value);
            buffer.setSample(1, sample, -value);
            reference.setSample(0, sample, value);
            reference.setSample(1, sample, -value);
        }
        processor->processBlock(buffer, midi);
        spectralOnly.process(reference.getArrayOfWritePointers(), nullptr, 2, count);
        for (int sample = 0; sample < count; ++sample)
        {
            for (int channel = 0; channel < 2; ++channel)
            {
                const auto actual = buffer.getSample(channel, sample);
                requireMode(std::isfinite(actual), "All mode tone paths must produce finite audio");
                if (spectral)
                    result.maximumSpectralDifference = std::max(result.maximumSpectralDifference,
                        std::abs(actual - reference.getSample(channel, sample)));
            }
            if (offset + sample >= length / 2)
            {
                const auto delayedInput = amplitude * std::sin(2.0 * std::numbers::pi * band.frequencyHz
                    * (offset + sample - latency) / sampleRate);
                inputEnergy += delayedInput * delayedInput;
                outputEnergy += std::pow(buffer.getSample(0, sample), 2.0);
            }
        }
    }
    result.gainDb = 10.0 * std::log10(outputEnergy / inputEnergy);
    requireMode(result.maximumSpectralDifference < 1.0e-9,
        "Spectral processor audio must null against its spectral stage alone, with no ordinary filter/dynamics applied twice");
    processor->releaseResources();
    return result;
}

void testModeAudioRouting()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const bool spectral : { false, true })
            for (const bool dynamic : { false, true })
            {
                const auto quiet = renderModeTone(sampleRate, spectral, dynamic, 0.0001);
                const auto loud = renderModeTone(sampleRate, spectral, dynamic, 0.2);
                requireMode(std::abs(quiet.gainDb - 3.0) < 0.1,
                    "A below-threshold tone must retain the single static +3 dB band response");
                if (dynamic)
                    requireMode(loud.gainDb < quiet.gainDb - 1.0,
                        "Dynamics must activate the target range on an above-threshold tone in the selected algorithm");
                else
                    requireMode(std::abs(quiet.gainDb - loud.gainDb) < 0.001,
                        "Dynamics-off ordinary and spectral paths must remain level independent");
                std::cout << "Mode audio routing: rate=" << sampleRate << ", dynamic=" << dynamic
                    << ", spectral=" << spectral << ", quietGainDb=" << quiet.gainDb
                    << ", loudGainDb=" << loud.gainDb << ", spectral-stage max residual="
                    << std::max(quiet.maximumSpectralDifference, loud.maximumSpectralDifference) << '\n';
            }
}
}

void runADIQModeTests()
{
    testIndependentModeFlags();
    testModeAudioGating();
    testModeAudioLatency();
    testModeAudioRouting();
    std::cout << "Independent mode flags, fixed button hit targets, undo, and DSP gating passed\n";
}
