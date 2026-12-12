#pragma once

#include "DecimalFloat.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace adi
{
// Two-slot A/B comparison bank shared across suite plug-in processors.
template <typename Snapshot>
class ComparisonBank
{
public:
    ComparisonBank() = default;
    explicit ComparisonBank(const Snapshot& initial) : slots { initial, initial } {}

    void reset(const Snapshot& initial)
    {
        slots[0] = initial;
        slots[1] = initial;
        second = false;
    }

    bool isSecond() const noexcept { return second; }
    int activeIndex() const noexcept { return second ? 1 : 0; }
    int inactiveIndex() const noexcept { return second ? 0 : 1; }

    const Snapshot& slot(int index) const noexcept { return slots[index == 1 ? 1u : 0u]; }
    Snapshot& slot(int index) noexcept { return slots[index == 1 ? 1u : 0u]; }
    const Snapshot& slotA() const noexcept { return slots[0]; }
    const Snapshot& slotB() const noexcept { return slots[1]; }

    void storeActive(const Snapshot& current) { slots[static_cast<std::size_t>(activeIndex())] = current; }
    void copyToInactive(const Snapshot& current) { slots[static_cast<std::size_t>(inactiveIndex())] = current; }

    bool switchSlot(bool useSecond, const Snapshot& current, Snapshot& targetOut)
    {
        if (useSecond == second)
            return false;
        storeActive(current);
        second = useSecond;
        targetOut = slots[static_cast<std::size_t>(activeIndex())];
        return true;
    }

    void restore(const Snapshot& a, const Snapshot& b, bool useSecond)
    {
        slots[0] = a;
        slots[1] = b;
        second = useSecond;
    }

private:
    std::array<Snapshot, 2> slots {};
    bool second = false;
};

// UndoableAction keeping ComparisonBank active slot and stored snapshots in sync on Undo/Redo.
template <typename Bank>
class ComparisonBankUndoAction final : public juce::UndoableAction
{
public:
    ComparisonBankUndoAction(Bank& target, Bank beforeState, Bank afterState)
        : bank(target), before(std::move(beforeState)), after(std::move(afterState)) {}

    bool perform() override
    {
        bank = after;
        return true;
    }

    bool undo() override
    {
        bank = before;
        return true;
    }

    int getSizeInUnits() override { return 1; }

private:
    Bank& bank;
    Bank before;
    Bank after;
};

// Processor-owned A/B parameter slots with ValueTree state persistence.
class ParameterComparisonSlots
{
public:
    struct Restored
    {
        std::vector<float> slotA;
        std::vector<float> slotB;
        bool second = false;
        bool present = false;
    };

    static std::vector<float> capture(const juce::AudioProcessor& processor)
    {
        const auto& params = processor.getParameters();
        std::vector<float> values;
        values.reserve(static_cast<std::size_t>(params.size()));
        for (const auto* parameter : params)
        {
            if (parameter == nullptr)
            {
                values.push_back(0.0f);
                continue;
            }
            const float raw = parameter->getValue();
            if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*>(parameter))
            {
                const auto& range = ranged->getNormalisableRange();
                values.push_back(ranged->convertTo0to1(range.snapToLegalValue(ranged->convertFrom0to1(raw))));
            }
            else
            {
                values.push_back(raw);
            }
        }
        return values;
    }

    void initialize(const juce::AudioProcessor& processor) { bank.reset(capture(processor)); }

    int activeSlot() const noexcept { return bank.activeIndex(); }
    bool isSecond() const noexcept { return bank.isSecond(); }

    void copyCurrentToOther(const juce::AudioProcessor& processor)
    {
        ensureSized(processor);
        bank.copyToInactive(capture(processor));
    }

    bool switchSlot(int targetSlot, const juce::AudioProcessor& processor, std::vector<float>& targetValues)
    {
        ensureSized(processor);
        return bank.switchSlot(targetSlot == 1, capture(processor), targetValues);
    }

    template <typename ApplyFn>
    bool selectSlot(int targetSlot, const juce::AudioProcessor& processor, ApplyFn&& apply)
    {
        std::vector<float> targetValues;
        if (!switchSlot(targetSlot, processor, targetValues))
            return false;
        apply(targetValues);
        return true;
    }

    bool selectSlotWithUndo(int targetSlot,
                            juce::AudioProcessor& processor,
                            juce::AudioProcessorValueTreeState& state,
                            juce::UndoManager& undo)
    {
        ensureSized(processor);
        const auto before = bank;
        auto after = bank;
        std::vector<float> targetValues;
        if (!after.switchSlot(targetSlot == 1, capture(processor), targetValues))
            return false;
        state.copyState();
        undo.beginNewTransaction("A/B");
        undo.perform(new ComparisonBankUndoAction<ComparisonBank<std::vector<float>>>(bank, before, after));
        applyValues(processor, targetValues);
        state.copyState();
        return true;
    }

    void writeToTree(juce::ValueTree& tree, const juce::AudioProcessor& processor) const
    {
        tree.removeChild(tree.getChildWithName("Comparison"), nullptr);
        const auto current = capture(processor);
        const auto& params = processor.getParameters();
        const auto expected = static_cast<std::size_t>(params.size());
        const auto& slotAValues = (!bank.isSecond() || bank.slotA().size() != expected) ? current : bank.slotA();
        const auto& slotBValues = (bank.isSecond() || bank.slotB().size() != expected) ? current : bank.slotB();

        juce::ValueTree comparison("Comparison");
        comparison.setProperty("active", bank.activeIndex(), nullptr);
        auto writeSlot = [&](const char* name, const std::vector<float>& values)
        {
            juce::ValueTree node(name);
            for (int index = 0; index < params.size(); ++index)
                if (const auto* withId = dynamic_cast<const juce::AudioProcessorParameterWithID*>(params[index]))
                    node.setProperty(withId->paramID, static_cast<double>(values[static_cast<std::size_t>(index)]), nullptr);
            return node;
        };
        comparison.appendChild(writeSlot("SlotA", slotAValues), nullptr);
        comparison.appendChild(writeSlot("SlotB", slotBValues), nullptr);
        tree.appendChild(comparison, nullptr);
    }

    static bool readFromTree(juce::ValueTree& tree, const juce::AudioProcessor& processor, Restored& out)
    {
        out = {};
        const auto saved = tree.getChildWithName("Comparison");
        if (!saved.isValid())
            return true;
        if (saved.getNumChildren() != 2 || saved.getNumProperties() != 1 || !saved.hasProperty("active"))
            return false;
        const auto activeText = saved["active"].toString();
        if (activeText != "0" && activeText != "1")
            return false;
        const auto nodeA = saved.getChildWithName("SlotA");
        const auto nodeB = saved.getChildWithName("SlotB");
        const auto& params = processor.getParameters();
        if (!nodeA.isValid() || !nodeB.isValid() || nodeA.getNumChildren() != 0 || nodeB.getNumChildren() != 0
            || nodeA.getNumProperties() != params.size() || nodeB.getNumProperties() != params.size())
            return false;
        auto parseSlot = [&](const juce::ValueTree& node, std::vector<float>& values)
        {
            values.resize(static_cast<std::size_t>(params.size()));
            for (int index = 0; index < params.size(); ++index)
            {
                const auto* withId = dynamic_cast<const juce::AudioProcessorParameterWithID*>(params[index]);
                if (withId == nullptr || !node.hasProperty(withId->paramID))
                    return false;
                float parsed = 0.0f;
                if (!parseNormalisedFloat(node[withId->paramID].toString(), parsed))
                    return false;
                values[static_cast<std::size_t>(index)] = parsed;
            }
            return true;
        };
        if (!parseSlot(nodeA, out.slotA) || !parseSlot(nodeB, out.slotB))
            return false;
        out.second = (activeText == "1");
        out.present = true;
        tree.removeChild(saved, nullptr);
        return true;
    }

    void applyRestored(const Restored& restored, const juce::AudioProcessor& processor)
    {
        if (restored.present)
            bank.restore(restored.slotA, restored.slotB, restored.second);
        else
            initialize(processor);
    }

    static void applyToState(juce::AudioProcessor& processor,
                             juce::AudioProcessorValueTreeState& state,
                             juce::UndoManager& undo,
                             const std::vector<float>& values)
    {
        state.copyState();
        undo.beginNewTransaction("A/B");
        applyValues(processor, values);
        state.copyState();
    }

private:
    static void applyValues(juce::AudioProcessor& processor, const std::vector<float>& values)
    {
        const auto& params = processor.getParameters();
        const auto count = std::min(static_cast<std::size_t>(params.size()), values.size());
        for (std::size_t index = 0; index < count; ++index)
        {
            auto* parameter = params[static_cast<int>(index)];
            const float current = parameter->getValue();
            const float target = values[index];
            if (current < target || current > target)
            {
                parameter->beginChangeGesture();
                parameter->setValueNotifyingHost(target);
                parameter->endChangeGesture();
            }
        }
    }

    static bool parseNormalisedFloat(const juce::String& text, float& out) noexcept
    {
        const auto bytes = text.toStdString();
        if (bytes.empty())
            return false;
        double value = 0.0;
        const auto result = adi::fromCharsFloat(bytes.data(), bytes.data() + bytes.size(), value);
        if (result.ec != std::errc{} || result.ptr != bytes.data() + bytes.size()
            || !std::isfinite(value) || value < 0.0 || value > 1.0)
            return false;
        out = static_cast<float>(value);
        return true;
    }

    void ensureSized(const juce::AudioProcessor& processor)
    {
        const auto expected = static_cast<std::size_t>(processor.getParameters().size());
        if (bank.slotA().size() != expected || bank.slotB().size() != expected)
            initialize(processor);
    }

    ComparisonBank<std::vector<float>> bank;
};
}
