#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <atomic>
#include <initializer_list>
#include <utility>

namespace adi
{
template <typename ResetFn>
struct PeakReadoutZone
{
    juce::Rectangle<int> bounds;
    ResetFn onReset;
};

template <typename ResetFn>
inline PeakReadoutZone<ResetFn> peakReadoutZone(juce::Rectangle<int> bounds, ResetFn&& onReset)
{
    return { bounds, std::forward<ResetFn>(onReset) };
}

// Dispatches a primary click to the first matching peak or reduction readout zone.
template <typename... Zones>
inline bool handlePeakReadoutClick(const juce::MouseEvent& event, Zones&&... zones)
{
    if (event.mods.isPopupMenu())
        return false;
    const auto position = event.getPosition();
    bool handled = false;
    (void)std::initializer_list<int>{
        (!handled && zones.bounds.contains(position)
            ? (zones.onReset(), handled = true, 0)
            : 0)...
    };
    return handled;
}

// Wait-free held peak shared between the audio thread and UI click-reset.
class AtomicPeakHold
{
public:
    void update(float value) noexcept
    {
        if (clearPending.exchange(false, std::memory_order_acq_rel))
            audioHeld = 0.0f;
        audioHeld = std::max(audioHeld, value);
        published.store(audioHeld, std::memory_order_relaxed);
    }

    void reset() noexcept
    {
        clearPending.store(true, std::memory_order_release);
        published.store(0.0f, std::memory_order_relaxed);
    }

    float load() const noexcept { return published.load(std::memory_order_relaxed); }

private:
    float audioHeld = 0.0f;
    std::atomic<float> published { 0.0f };
    std::atomic<bool> clearPending { false };
};
}
