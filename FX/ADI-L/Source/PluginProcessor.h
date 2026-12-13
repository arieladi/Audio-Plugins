#pragma once
#include "../../../Shared/CheckedStateProcessor.h"
#include "../../../Shared/ComparisonSlots.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include "DspEngine.h"
#include "MidiLearn.h"
#include "ParameterHistory.h"
#include "Parameters.h"
#include <array>

class ADILAudioProcessor final : public adi::CheckedStateProcessor, private juce::Timer
{
public:
    using Snapshot = std::array<float, adil::parameterCount>;
    ADILAudioProcessor();
    ~ADILAudioProcessor() override;
    void prepareToPlay(double sampleRate, int maximumBlock) override;
    void releaseResources() override;
    void reset() override;
    void setNonRealtime(bool offline) noexcept override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "ADI-L"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 1.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Init"; }
    void changeProgramName(int, const juce::String&) override {}
    juce::AudioProcessorParameter* getBypassParameter() const override;
    void getStateInformation(juce::MemoryBlock& destination) override;
    bool restoreState(const void* data, int bytes) override;

    float value(adil::ParameterIndex index) const noexcept;
    juce::RangedAudioParameter& parameter(adil::ParameterIndex index) const;
    adil::EngineSettings settings() const noexcept;
    void setPlaybackBudgetEnabled(bool);
    bool isPlaybackBudgetEnabled() const noexcept { return playbackBudget.load(std::memory_order_relaxed); }
    int activeOversampling() const noexcept { return activeEngine.load(std::memory_order_acquire)->activeOversampling(); }
    Snapshot capture() const noexcept;
    bool validateSnapshot(const Snapshot& snapshot) const noexcept;
    bool applySnapshot(const Snapshot& snapshot, const juce::String& description, bool respectOutputLock = true);
    void resetToInit();
    void selectComparison(bool useSecond);
    void copyComparison();
    bool secondComparisonSelected() const noexcept { return comparisonSecond.load(); }
    bool armMidiLearn(adil::ParameterIndex index);
    void cancelMidiLearn() noexcept { midiLearn.cancel(); }
    void clearMidiMappings() noexcept { midiLearn.clear(); }
    int midiLearnParameter() const noexcept { return midiLearn.armedParameter(); }
    int midiMapping(int controller) const noexcept { return midiLearn.mappingFor(controller); }
    juce::Result savePreset(const juce::File& file, const juce::String& name);
    juce::Result loadPreset(const juce::File& file);
    static juce::File presetDirectory();
    juce::String presetName() const;
    juce::Point<int> getEditorSize() const;
    void setEditorSize(juce::Point<int> size);
    adil::MeterSnapshot meters() const noexcept { return activeEngine.load(std::memory_order_acquire)->getMeterSnapshot(); }
    void resetMeters() noexcept { activeEngine.load(std::memory_order_acquire)->resetMeters(); }
    void resetPeakHold() noexcept
    {
        engine.resetPeakHold();
        exportEngine.resetPeakHold();
    }
    void resetGainReductionHold() noexcept
    {
        engine.resetGainReductionHold();
        exportEngine.resetGainReductionHold();
    }
    void resetLoudness() noexcept
    {
        engine.resetLoudness();
        exportEngine.resetLoudness();
    }
    void setDspRecording(bool enabled) noexcept
    {
        engine.setLoudnessRecording(enabled);
        exportEngine.setLoudnessRecording(enabled);
    }
    void enableDisplayHistory(bool enabled) noexcept
    {
        engine.enableDisplayHistory(enabled);
        exportEngine.enableDisplayHistory(enabled);
    }
    bool popDisplayFrame(adil::DisplayFrame& frame) noexcept
    {
        return activeEngine.load(std::memory_order_acquire)->popDisplayFrame(frame);
    }

    juce::AudioProcessorValueTreeState parameters;
    ParameterHistory history;
    juce::Point<int> editorSize{1100, 720};

private:
    void process(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi, bool forceBypass);
    void render(juce::AudioBuffer<float>& main, juce::AudioBuffer<float>& detector, int offset, int count, bool forceBypass,
                adil::DspEngine::BlockContext blockContext);
    void applySnapshotValues(ParameterHistory::Gesture&, const Snapshot&, bool respectOutputLock);
    void timerCallback() override;
    void updateProcessingMode() noexcept;
    juce::var snapshotDocument(const Snapshot& snapshot) const;
    bool parseSnapshot(const juce::var& document, Snapshot& snapshot) const;
    static bool parseDocument(const void* data, int bytes, juce::var& document);

    adil::DspEngine engine, exportEngine;
    std::atomic<adil::DspEngine*> activeEngine{&engine};
    std::atomic<int> playbackCeiling{32};
    std::atomic<bool> playbackBudget{false};
    double preparedRate = 48000.0;
    int preparedBlock = 512;
    bool exportFailed = false;
    adil::MidiLearn midiLearn;
    std::array<std::atomic<float>*, adil::parameterCount> raw{};
    std::array<juce::RangedAudioParameter*, adil::parameterCount> ranged{};
    std::array<float*, adil::MeterSnapshot::maximumChannels> mainPointers{};
    std::array<const float*, adil::MeterSnapshot::maximumChannels> detectorPointers{};
    Snapshot initial{};
    adi::ComparisonBank<Snapshot> comparison;
    std::atomic<bool> comparisonSecond{false};
    mutable juce::CriticalSection workflowMutex;
    juce::String currentPreset{"Init"};
    bool prepared = false;
    bool wasPlaying = false;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ADILAudioProcessor)
};
