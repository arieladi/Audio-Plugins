#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class ParameterHistory final : public juce::ChangeBroadcaster
{
    struct DeferredDispatch
    {
        explicit DeferredDispatch(ParameterHistory* value) : owner(value) {}
        juce::CriticalSection mutex;
        ParameterHistory* owner;
    };

    struct Change
    {
        juce::RangedAudioParameter* parameter = nullptr;
        float before = 0.0f;
        float after = 0.0f;
        bool hostGestureStarted = false;
    };

    class Action final : public juce::UndoableAction
    {
    public:
        Action(std::vector<Change> values, std::function<void(bool)> state)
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
            if (restoreState) restoreState(backwards);
            for (const auto& change : changes)
                change.parameter->endChangeGesture();
        }

        std::vector<Change> changes;
        std::function<void(bool)> restoreState;
        bool alreadyApplied = true;
    };

public:
    ~ParameterHistory() override { shutdown(); }

    void shutdown()
    {
        {
            const juce::ScopedLock lock(deferredDispatch->mutex);
            if (deferredDispatch->owner == nullptr) return;
            deferredDispatch->owner = nullptr;
        }
        // The processor calls this while its parameters and workflow state still exist.
        flushPendingGesture();
        const juce::ScopedLock lock(mutex);
        deferredEnds.clear();
    }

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
            history.openGestures.push_back(this);
            for (auto* parameter : parameters)
                if (parameter != nullptr && std::none_of(changes.begin(), changes.end(),
                    [parameter](const Change& change) { return change.parameter == parameter; }))
                {
                    const auto value = parameter->getValue();
                    changes.push_back({ parameter, value, value });
                }
            history.sendChangeMessage();
        }

        ~Gesture()
        {
            finish();
        }

        bool setValue(juce::RangedAudioParameter& parameter, float physicalValue)
        {
            const juce::ScopedLock lock(history.mutex);
            if (!open || generation != history.generation || history.restoreDepth != 0)
                return false;
            const auto normalised = parameter.convertTo0to1(physicalValue);
            for (auto& change : changes)
                if (change.parameter == &parameter)
                {
                    const auto current = parameter.getValue();
                    if (current == normalised || physicalValue == parameter.convertFrom0to1(current))
                    {
                        if (change.hostGestureStarted) change.after = current;
                        return true;
                    }
                    if (!change.hostGestureStarted)
                    {
                        change.before = current;
                        change.after = current;
                        change.hostGestureStarted = true;
                        ++dispatchingBegins;
                        parameter.beginChangeGesture();
                        --dispatchingBegins;
                        if (finishRequested && dispatchingBegins == 0) finish();
                        if (!open || generation != history.generation) return false;
                    }
                    change.after = normalised;
                    if (parameter.getValue() != normalised)
                        parameter.setValueNotifyingHost(normalised);
                    if (open && generation == history.generation) change.after = parameter.getValue();
                    return open && generation == history.generation;
                }
            jassertfalse;
            return false;
        }

        bool hasChanges() const
        {
            const juce::ScopedLock lock(history.mutex);
            return open && generation == history.generation && (restoreState || std::any_of(changes.begin(), changes.end(),
                [](const Change& change) { return change.before != change.after; }));
        }

        bool hasExternalChanges() const
        {
            const juce::ScopedLock lock(history.mutex);
            return open && generation == history.generation && std::any_of(changes.begin(), changes.end(),
                [](const Change& change) { return change.parameter->getValue() != change.after; });
        }

        // Related non-parameter state shares this gesture's undo transaction.
        void setStateChange(std::function<void(bool)> state)
        {
            const juce::ScopedLock lock(history.mutex);
            if (!open || generation != history.generation) return;
            restoreState = std::move(state);
            restoreState(false);
        }

        bool isValid() const
        {
            const juce::ScopedLock lock(history.mutex);
            return open && generation == history.generation;
        }

        const juce::String& description() const { return name; }

    private:
        friend class ParameterHistory;

        void finish()
        {
            const juce::ScopedLock lock(history.mutex);
            if (!open) return;
            if (dispatchingBegins != 0)
            {
                finishRequested = true;
                return;
            }
            open = false;
            history.forgetPendingGesture(this);
            std::erase(history.openGestures, this);
            for (const auto& change : changes)
                if (change.hostGestureStarted)
                {
                    if (generation != history.generation) history.deferEnd(*change.parameter);
                    else change.parameter->endChangeGesture();
                }
            history.finish(std::move(changes), std::move(restoreState), name, generation);
        }

        ParameterHistory& history;
        juce::String name;
        std::vector<Change> changes;
        std::function<void(bool)> restoreState;
        uint64_t generation = 0;
        bool open = true;
        int dispatchingBegins = 0;
        bool finishRequested = false;
        JUCE_DECLARE_NON_COPYABLE(Gesture)
    };

    std::unique_ptr<Gesture> begin(const juce::String& name,
                                   const std::vector<juce::RangedAudioParameter*>& parameters)
    {
        flushPendingGesture();
        return std::make_unique<Gesture>(*this, name, parameters);
    }

    void setPendingGesture(Gesture& gesture, std::function<void()> finishGesture)
    {
        flushPendingGesture();
        const juce::ScopedLock lock(mutex);
        if (!gesture.isValid()) return;
        pendingGesture = &gesture;
        finishPendingGesture = std::move(finishGesture);
        sendChangeMessage();
    }

    void flushPendingGesture()
    {
        std::function<void()> finishGesture;
        {
            const juce::ScopedLock lock(mutex);
            finishGesture = std::move(finishPendingGesture);
            pendingGesture = nullptr;
            finishPendingGesture = nullptr;
        }
        if (finishGesture) finishGesture();
        flushDeferredEnds();
    }

    void setValue(juce::RangedAudioParameter& parameter, float physicalValue)
    {
        const auto current = parameter.getValue();
        if (parameter.convertTo0to1(physicalValue) == current || physicalValue == parameter.convertFrom0to1(current))
            return;
        auto gesture = begin(parameter.getName(100), { &parameter });
        gesture->setValue(parameter, physicalValue);
    }

    bool canUndo() const
    {
        const juce::ScopedLock lock(mutex);
        return !hasUncommittedChanges() ? manager.canUndo()
            : activeGestures == 1 && pendingGesture != nullptr && pendingGesture->hasChanges();
    }

    bool canRedo() const
    {
        const juce::ScopedLock lock(mutex);
        return !hasUncommittedChanges() && manager.canRedo();
    }

    juce::String undoDescription() const
    {
        const juce::ScopedLock lock(mutex);
        return pendingGesture != nullptr && pendingGesture->hasChanges() ? pendingGesture->description() : manager.getUndoDescription();
    }

    juce::String redoDescription() const
    {
        const juce::ScopedLock lock(mutex);
        return manager.getRedoDescription();
    }

    bool undo()
    {
        flushPendingGesture();
        const juce::ScopedLock lock(mutex);
        const auto result = finishUnchangedGestures() && manager.undo();
        sendChangeMessage();
        return result;
    }

    bool redo()
    {
        flushPendingGesture();
        const juce::ScopedLock lock(mutex);
        const auto result = finishUnchangedGestures() && manager.redo();
        sendChangeMessage();
        return result;
    }

    void clear()
    {
        clearForRestore([] {});
    }

    uint64_t restoreGeneration() const
    {
        const juce::ScopedLock lock(mutex);
        return generation;
    }

    template <typename Restore>
    void clearForRestore(Restore&& restore)
    {
        const juce::ScopedLock lock(mutex);
        {
            const juce::ScopedValueSetter<int> restoring(restoreDepth, restoreDepth + 1);
            ++generation;
            pendingGesture = nullptr;
            finishPendingGesture = nullptr;
            const auto gesturesToClose = openGestures;
            for (auto* gesture : gesturesToClose)
                if (std::find(openGestures.begin(), openGestures.end(), gesture) != openGestures.end())
                    gesture->finish();
            manager.clearUndoHistory();
            restore();
        }
        postDeferredEnds();
        sendChangeMessage();
    }

private:
    void deferEnd(juce::RangedAudioParameter& parameter)
    {
        deferredEnds.push_back(&parameter);
        if (restoreDepth == 0) postDeferredEnds();
    }

    void postDeferredEnds()
    {
        if (deferredPosted || deferredEnds.empty()) return;
        deferredPosted = true;
        const auto dispatch = deferredDispatch;
        if (!juce::MessageManager::callAsync([dispatch]
        {
            const juce::ScopedLock lock(dispatch->mutex);
            if (dispatch->owner != nullptr) dispatch->owner->flushDeferredEnds();
        })) deferredPosted = false;
    }

    void flushDeferredEnds()
    {
        const juce::ScopedLock lock(mutex);
        deferredPosted = false;
        if (deferredEnds.empty() || restoreDepth != 0) return;
        auto* messages = juce::MessageManager::getInstanceWithoutCreating();
        if (messages == nullptr || !messages->isThisTheMessageThread())
        {
            postDeferredEnds();
            return;
        }
        // A wrapper may suppress gesture callbacks until its setState call returns.
        // Close on the next message turn, or before a subsequent UI gesture starts.
        while (!deferredEnds.empty())
        {
            auto* parameter = deferredEnds.front();
            deferredEnds.erase(deferredEnds.begin());
            parameter->endChangeGesture();
        }
    }

    bool hasUncommittedChanges() const
    {
        return std::any_of(openGestures.begin(), openGestures.end(),
            [](const Gesture* gesture) { return gesture->hasChanges(); });
    }

    bool finishUnchangedGestures()
    {
        if (hasUncommittedChanges()) return false;
        const auto gesturesToClose = openGestures;
        for (auto* gesture : gesturesToClose)
            if (std::find(openGestures.begin(), openGestures.end(), gesture) != openGestures.end())
                gesture->finish();
        return activeGestures == 0;
    }

    void forgetPendingGesture(const Gesture* gesture)
    {
        const juce::ScopedLock lock(mutex);
        if (pendingGesture == gesture)
        {
            pendingGesture = nullptr;
            finishPendingGesture = nullptr;
        }
    }

    void finish(std::vector<Change> changes, std::function<void(bool)> state,
                const juce::String& name, uint64_t gestureGeneration)
    {
        const juce::ScopedLock lock(mutex);
        --activeGestures;
        changes.erase(std::remove_if(changes.begin(), changes.end(),
            [](const Change& change) { return change.before == change.after; }), changes.end());
        if (gestureGeneration == generation && (!changes.empty() || state))
        {
            manager.beginNewTransaction(name);
            manager.perform(new Action(std::move(changes), std::move(state)));
        }
        sendChangeMessage();
    }

    mutable juce::CriticalSection mutex;
    juce::UndoManager manager { 2048, 64 };
    uint64_t generation = 0;
    int restoreDepth = 0;
    int activeGestures = 0;
    std::vector<Gesture*> openGestures;
    Gesture* pendingGesture = nullptr;
    std::function<void()> finishPendingGesture;
    std::vector<juce::RangedAudioParameter*> deferredEnds;
    bool deferredPosted = false;
    std::shared_ptr<DeferredDispatch> deferredDispatch = std::make_shared<DeferredDispatch>(this);
};
