#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace adi
{
struct InputDrainObservation
{
    double vblankSeconds = 0.0;
    std::uint32_t drag = 0;
    int dispatched = 0;
};

template <std::size_t Capacity = 4096>
class InputDrainObservationBuffer
{
public:
    void beginDrag() noexcept
    {
        if (active) return;
        ++drag;
        if (drag == 0) ++drag;
        active = true;
    }

    void record(double vblankSeconds, int dispatched) noexcept
    {
        if (!active) return;
        if (used < Capacity)
            observations[used++] = {vblankSeconds, drag, dispatched};
        else
            ++dropped;
    }

    void endDrag() noexcept { active = false; }
    bool isActive() const noexcept { return active; }
    std::size_t size() const noexcept { return used; }
    std::uint64_t droppedCount() const noexcept { return dropped; }
    const InputDrainObservation& operator[](std::size_t index) const noexcept { return observations[index]; }

    void clearCompleted() noexcept
    {
        if (active) return;
        used = 0;
        dropped = 0;
    }

private:
    std::array<InputDrainObservation, Capacity> observations{};
    std::size_t used = 0;
    std::uint64_t dropped = 0;
    std::uint32_t drag = 0;
    bool active = false;
};
}
