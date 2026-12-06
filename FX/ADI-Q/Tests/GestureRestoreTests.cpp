#include "PluginProcessor.h"
#include "../../../cmake/DeferredHostGestures.h"

#include <array>
#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
void requireRestore(bool condition, const char* description)
{
    if (!condition) throw std::runtime_error(description);
}

class GestureObserver final : private juce::AudioProcessorParameter::Listener,
                              private juce::AudioProcessorListener
{
public:
    struct Event
    {
        bool direct;
        int parameter;
        int kind;
        float value;
    };

    GestureObserver(ADIQAudioProcessor& processorToWatch,
                    std::vector<juce::RangedAudioParameter*> parametersToWatch)
        : processor(processorToWatch), parameters(std::move(parametersToWatch))
    {
        for (auto* parameter : parameters) parameter->addListener(this);
        processor.addListener(this);
    }

    ~GestureObserver() override
    {
        processor.removeListener(this);
        for (auto* parameter : parameters) parameter->removeListener(this);
    }

    void verify(int expectedGestures, bool expectRestoreOrder)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        for (auto* parameter : parameters)
            for (const auto direct : { false, true })
            {
                int depth = 0;
                int begins = 0;
                int ends = 0;
                bool sawRestoredValue = false;
                for (const auto& event : events)
                    if (event.direct == direct && event.parameter == parameter->getParameterIndex())
                    {
                        if (event.kind == 1)
                        {
                            requireRestore(depth == 0, "Host or direct listener received a nested gesture begin.");
                            ++depth;
                            ++begins;
                        }
                        else if (event.kind == 2)
                        {
                            requireRestore(depth == 1, "Host or direct listener received an unmatched gesture end.");
                            --depth;
                            ++ends;
                        }
                        else if (ends == 1 && depth == 0)
                            sawRestoredValue = true;
                    }
                requireRestore(depth == 0 && begins == expectedGestures && ends == expectedGestures,
                    "Restore must close every active parameter and processor-listener gesture exactly once.");
                requireRestore(!expectRestoreOrder || sawRestoredValue,
                    "Restore must send gesture ends before restored parameter values.");
            }
    }

private:
    void record(bool direct, int parameterIndex, int kind, float value = 0.0f)
    {
        if (std::none_of(parameters.begin(), parameters.end(), [parameterIndex](const auto* parameter)
            { return parameter->getParameterIndex() == parameterIndex; })) return;
        const std::lock_guard<std::mutex> lock(mutex);
        events.push_back({ direct, parameterIndex, kind, value });
    }

    void parameterValueChanged(int parameterIndex, float value) override { record(true, parameterIndex, 0, value); }
    void parameterGestureChanged(int parameterIndex, bool starting) override { record(true, parameterIndex, starting ? 1 : 2); }
    void audioProcessorParameterChanged(juce::AudioProcessor*, int parameterIndex, float value) override
    {
        record(false, parameterIndex, 0, value);
    }
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails&) override {}
    void audioProcessorParameterChangeGestureBegin(juce::AudioProcessor*, int parameterIndex) override { record(false, parameterIndex, 1); }
    void audioProcessorParameterChangeGestureEnd(juce::AudioProcessor*, int parameterIndex) override { record(false, parameterIndex, 2); }

    ADIQAudioProcessor& processor;
    std::vector<juce::RangedAudioParameter*> parameters;
    std::mutex mutex;
    std::vector<Event> events;
};

class RestoreFromCallback final : private juce::AudioProcessorParameter::Listener
{
public:
    RestoreFromCallback(juce::RangedAudioParameter& parameterToWatch, bool atBegin, std::function<void()> restoreToRun)
        : parameter(parameterToWatch), onBegin(atBegin), restore(std::move(restoreToRun))
    {
        parameter.addListener(this);
    }

    ~RestoreFromCallback() override { parameter.removeListener(this); }

private:
    void runOnce()
    {
        if (fired) return;
        fired = true;
        restore();
    }
    void parameterValueChanged(int, float) override { if (!onBegin) runOnce(); }
    void parameterGestureChanged(int, bool starting) override { if (onBegin && starting) runOnce(); }

    juce::RangedAudioParameter& parameter;
    bool onBegin;
    bool fired = false;
    std::function<void()> restore;
};

void verifyReentrantProcessorRestore(bool atBegin)
{
    auto ownedProcessor = std::make_unique<ADIQAudioProcessor>();
    auto& processor = *ownedProcessor;
    auto* output = processor.parameters.getParameter("total_output_gain");
    auto* frequency = processor.parameters.getParameter("freq0");
    requireRestore(output != nullptr && frequency != nullptr, "Reentrant restore parameters are missing.");
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    const auto initialOutput = output->getValue();
    const auto initialFrequency = frequency->getValue();
    GestureObserver observer(processor, { output });
    RestoreFromCallback restore(*output, atBegin, [&]
    {
        processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    });
    auto gesture = processor.history.begin("Reentrant restore", { output, frequency });
    requireRestore(gesture->isValid(), "Opening a transaction must not notify the host before an actual edit.");
    requireRestore(!gesture->setValue(*output, 3.0f), "Reentrant begin or value restore must invalidate the interrupted edit.");
    const bool restored = !gesture->isValid() && !processor.history.canUndo()
        && output->getValue() == initialOutput && frequency->getValue() == initialFrequency;
    if (!restored)
        std::cerr << std::setprecision(12) << "Reentrant restore atBegin=" << atBegin << " valid=" << gesture->isValid()
            << " undo=" << processor.history.canUndo() << " output=" << output->getValue() << " expected=" << initialOutput
            << " frequency=" << frequency->getValue() << " expected=" << initialFrequency << '\n';
    requireRestore(restored,
        "Reentrant state restore must leave no live gesture or stale value.");
    gesture.reset();
    observer.verify(1, false);
}

void verifyProcessorRestore(bool worker, bool pendingWheel)
{
    auto ownedProcessor = std::make_unique<ADIQAudioProcessor>();
    auto& processor = *ownedProcessor;
    std::vector<juce::RangedAudioParameter*> parameters { processor.parameters.getParameter("total_output_gain") };
    if (!pendingWheel)
    {
        parameters.push_back(processor.parameters.getParameter("freq0"));
        parameters.push_back(processor.parameters.getParameter("gain0"));
    }
    for (const auto* parameter : parameters) requireRestore(parameter != nullptr, "Restore test parameter is missing.");
    std::vector<float> original;
    for (auto* parameter : parameters) original.push_back(parameter->getValue());
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    GestureObserver observer(processor, parameters);
    auto gesture = processor.history.begin(pendingWheel ? "Output wheel" : "Node drag", parameters);
    int editorCallbacks = 0;
    if (pendingWheel)
        processor.history.setPendingGesture(*gesture, [&] { ++editorCallbacks; gesture.reset(); });
    for (size_t index = 0; index < parameters.size(); ++index)
        requireRestore(gesture->setValue(*parameters[index], index == 1 ? 2000.0f : 3.0f),
            "Restore fixture could not change an active gesture parameter.");
    const char invalidState[] = "{ invalid }";
    processor.setStateInformation(invalidState, sizeof(invalidState) - 1);
    requireRestore(gesture->isValid(), "Rejected state must not interrupt a live gesture.");
    const auto restore = [&] { processor.setStateInformation(state.getData(), static_cast<int>(state.getSize())); };
    if (worker)
    {
        std::thread thread(restore);
        thread.join();
    }
    else restore();
    requireRestore(editorCallbacks == 0 && gesture != nullptr && !gesture->isValid(),
        "Restore must invalidate gesture handles without invoking GUI-owned callbacks.");
    requireRestore(!processor.history.canUndo() && !processor.history.canRedo(), "Restore must clear stale history.");
    observer.verify(1, true);
    for (size_t index = 0; index < parameters.size(); ++index)
    {
        requireRestore(std::abs(parameters[index]->getValue() - original[index]) < 0.000001f,
            "State restore did not restore the saved parameter value.");
        requireRestore(!gesture->setValue(*parameters[index], 5.0f), "Invalidated GUI gesture overwrote restored state.");
    }
    processor.history.flushPendingGesture();
    requireRestore(editorCallbacks == 0, "A later flush called a stale editor callback after restore.");
    observer.verify(1, true);
    auto next = processor.history.begin("Next gesture", parameters);
    gesture.reset();
    requireRestore(next->isValid(), "Destruction of an invalidated handle must not close a newer gesture.");
    for (size_t index = 0; index < parameters.size(); ++index)
        next->setValue(*parameters[index], index == 0 ? 0.048f : index == 1 ? 2000.0f : 4.0f);
    next.reset();
    observer.verify(2, true);
    requireRestore(processor.history.canUndo() && processor.history.undo(), "A new post-restore gesture must remain undoable.");
    for (size_t index = 0; index < parameters.size(); ++index)
        requireRestore(std::abs(parameters[index]->getValue() - original[index]) < 0.000001f,
            "Post-restore undo revived pre-restore parameter values.");
    observer.verify(3, true);
}

void verifyWrapperQueue(bool worker)
{
    adi::DeferredHostGestures<int> queue;
    std::vector<int> hostEvents;
    const auto begin = [&](int identifier) { hostEvents.push_back(identifier); };
    const auto end = [&](int identifier) { hostEvents.push_back(-identifier); };
    queue.begin(1, true, begin, end);
    const auto restore = [&]
    {
        queue.enterRestore();
        requireRestore(queue.isRestoring(), "Wrapper must suppress parameter edits during state replacement.");
        requireRestore(queue.end(1, !worker, end), "Wrapper must retain an end blocked by state replacement.");
        queue.end(1, !worker, end);
        queue.begin(2, !worker, begin, end);
        requireRestore(hostEvents == std::vector<int> { 1 }, "Wrapper emitted an edit from inside state replacement.");
        requireRestore(queue.leaveRestore(!worker, end) == worker, "Only a worker-thread restore needs a deferred message-thread drain.");
    };
    if (worker)
    {
        std::exception_ptr failure;
        std::thread thread([&] { try { restore(); } catch (...) { failure = std::current_exception(); } });
        thread.join();
        if (failure) std::rethrow_exception(failure);
        requireRestore(hostEvents == std::vector<int> { 1 }, "Worker-thread restore called the host end-edit callback.");
    }
    else restore();
    requireRestore(!queue.isRestoring(), "Wrapper restore suppression did not reset.");
    queue.begin(1, true, begin, end);
    queue.end(1, true, end);
    queue.flush(true, end);
    queue.end(2, true, end);
    requireRestore(hostEvents == std::vector<int> { 1, -1, 1, -1 },
        "Wrapper must deliver the old end before a new begin and must not duplicate or invent ends.");

    queue.begin(3, true, begin, end);
    queue.enterRestore();
    queue.enterRestore();
    queue.end(3, true, end);
    queue.flush(true, end);
    queue.leaveRestore(true, end);
    requireRestore(queue.isRestoring() && hostEvents.back() == 3, "Nested state restoration drained the gesture too early.");
    queue.leaveRestore(true, end);
    requireRestore(!queue.isRestoring() && hostEvents.back() == -3, "Nested restoration lost its deferred host end.");

    queue.begin(4, false, begin, end);
    queue.end(4, true, end);
    requireRestore(hostEvents.back() == -3, "Rejected off-thread begin produced an unmatched host end.");
    queue.begin(5, true, begin, end);
    queue.end(5, false, end);
    queue.flush(true, end);
    requireRestore(hostEvents.back() == -5, "An off-thread end must be delivered on the message thread.");
    queue.begin(6, true, begin, end);
    queue.end(6, false, end);
    queue.cancel();
    queue.flush(true, end);
    requireRestore(hostEvents.back() == 6, "Cancelled wrapper callbacks must not outlive their host controller.");
    queue.begin(7, true, begin, end);
    queue.finishAll(true, end);
    requireRestore(hostEvents.back() == -7, "Message-thread termination must close even a held gesture.");
    const auto reentrantBegin = [&](int identifier)
    {
        begin(identifier);
        std::thread thread([&] { queue.enterRestore(); queue.leaveRestore(false, end); });
        thread.join();
    };
    const auto reentrantEnd = [&](int identifier)
    {
        end(identifier);
        std::thread thread([&] { queue.enterRestore(); queue.leaveRestore(false, end); });
        thread.join();
    };
    queue.begin(8, true, reentrantBegin, reentrantEnd);
    queue.end(8, true, reentrantEnd);
    requireRestore(hostEvents.back() == -8, "Host callbacks must not hold the queue lock across reentrant worker state operations.");
}
}

void runADIQGestureRestoreTests()
{
    for (const auto worker : { false, true })
    {
        verifyProcessorRestore(worker, true);
        verifyProcessorRestore(worker, false);
        verifyWrapperQueue(worker);
    }
    verifyReentrantProcessorRestore(false);
    verifyReentrantProcessorRestore(true);
    std::cout << "PASS: restore invalidation, direct/host listener balance, worker/message restores, stale GUI handles, and VST3 deferred-end queue\n";
}
