#pragma once
#include "../../../Shared/ComparisonSlots.h"
#include "../../../Shared/MidiMappedProcessor.h"
#include "Parameters.h"

namespace adic {
class Engine;
struct PlotState;
class Processor final : public adi::MidiMappedProcessor, private juce::AudioProcessorValueTreeState::Listener,
                        private juce::AsyncUpdater {
public:
    Processor();
    ~Processor() override;
    const juce::String getName() const override { return "ADI-C"; }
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
    void setNonRealtime(bool offline) noexcept override;
    void setPlaybackQualityLimit(bool enabled);
    bool playbackQualityLimited() const noexcept { return limitPlayback.load(std::memory_order_relaxed); }
    int effectiveQuality() const noexcept;
    void releaseResources() override;
    void reset() override;
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorParameter* getBypassParameter() const override { return state.getParameter(ids[bypass]); }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    void getStateInformation(juce::MemoryBlock&) override;
    bool restoreState(const void*, int) override;
    bool loadUserPreset(const void*, int);
    void loadDefaultPreset();
    int activeComparisonSlot() const noexcept { return comparison.activeSlot(); }
    void selectComparisonSlot(int slot);
    void copyComparisonSlot() { comparison.copyCurrentToOther(*this); }
    bool isControlAvailable(Control) const noexcept;
    bool isChoiceAvailable(Control, int index) const noexcept;
    float staticOutputDb(float inputDb) const noexcept;
    float keyResponseDb(float hz, int placement) const noexcept;

    juce::UndoManager undo;
    juce::AudioProcessorValueTreeState state;
    std::atomic<bool> watchMeters{false};
    static constexpr unsigned columns = 720;
    struct Column {
        std::atomic<float> inputL{}, inputR{}, outputL{}, outputR{}, key{}, gainMin{1}, gainMax{1};
    };
    std::array<Column, columns> history;
    std::atomic<unsigned> published{0};

private:
    bool applyState(const void*, int, bool userPreset);
    void render(juce::AudioBuffer<float>&, juce::MidiBuffer&, bool bypassed);
    void parameterChanged(const juce::String &, float) override;
    void refreshLatency() noexcept;
    void handleAsyncUpdate() override;
    std::atomic<bool> limitPlayback{false};
    std::atomic<std::uint32_t> modulationSeed{static_cast<std::uint32_t>(juce::Random::getSystemRandom().nextInt())};
    std::array<std::atomic<int>, 6> converterLatency{};
    std::atomic<float> preparedRate{0.f};
    std::array<float, controlCount> readControls() const noexcept;
    std::unique_ptr<Engine> engine;
    mutable std::unique_ptr<PlotState> plot;
    std::atomic<bool> controlsDirty{true};
    std::array<std::atomic<float>*, controlCount> raw{};
    std::atomic<bool> recalled{false};
    adi::ParameterComparisonSlots comparison;
};
} // namespace adic
