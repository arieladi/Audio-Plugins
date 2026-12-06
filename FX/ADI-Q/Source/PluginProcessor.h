#pragma once
#include "../../../Shared/CheckedStateProcessor.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include "../ThirdParty/ZLEqualizer/source/zlp/zlp.hpp"
#include "ParameterHistory.h"
#include "SpectrumTap.h"
#include "SpectralDynamics.h"
#include "MidiLearn.h"

class ADIQAudioProcessor final : public adi::CheckedStateProcessor, private juce::AudioProcessorListener
{
public:
    ADIQAudioProcessor();
    ~ADIQAudioProcessor() override;

    void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    void processBlock(juce::AudioBuffer<double>& buffer, juce::MidiBuffer& midi) override;
    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    void processBlockBypassed(juce::AudioBuffer<double>& buffer, juce::MidiBuffer& midi) override;
    bool supportsDoublePrecisionProcessing() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Init"; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock& destination) override;
    bool restoreState(const void* data, int sizeInBytes) override;
    juce::AudioProcessorParameter* getBypassParameter() const override;
    bool armMidiLearn(const juce::String& parameterId);
    void cancelMidiLearn() noexcept { midiLearn.cancel(); }
    void clearMidiMappings() noexcept { midiLearn.clear(); }
    int midiLearnParameter() const noexcept { return midiLearn.armedParameter(); }
    int midiMappingForController(int controllerNumber) const noexcept { return midiLearn.mappingFor(controllerNumber); }

    zlp::Controller& getController() noexcept { return controller; }
    double getAtomicSampleRate() const noexcept { return currentSampleRate.load(std::memory_order_relaxed); }
    static juce::String bandParameterId(const juce::String& base, size_t index)
    {
        return base + juce::String(static_cast<int>(index));
    }
    int popSpectrum(float* input, float* output, int capacity) noexcept
    {
        return spectrum.pop(input, output, capacity);
    }
    int popStereoSpectrum(float* inputLeft, float* inputRight, float* outputLeft, float* outputRight,
                          int capacity) noexcept
    {
        return spectrum.popStereo(inputLeft, inputRight, outputLeft, outputRight, capacity);
    }
    void setSpectrumEnabled(bool enabled) noexcept { spectrumEnabled.store(enabled, std::memory_order_relaxed); }
    void copySpectralDisplay(std::array<float, SpectralDynamics::displayBinCount>& dynamicDb,
                             std::array<float, SpectralDynamics::bandCount>& bandPeakChangeDb) const noexcept
    {
        spectralDynamics.copyDisplay(dynamicDb, bandPeakChangeDb);
    }
    void setSpectralDisplayEnabled(bool enabled) noexcept { spectralDynamics.setDisplayEnabled(enabled); }

    juce::AudioProcessorValueTreeState parameters;
    ParameterHistory history;
    juce::Point<int> editorSize { 1100, 700 };

private:
    template <typename Sample>
    void process(juce::AudioBuffer<Sample>& buffer, bool forceBypass);

    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override
    {
        parameterRevision.fetch_add(1, std::memory_order_release);
    }
    void audioProcessorChanged(juce::AudioProcessor*, const juce::AudioProcessorListener::ChangeDetails&) override {}
    void synchronizeExtendedParameters(bool force = false) noexcept;
    void delayDetector(int samples) noexcept;
    void processMidi(const juce::MidiBuffer& midi);

    struct ExtendedBandParameters
    {
        std::array<std::atomic<float>*, 22> values {};
    };

    zlp::Controller controller;
    SpectralDynamics spectralDynamics;
    std::atomic<std::uint64_t> parameterRevision { 0 };
    std::uint64_t appliedRevision = 0;
    std::array<ExtendedBandParameters, zlp::kBandNum> extendedParameters;
    std::array<SpectralDynamics::Band, zlp::kBandNum> currentSpectralBands;
    std::array<float, zlp::kBandNum> currentFractionalSlopes {};
    std::atomic<float>* spectralResolution = nullptr;
    std::atomic<float>* gainScale = nullptr;
    std::array<std::vector<double>, 2> detectorDelay;
    int detectorDelayPosition = 0;
    bool detectorDelayFilled = false;
    int spectralLatency = 0;
    std::array<std::unique_ptr<zlp::FilterAttach>, zlp::kBandNum> filterAttachments;
    std::array<std::unique_ptr<zlp::FilterDynamicAttach>, zlp::kBandNum> dynamicAttachments;
    std::array<std::unique_ptr<zlp::FilterSideAttach>, zlp::kBandNum> sideAttachments;
    zlp::ChoreAttach globalAttachment;
    std::array<std::vector<double>, 2> mainStorage;
    std::array<std::vector<double>, 2> sideStorage;
    std::array<double*, 2> mainPointers {};
    std::array<double*, 2> sidePointers {};
    std::array<std::vector<float>, 2> spectrumInput;
    SpectrumTap spectrum;
    std::atomic<bool> spectrumEnabled { false };
    std::atomic<double> currentSampleRate { 48000.0 };
    std::atomic<float>* externalSidechain = nullptr;
    std::atomic<float>* bypassParameter = nullptr;
    juce::AudioProcessorParameter* hostBypassParameter = nullptr;
    int preparedCapacity = 0;
    bool prepared = false;
    adiq::MidiLearn midiLearn;
    std::vector<juce::RangedAudioParameter*> midiParameters;
    std::vector<bool> midiFrequencyParameters;
    const juce::NormalisableRange<float> midiFrequencyRange = zlp::getLogMidRange(10.0f, 30000.0f, 1000.0f, 0.0f);
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ADIQAudioProcessor)
};
