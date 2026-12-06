#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace adi
{
class CheckedStateProcessor : public juce::AudioProcessor
{
public:
    using juce::AudioProcessor::AudioProcessor;

    // Both host formats use the processor's single transactional state reader.
    void setStateInformation(const void* data, int size) final { restoreState(data, size); }
    virtual bool restoreState(const void* data, int size) = 0;
};
}
