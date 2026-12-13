#pragma once
#include "DisplayTelemetry.h"
#include "../../../Shared/CheckedStateProcessor.h"
#include "../../../Shared/ComparisonSlots.h"
#include "Engine.h"
#include "Loudness.h"
class ClipProcessor final : public adi::CheckedStateProcessor, private juce::AudioProcessorValueTreeState::Listener
{
  public:
    ClipProcessor();
    ~ClipProcessor() override;
    const juce::String getName() const override { return "ADI-Clip"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return .5; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Init"; }
    void changeProgramName(int, const juce::String &) override {}
    void prepareToPlay(double, int) override;
    void releaseResources() override { prepared.store(false); }
    void reset() override;
    bool isBusesLayoutSupported(const BusesLayout &) const override;
    void processBlock(juce::AudioBuffer<float> &, juce::MidiBuffer &) override;
    void processBlockBypassed(juce::AudioBuffer<float> &, juce::MidiBuffer &) override;
    void setNonRealtime(bool) noexcept override;
    juce::AudioProcessorParameter *getBypassParameter() const override;
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor *createEditor() override;
    void getStateInformation(juce::MemoryBlock &) override;
    bool restoreState(const void *, int) override;
    adiclip::Values values() const noexcept;
    juce::RangedAudioParameter &parameter(int i) const { return *ranged[(size_t)i]; }
    void setValue(int i, float physical);
    void beginControlEdit(int index, bool wheel);
    bool automaticPlayback() const noexcept { return playbackCeiling.load(std::memory_order_relaxed); }
    void setPlaybackCeiling(bool enabled);
    int effectiveFactor() const noexcept;
    bool exporting() const noexcept { return renderOffline.load(); }
    void apply(const adiclip::Values &, const juce::String &name);
    void comparison(bool second);
    void copyComparison();
    bool comparisonB() const noexcept { return banks.isSecond(); }
    bool savePreset(const juce::File &);
    bool loadPreset(const juce::File &);
    static float targetLufs(float index) noexcept { return -2.f - index; }
    bool applyLoudnessTarget();
    void resetMeters(unsigned mask = 15) noexcept
    {
        meterReset.fetch_or(mask, std::memory_order_release);
        if (mask & 1u)
        {
            integrated.store(adiclip::Loudness::silence, std::memory_order_relaxed);
            momentary.store(adiclip::Loudness::silence, std::memory_order_relaxed);
        }
        if (mask & 2u) peakHold[0].store(0.f, std::memory_order_relaxed);
        if (mask & 4u) peakHold[1].store(0.f, std::memory_order_relaxed);
        if (mask & 8u) clipped.store(0.f, std::memory_order_relaxed);
    }
    juce::UndoManager undo;
    juce::AudioProcessorValueTreeState state;
    std::array<std::atomic<float>, 4> meters{};
    std::array<std::atomic<float>, 2> peakHold{};
    std::atomic<float> integrated{adiclip::Loudness::silence}, momentary{adiclip::Loudness::silence},
        clipped{0};
    std::atomic<bool> historyEnabled{true}, tipsEnabled{true};
    std::unique_ptr<adil::DisplayTelemetry> displayTelemetry=std::make_unique<adil::DisplayTelemetry>();
    std::atomic<int> displayMode{0}, displayScale{2};
    juce::AudioProcessLoadMeasurer cpuLoad;
    juce::Point<int> editorSize{1080, 720};

  private:
    std::vector<float> displayInput, displayDelay;
    size_t displayDelayIndex=0, displayDelayValid=0;
    adiclip::Engine engine;
    adiclip::Loudness loudness;
    std::atomic<unsigned> meterReset{0};
    std::array<std::atomic<float> *, adiclip::count> raw{};
    std::array<juce::RangedAudioParameter *, adiclip::count> ranged{};
    std::array<juce::AudioParameterFloat *, adiclip::count> continuous{};
    adi::ComparisonBank<adiclip::Values> banks{adiclip::defaults()};
    std::atomic<bool> resetPending{false}, prepared{false};
    std::atomic<bool> renderOffline{false}, playbackCeiling{true};
    int lastWheelIndex = -1;
    double lastWheelTime = 0;
    void parameterChanged(const juce::String &, float) override;
    void process(juce::AudioBuffer<float> &, bool);
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ClipProcessor)
};
