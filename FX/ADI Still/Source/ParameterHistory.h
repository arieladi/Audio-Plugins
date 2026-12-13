#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

class ParameterHistory final : public juce::ChangeBroadcaster
{
    struct Change
    {
        juce::RangedAudioParameter* parameter = nullptr;
        float before = 0.0f;
        float after = 0.0f;
    };

    class Action final : public juce::UndoableAction
    {
    public:
        Action(std::vector<Change> values, std::function<void(bool)> state = {})
            : changes(std::move(values)), restoreState(std::move(state)) {}

        bool perform() override
        {
            if (alreadyApplied)
                alreadyApplied = false;
            else
                apply(false);
            return true;
        }

        bool undo() override { apply(true); return true; }
        int getSizeInUnits() override { return static_cast<int>(changes.size()) + (restoreState ? 1 : 0); }

    private:
        void apply(bool backwards)
        {
            for (const auto& change : changes)
                change.parameter->beginChangeGesture();
            for (const auto& change : changes)
                change.parameter->setValueNotifyingHost(backwards ? change.before : change.after);
            if (restoreState)
                restoreState(backwards);
            for (const auto& change : changes)
                change.parameter->endChangeGesture();
        }

        std::vector<Change> changes;
        std::function<void(bool)> restoreState;
        bool alreadyApplied = true;
    };

public:
    class Gesture final
    {
    public:
        Gesture(ParameterHistory& owner, juce::String description,
                const std::vector<juce::RangedAudioParameter*>& parameters)
            : history(owner), name(std::move(description))
        {
            const juce::ScopedLock lock(history.mutex);
            generation = history.generation;
            ++history.activeGestures;
            for (auto* parameter : parameters)
                if (parameter != nullptr)
                {
                    const auto value = parameter->getValue();
                    changes.push_back({ parameter, value, value });
                    parameter->beginChangeGesture();
                }
            history.sendChangeMessage();
        }

        ~Gesture()
        {
            for (const auto& change : changes)
                change.parameter->endChangeGesture();
            history.finish(std::move(changes), std::move(stateChange), name, generation);
        }

        bool setValue(juce::RangedAudioParameter& parameter, float physicalValue)
        {
            const juce::ScopedLock lock(history.mutex);
            if (generation != history.generation)
                return false;
            const auto normalised = parameter.convertTo0to1(physicalValue);
            for (auto& change : changes)
                if (change.parameter == &parameter)
                {
                    if (parameter.getValue() != normalised)
                        parameter.setValueNotifyingHost(normalised);
                    change.after = normalised;
                    return true;
                }
            jassertfalse;
            return false;
        }

        void setStateChange(std::function<void(bool)> state)
        {
            const juce::ScopedLock lock(history.mutex);
            if (generation == history.generation)
                stateChange = std::move(state);
        }

    private:
        ParameterHistory& history;
        juce::String name;
        std::vector<Change> changes;
        std::function<void(bool)> stateChange;
        uint64_t generation = 0;
        JUCE_DECLARE_NON_COPYABLE(Gesture)
    };

    std::unique_ptr<Gesture> begin(const juce::String& name,
                                   const std::vector<juce::RangedAudioParameter*>& parameters)
    {
        return std::make_unique<Gesture>(*this, name, parameters);
    }

    void setValue(juce::RangedAudioParameter& parameter, float physicalValue)
    {
        if (parameter.convertTo0to1(physicalValue) == parameter.getValue())
            return;
        auto gesture = begin(parameter.getName(100), { &parameter });
        gesture->setValue(parameter, physicalValue);
    }

    bool canUndo() const
    {
        const juce::ScopedLock lock(mutex);
        return activeGestures == 0 && manager.canUndo();
    }

    bool canRedo() const
    {
        const juce::ScopedLock lock(mutex);
        return activeGestures == 0 && manager.canRedo();
    }

    juce::String undoDescription() const
    {
        const juce::ScopedLock lock(mutex);
        return manager.getUndoDescription();
    }

    juce::String redoDescription() const
    {
        const juce::ScopedLock lock(mutex);
        return manager.getRedoDescription();
    }

    bool undo()
    {
        const juce::ScopedLock lock(mutex);
        const auto result = activeGestures == 0 && manager.undo();
        sendChangeMessage();
        return result;
    }

    bool redo()
    {
        const juce::ScopedLock lock(mutex);
        const auto result = activeGestures == 0 && manager.redo();
        sendChangeMessage();
        return result;
    }

    void clear()
    {
        clearForRestore([] {});
    }

    template <typename Restore>
    void clearForRestore(Restore&& restore)
    {
        const juce::ScopedLock lock(mutex);
        ++generation;
        manager.clearUndoHistory();
        restore();
        sendChangeMessage();
    }

private:
    void finish(std::vector<Change> changes, std::function<void(bool)> stateChange,
                const juce::String& name, uint64_t gestureGeneration)
    {
        const juce::ScopedLock lock(mutex);
        --activeGestures;
        changes.erase(std::remove_if(changes.begin(), changes.end(),
            [](const Change& change) { return change.before == change.after; }), changes.end());
        if (gestureGeneration == generation && (!changes.empty() || stateChange))
        {
            manager.beginNewTransaction(name);
            manager.perform(new Action(std::move(changes), std::move(stateChange)));
        }
        sendChangeMessage();
    }

    mutable juce::CriticalSection mutex;
    juce::UndoManager manager { 2048, 64 };
    uint64_t generation = 0;
    int activeGestures = 0;
};
