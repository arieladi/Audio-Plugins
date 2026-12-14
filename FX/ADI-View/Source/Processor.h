#pragma once
#include "CheckedStateProcessor.h"
#include "PresetBar.h"
#include "FileAudition.h"
#include "ReferenceMonitor.h"
#include "HostFamily.h"
#include "LayerTransport.h"
#include "ProductIdentity.h"
#include "MusicalScopeClock.h"
#include <atomic>
#include <mutex>

namespace adi::view
{
class Processor final : public adi::CheckedStateProcessor, public HostTrackRole, private juce::Timer
{
public:
    explicit Processor(bool isSend,const juce::File& startupLayout={});
    ~Processor() override;
    // The receiver requests the host's musical position only for a visible musical scope.
    std::atomic<bool> wantsMusicalClock {};
    MusicalClockExchange musicalClock;
    void requestScopeMidi(bool wanted) noexcept {
        if (bool(scopeMidiSubscription.load(std::memory_order_relaxed)&1u)!=wanted)
            scopeMidiSubscription.fetch_add(1,std::memory_order_relaxed);
    }
    const bool isSend;
    const std::uint64_t liveId;
    const std::string hostFamily;
    const juce::String getName() const override { return isSend ? sendName : "ADI-View"; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void prepareToPlay(double, int) override;
    void releaseResources() override;
    void reset() override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    void getStateInformation(juce::MemoryBlock&) override;
    bool restoreState(const void*,int) override;
    void updateTrackProperties(const TrackProperties&) override;
    void setMasterTrack(bool value) override { master.store(value); }
    juce::ValueTree settings() const;
    void edit(const std::function<void(juce::ValueTree&)>&);
    FileAudition fileAudition;
    ReferenceMonitor referenceMonitor;
    juce::String monitorPane; // Transient editor control. Never written to the project.
    adi::PresetSession presetSession; // Editor-side preset tracking. Never written to the project.
    std::atomic<bool> presetSessionInvalidated {};
    void setPresetDirectoryForTesting(const juce::File& directory) { presetDirectory = directory; }
    juce::File effectivePresetDirectory() const {
        return presetDirectory != juce::File{} ? presetDirectory : adi::PresetStore::defaultDirectory(getName());
    }
    EndpointInfo endpoint() const;
    std::vector<FoundEndpoint> destinations() const;
    LinkState connection() const noexcept { return link.load(); }
    double sampleRate() const noexcept { return rate.load(); }
    void setMeterVisible(bool v) noexcept { showMeter.store(v); }
    float peak() const noexcept { return sendPeak.load(); }
    float rms() const noexcept { return sendRms.load(); }
    std::atomic<unsigned> settingsVersion {};
    // One analysis worker per editor. Detach before disposing its ring on the worker.
    void attachLocal(SendRing*);
    static std::uint64_t nowMs();
private:
    void resetAudioState() noexcept;
    void publishScopeNotes(SendRing&,AudioStamp,double,std::span<const float>,std::span<const float>,
                           const juce::MidiBuffer&,unsigned) noexcept;
    std::atomic<unsigned> scopeMidiSubscription {};
    unsigned lastScopeSubscription {};
    std::uint64_t scopeNoteEpoch {};
    std::uint8_t scopeNotePlusOne {}, scopeNoteChannel {};
    void timerCallback() override;
    mutable std::mutex modelMutex;
    juce::ValueTree state;
    juce::String trackName;
    std::uint32_t trackColour {};
    std::vector<FoundEndpoint> peers;
    std::unique_ptr<SendTransport> sender;
    std::atomic<LinkState> link {LinkState::waiting};
    std::atomic<SendRing*> local {}, inUse {};
    std::atomic<double> rate {};
    std::atomic<bool> resetPending {};
    void monitorOutput(juce::AudioBuffer<float>&, double, std::optional<std::int64_t>) noexcept;
    std::atomic<bool> master {}, showMeter {};
    std::atomic<float> sendPeak {}, sendRms {};
    std::uint64_t epoch = 1;
    std::optional<std::int64_t> nextSample;
    bool wasPlaying {};
    juce::File presetDirectory;
};
}
