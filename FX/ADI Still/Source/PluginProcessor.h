#pragma once
#include "../../../Shared/CheckedStateProcessor.h"
#include "../../../Shared/ComparisonSlots.h"
#include "../../../Shared/PeakReadoutReset.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include "ResonanceEngine.h"
#include "ParameterHistory.h"

class StillAudioProcessor final : public adi::CheckedStateProcessor
{
public:
    StillAudioProcessor();
    void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;
    const juce::String getName() const override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override;
    void changeProgramName(int index, const juce::String& newName) override;
    void getStateInformation(juce::MemoryBlock& destination) override;
    bool restoreState(const void* data, int sizeInBytes) override;
    juce::AudioProcessorParameter* getBypassParameter() const override;
    still::Parameters readParameters() const noexcept;
    int activeComparisonSlot() const noexcept { return comparison.activeSlot(); }
    void selectComparisonSlot(int slot);
    void copyComparisonSlot() { comparison.copyCurrentToOther(*this); }
    float heldOutputPeak() const noexcept { return outputPeakHold.load(); }
    float heldReduction() const noexcept { return reductionHold.load(); }
    void resetOutputPeakHold() noexcept { outputPeakHold.reset(); }
    void resetReductionHold() noexcept { reductionHold.reset(); }
    juce::Point<int> editorSize { 1120, 760 };

    juce::AudioProcessorValueTreeState parameters;
    still::ResonanceEngine engine;
    std::atomic<bool> displayVisible { false };
    ParameterHistory history;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void process(juce::AudioBuffer<float>& buffer, bool forceBypass);
    std::array<std::atomic<float>*, 49> rawParameters {};
    std::array<juce::AudioParameterFloat*, 49> floatParameters {};
    adi::ParameterComparisonSlots comparison;
    adi::AtomicPeakHold outputPeakHold;
    adi::AtomicPeakHold reductionHold;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StillAudioProcessor)
};
