#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace adil
{
namespace midi_detail
{
inline bool storeForGeneration(std::atomic<uint64_t>& entry, uint64_t replacement) noexcept
{
    auto previous = entry.load(std::memory_order_acquire);
    const auto previousStamp = static_cast<uint32_t>(previous >> 32);
    const auto replacementStamp = static_cast<uint32_t>(replacement >> 32);
    if (static_cast<int32_t>(previousStamp - replacementStamp) > 0) return false;
    return entry.compare_exchange_strong(previous, replacement, std::memory_order_acq_rel, std::memory_order_acquire);
}
}

class MidiLearn final
{
public:
    static constexpr int controllerCount = 128;
    using Mapping = std::array<int, controllerCount>;

    struct Change
    {
        int parameterIndex = -1;
        float normalised = 0.0f;
    };

    MidiLearn()
    {
        for (auto& entry : mappings) entry.store(0, std::memory_order_relaxed);
    }

    bool arm(int parameterIndex, int parameterCount) noexcept
    {
        if (parameterIndex < 0 || parameterIndex >= parameterCount) return false;
        return midi_detail::storeForGeneration(armed,
            encode(generation.load(std::memory_order_acquire), parameterIndex));
    }

    void cancel() noexcept
    {
        midi_detail::storeForGeneration(armed, encode(generation.load(std::memory_order_acquire), -1));
    }

    int armedParameter() const noexcept
    {
        return decode(armed.load(std::memory_order_acquire), generation.load(std::memory_order_acquire));
    }

    int mappingFor(int controller) const noexcept
    {
        if (controller < 0 || controller >= controllerCount) return -1;
        return decode(mappings[static_cast<size_t>(controller)].load(std::memory_order_acquire),
                      generation.load(std::memory_order_acquire));
    }

    void clear() noexcept
    {
        const std::lock_guard lock(configurationMutex);
        const auto nextGeneration = generation.load(std::memory_order_acquire) + 1;
        armed.store(encode(nextGeneration, -1), std::memory_order_release);
        generation.store(nextGeneration, std::memory_order_release);
    }

    Mapping snapshot() const noexcept
    {
        const std::lock_guard lock(configurationMutex);
        Mapping result;
        const auto currentGeneration = generation.load(std::memory_order_acquire);
        for (size_t index = 0; index < result.size(); ++index)
            result[index] = decode(mappings[index].load(std::memory_order_acquire), currentGeneration);
        return result;
    }

    void restore(const Mapping& restored) noexcept
    {
        const std::lock_guard lock(configurationMutex);
        const auto nextGeneration = generation.load(std::memory_order_acquire) + 1;
        armed.store(encode(nextGeneration, -1), std::memory_order_release);
        for (size_t index = 0; index < restored.size(); ++index)
            mappings[index].store(encode(nextGeneration, restored[index]), std::memory_order_release);
        generation.store(nextGeneration, std::memory_order_release);
    }

    Change controller(int controller, int value, int parameterCount) noexcept
    {
        if (controller < 0 || controller >= controllerCount || value < 0 || value > 127) return {};
        const auto currentGeneration = generation.load(std::memory_order_acquire);
        auto pending = armed.load(std::memory_order_acquire);
        const auto target = decode(pending, currentGeneration);
        auto& mapping = mappings[static_cast<size_t>(controller)];
        if (target >= 0 && target < parameterCount
            && armed.compare_exchange_strong(pending, encode(currentGeneration, -1),
                std::memory_order_acq_rel, std::memory_order_acquire))
            midi_detail::storeForGeneration(mapping, encode(currentGeneration, target));
        const auto parameterIndex = decode(mapping.load(std::memory_order_acquire), currentGeneration);
        if (generation.load(std::memory_order_acquire) != currentGeneration
            || parameterIndex < 0 || parameterIndex >= parameterCount) return {};
        return { parameterIndex, static_cast<float>(value) / 127.0f };
    }

private:
    static uint64_t encode(uint32_t stamp, int parameterIndex) noexcept
    {
        return (static_cast<uint64_t>(stamp) << 32) | static_cast<uint32_t>(parameterIndex + 1);
    }

    static int decode(uint64_t entry, uint32_t stamp) noexcept
    {
        if (static_cast<uint32_t>(entry >> 32) != stamp || static_cast<uint32_t>(entry) == 0) return -1;
        return static_cast<int>(static_cast<uint32_t>(entry) - 1);
    }

    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    std::array<std::atomic<uint64_t>, controllerCount> mappings;
    std::atomic<uint64_t> armed { 0 };
    std::atomic<uint32_t> generation { 1 };
    mutable std::mutex configurationMutex;
};
}
