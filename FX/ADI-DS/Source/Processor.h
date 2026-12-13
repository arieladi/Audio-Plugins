#pragma once
#include "../../../Shared/ComparisonSlots.h"
#include "../../../Shared/MeterColumnClock.h"
#include "../../../Shared/MidiMappedProcessor.h"
#include "Parameters.h"
#include "SpectrumMailbox.h"
#include "adi/mix/deesser/Processor.hpp"

namespace adids {
class Processor final : public adi::MidiMappedProcessor {
public:
  Processor();
  const juce::String getName() const override { return "ADI-DS"; }
  bool acceptsMidi() const override { return true; }
  bool producesMidi() const override { return false; }
  bool isMidiEffect() const override { return false; }
  double getTailLengthSeconds() const override { return .03; }
  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return "Init"; }
  void changeProgramName(int, const juce::String &) override {}
  void prepareToPlay(double, int) override;
  void releaseResources() override;
  void reset() override;
  bool isBusesLayoutSupported(const BusesLayout &) const override;
  void processBlock(juce::AudioBuffer<float> &, juce::MidiBuffer &) override;
  void processBlockBypassed(juce::AudioBuffer<float> &,
                            juce::MidiBuffer &) override;
  juce::AudioProcessorParameter *getBypassParameter() const override {
    return state.getParameter(ids[bypass]);
  }
  bool hasEditor() const override { return true; }
  juce::AudioProcessorEditor *createEditor() override;
  void getStateInformation(juce::MemoryBlock &) override;
  bool restoreState(const void *, int) override;
  int activeComparisonSlot() const noexcept { return comparison.activeSlot(); }
  void selectComparisonSlot(int slot);
  void copyComparisonSlot() { comparison.copyCurrentToOther(*this); }
  juce::UndoManager undo;
  juce::AudioProcessorValueTreeState state;
  void setDisplaySubscribed(bool active) noexcept;
  const SpectrumFrame *takeLatestSpectrum() noexcept;
  static constexpr unsigned columns = 480;
  struct Column {
    std::atomic<float> inputL{0}, inputR{0}, outputL{0}, outputR{0}, keyBand{0},
        gainMin{1};
  };
  std::array<Column, columns> history;
  std::atomic<unsigned> published{0};

private:
  adi::mix::deesser::Options options(bool hostBypass) const noexcept;
  void process(juce::AudioBuffer<float> &, juce::MidiBuffer &, bool);
  void publishMeters(const float *const *programme, int count, unsigned subscription);
  std::array<std::atomic<float> *, controlCount> raw{};
  std::unique_ptr<adi::mix::deesser::Processor> engine;
  juce::AudioBuffer<float> tap;
  std::vector<float> mono;
  std::atomic<unsigned> displaySubscription{0};
  SpectrumMailbox spectrumMailbox;
  adi::MeterColumnClock meterClock;
  int capacity = 1, elapsed = 0;
  std::array<float, 6> peaks{};
  std::atomic<bool> recalled{false};
  adi::ParameterComparisonSlots comparison;
};
} // namespace adids
