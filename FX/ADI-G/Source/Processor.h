#pragma once
#include "../../../Shared/ComparisonSlots.h"
#include "../../../Shared/MidiMappedProcessor.h"
#include "../../../Shared/MeterColumnClock.h"
#include "GateAudio.h"
#include <array>
#include <bitset>

namespace adig
{
class Processor final : public adi::MidiMappedProcessor
{
  public:
    Processor();
    const juce::String getName() const override { return "ADI-G"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return .02; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Init"; }
    void changeProgramName(int, const juce::String&) override {}
    void prepareToPlay(double, int) override;
    void releaseResources() override;
    void reset() override;
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorParameter* getBypassParameter() const override
    {
        return state.getParameter(ids[bypass]);
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    void getStateInformation(juce::MemoryBlock&) override;
    bool restoreState(const void*, int) override;
    int activeComparisonSlot() const noexcept { return comparison.activeSlot(); }
    void selectComparisonSlot(int slot);
    void copyComparisonSlot() { comparison.copyCurrentToOther(*this); }

    juce::UndoManager undo;
    juce::AudioProcessorValueTreeState state;
    std::atomic<bool> watchMeters{false};
    static constexpr unsigned columns = 720;
    struct Column
    {
        std::atomic<float> in{0}, out{0}, inputL{0}, inputR{0}, outputL{0}, outputR{0}, key{0};
        std::atomic<float> gainMin{1}, gainMax{1};
    };
    std::array<Column, columns> history;
    std::atomic<unsigned> published{0};
    float staticOutputDb(float inputDb, bool previouslyOpen) const noexcept;

  private:
    Controls controls() const noexcept;
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&, bool);
    void note(const juce::MidiMessage&) noexcept;
    std::array<std::atomic<float>*, controlCount> raw{};
    std::unique_ptr<GateAudio> engine;
    std::vector<float> monoPlane;
    juce::AudioBuffer<float> displayInput, displayGain;
    std::array<std::bitset<128>, 16> held{};
    int noteCount = 0, meterFrames = 0;
    adi::MeterColumnClock meterClock;
    std::array<float, 2> meterInput{}, meterOutput{};
    float meterKey = 0, meterMin = 1, meterMax = 1;
    std::atomic<bool> recall{false};
    adi::ParameterComparisonSlots comparison;
};
} // namespace adig
