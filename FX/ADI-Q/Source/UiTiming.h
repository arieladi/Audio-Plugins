#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>

namespace adiq
{
class UiTimingRecorder;

class UiTiming final
{
public:
    UiTiming();
    ~UiTiming();
    bool enabled() const noexcept;
    bool limitReached() const noexcept;
    juce::String path() const;
    void mark(const char* phase, const juce::Component& editor, juce::uint64 sequence = 0,
              int band = -1, juce::Point<float> position = {}, float frequency = 0,
              float gain = 0, float quality = 0, double detail = 0) const noexcept;

private:
    std::shared_ptr<UiTimingRecorder> recorder;
};
}

#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
namespace juce
{
void adiQRecordNativeUiTiming(const char* phase, const void* context, double detail) noexcept;
bool adiQComponentUiTimingEnabled() noexcept;
void adiQRecordComponentUiTiming(const char* phase, const void* component, const void* hwnd,
                                const char* label, int depth) noexcept;
}
#endif
