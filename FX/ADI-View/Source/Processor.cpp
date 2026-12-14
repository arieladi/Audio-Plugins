#include "Processor.h"
#include "Layout.h"
#include "WorkspaceLayout.h"
#include <chrono>
#include <cstring>
#include <thread>

namespace adi::view
{
namespace
{
std::uint64_t identifier()
{
    juce::Uuid uuid;
    std::uint64_t value {};
    std::memcpy(&value,uuid.getRawData(),sizeof(value));
    return value ? value : 1;
}
std::uint64_t clockNanos() noexcept
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
}
std::uint64_t Processor::nowMs() { return clockNanos()/1000000; }
Processor::Processor(bool send,const juce::File& startupLayout)
    : CheckedStateProcessor(BusesProperties().withInput("Input",juce::AudioChannelSet::stereo(),true)
                              .withOutput("Output",juce::AudioChannelSet::stereo(),true)),
      isSend(send), liveId(identifier()), hostFamily(currentHostFamily()), referenceMonitor(!send),
      state(send ? initialState(true,liveId) : startupDocument(liveId,startupLayout==juce::File{} ?
          layoutDirectory().getChildFile("Startup.adiview") : startupLayout))
{
    if (isSend)
    {
        sender=std::make_unique<SendTransport>(hostFamily,liveId);
        startTimer(175);
    }
}
Processor::~Processor() { stopTimer(); }
bool Processor::isBusesLayoutSupported(const BusesLayout& buses) const
{
    const auto in=buses.getMainInputChannelSet();
    return (in==juce::AudioChannelSet::stereo() || in==juce::AudioChannelSet::mono()) && in==buses.getMainOutputChannelSet();
}
void Processor::prepareToPlay(double hz,int)
{
    resetPending.store(false,std::memory_order_relaxed);
    if (!isSend) {
        fileAudition.reset();
        fileAudition.resetAudio();
        referenceMonitor.prepare(hz);
    }
    rate.store(hz);
    ++epoch;
    nextSample.reset();
    wasPlaying=false;
    scopeNotePlusOne=0;
    sendPeak.store(0.f,std::memory_order_relaxed);
    sendRms.store(0.f,std::memory_order_relaxed);
}
void Processor::releaseResources() { rate.store(0); }
void Processor::reset()
{
    resetPending.store(true,std::memory_order_release);
    sendPeak.store(0.f,std::memory_order_relaxed);
    sendRms.store(0.f,std::memory_order_relaxed);
}
void Processor::resetAudioState() noexcept
{
    if (!isSend) {
        fileAudition.resetAudio();
        referenceMonitor.resetAudio();
    }
    ++epoch;
    nextSample.reset();
    wasPlaying=false;
    scopeNotePlusOne=0;
    sendPeak.store(0.f,std::memory_order_relaxed);
    sendRms.store(0.f,std::memory_order_relaxed);
}
void Processor::attachLocal(SendRing* replacement)
{
    auto* old=local.exchange(replacement);
    if (old && old!=replacement)
        while (inUse.load()==old) std::this_thread::yield();
}
void Processor::monitorOutput(juce::AudioBuffer<float>& audio,double hz,std::optional<std::int64_t> songSample) noexcept
{
    const auto selection = referenceMonitor.selection();
    const bool offline = isNonRealtime();
    referenceMonitor.primeMeter(audio,offline,selection);
    fileAudition.process(audio,hz,offline || selection.localListen(),songSample);
    referenceMonitor.process(audio,offline,selection);
}
void Processor::publishScopeNotes(SendRing& tap,AudioStamp stamp,double hz,std::span<const float> left,
                                 std::span<const float> right,const juce::MidiBuffer& midi,unsigned subscription) noexcept
{
    if (lastScopeSubscription!=subscription || scopeNoteEpoch!=stamp.transportEpoch) {
        lastScopeSubscription=subscription; scopeNoteEpoch=stamp.transportEpoch; scopeNotePlusOne=0;
    }
    std::size_t first=0;
    const auto publishUntil=[&](std::size_t end) {
        if (end==first) return;
        auto piece=stamp;
        if (first) {
            if (piece.hasSongSample) piece.songSample+=static_cast<std::int64_t>(first);
            piece.monotonicNanos+=static_cast<std::uint64_t>(std::llround(double(first)*1.e9/hz));
        }
        piece.scopeNotePlusOne=scopeNotePlusOne;
        tap.publish(piece,left.subspan(first,end-first),right.empty()?right:right.subspan(first,end-first));
        first=end;
    };
    for (const auto event:midi) {
        if (event.numBytes!=3 || event.samplePosition<0 || static_cast<std::size_t>(event.samplePosition)>=left.size()) continue;
        const int status=event.data[0]&0xf0;
        const auto channel=static_cast<std::uint8_t>(event.data[0]&0x0f);
        const bool noteOn=status==0x90 && event.data[2]!=0;
        const bool silence=status==0xb0 && channel==scopeNoteChannel && scopeNotePlusOne!=0 &&
            (event.data[1]==120 || event.data[1]==123);
        if (!noteOn && !silence) continue;
        publishUntil(static_cast<std::size_t>(event.samplePosition));
        scopeNotePlusOne=noteOn ? static_cast<std::uint8_t>((event.data[1]&127)+1) : 0;
        scopeNoteChannel=channel;
        stamp.scopeNoteStarts=true;
    }
    publishUntil(left.size());
}
void Processor::processBlockBypassed(juce::AudioBuffer<float>& audio,juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    midi.clear();
    for (int ch=getTotalNumInputChannels(); ch<getTotalNumOutputChannels(); ++ch)
        audio.clear(ch,0,audio.getNumSamples());
    resetPending.store(false,std::memory_order_relaxed);
    resetAudioState();
}
void Processor::processBlock(juce::AudioBuffer<float>& audio,juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const juce::ScopeGuard consumeMidi([&]{midi.clear();});
    if (resetPending.exchange(false,std::memory_order_acq_rel))
        resetAudioState();
    if (audio.getNumSamples()==0 || audio.getNumChannels()==0) return;
    const auto count=static_cast<std::size_t>(audio.getNumSamples());
    std::span<const float> left(audio.getReadPointer(0),count);
    auto right=audio.getNumChannels()>1 ? std::span<const float>(audio.getReadPointer(1),count) : std::span<const float>{};
    if (isSend && showMeter.load(std::memory_order_relaxed))
    {
        float peakValue=0, rmsValue=0;
        for (int c=0;c<audio.getNumChannels();++c)
        {
            peakValue=std::max(peakValue,audio.getMagnitude(c,0,audio.getNumSamples()));
            rmsValue=std::max(rmsValue,audio.getRMSLevel(c,0,audio.getNumSamples()));
        }
        sendPeak.store(peakValue,std::memory_order_relaxed);
        sendRms.store(rmsValue,std::memory_order_relaxed);
    }
    auto* tap=local.load();
    if (isSend ? !sender->hasListener() : tap==nullptr && !fileAudition.needsTransport())
    {
        if (!isSend)
            monitorOutput(audio,rate.load(std::memory_order_relaxed),std::nullopt);
        return;
    }
    AudioStamp stamp;
    HostMusicalPosition musical;
    bool musicalAvailable=false;
    const bool captureClock=!isSend && wantsMusicalClock.load(std::memory_order_relaxed);
    stamp.monotonicNanos=clockNanos();
    if (auto* playhead=getPlayHead())
        if (auto pos=playhead->getPosition())
        {
            stamp.playing=pos->getIsPlaying();
            if (auto time=pos->getTimeInSamples()) { stamp.songSample=*time; stamp.hasSongSample=true; }
            if (auto bpm=pos->getBpm()) { stamp.tempo=*bpm; stamp.hasTempo=true; }
            if (auto bar=pos->getPpqPositionOfLastBarStart()) { stamp.barStartPpq=*bar; stamp.hasBarPosition=true; }
            if (captureClock && stamp.playing && stamp.hasSongSample && stamp.hasTempo && stamp.hasBarPosition) {
                const auto ppq=pos->getPpqPosition();
                const auto signature=pos->getTimeSignature();
                if (ppq && signature) {
                    musical={stamp.tempo,*ppq,stamp.barStartPpq,stamp.songSample,0,signature->numerator,signature->denominator,false};
                    if (const auto count=pos->getBarCount()) { musical.barCount=*count; musical.hasBarCount=true; }
                    musicalAvailable=true;
                }
            }
        }
    if (wasPlaying!=stamp.playing || (stamp.playing && stamp.hasSongSample && nextSample && stamp.songSample!=*nextSample)) ++epoch;
    wasPlaying=stamp.playing;
    nextSample=stamp.hasSongSample ? std::optional<std::int64_t>(stamp.songSample+audio.getNumSamples()) : std::nullopt;
    stamp.transportEpoch=epoch;
    const auto hz=rate.load(std::memory_order_relaxed);
    if (captureClock && stamp.playing) musicalClock.update(musicalAvailable ? &musical : nullptr,hz,epoch);
    if (isSend) sender->write(hz,stamp,left,right);
    else
    {
        inUse.store(tap);
        if (tap && local.load()==tap && tap->rate()==hz) {
            const auto subscription=scopeMidiSubscription.load(std::memory_order_relaxed);
            if (subscription&1u) publishScopeNotes(*tap,stamp,hz,left,right,midi,subscription);
            else tap->publish(stamp,left,right);
        }
        inUse.store(nullptr);
        monitorOutput(audio,hz,stamp.playing && stamp.hasSongSample ? std::optional(stamp.songSample) : std::nullopt);
    }
}
void Processor::timerCallback()
{
    auto metadata=endpoint();
    const auto now=nowMs();
    link.store(sender->refresh(metadata,now));
    if (showMeter.load())
    {
        auto current=sender->receivers(now);
        const std::lock_guard guard(modelMutex);
        peers=std::move(current);
    }
}
void Processor::updateTrackProperties(const TrackProperties& properties)
{
    const std::lock_guard guard(modelMutex);
    trackName=properties.name.value_or(juce::String{});
    trackColour=properties.colourARGB.value_or(0U);
}
EndpointInfo Processor::endpoint() const
{
    const std::lock_guard guard(modelMutex);
    EndpointInfo info;
    info.projectId=static_cast<std::uint64_t>(state["id"].toString().getHexValue64());
    info.targetId=static_cast<std::uint64_t>(state["target"].toString().getHexValue64());
    info.rate=rate.load();
    info.master=master.load();
    info.available=bool(state.getProperty("enabled",true));
    info.colour=state.hasProperty("colour") ? static_cast<std::uint32_t>(state["colour"].toString().getHexValue32()) :
        (trackColour ? trackColour : 0xff68d9bbU);
    auto name=state["name"].toString().trim();
    if (name.isEmpty()) name=trackName.isNotEmpty()?trackName:((isSend?"Send ":"View ")+state["id"].toString().getLastCharacters(4));
    name.copyToUTF8(info.name.data(),info.name.size());
    juce::StringArray selected;
    selected.addTokens(state["shown"].toString(),",","");
    for (int i=0;i<std::min(16,selected.size());++i)
        info.shownSends[static_cast<std::size_t>(i)]=static_cast<std::uint64_t>(selected[i].getHexValue64());
    return info;
}
std::vector<FoundEndpoint> Processor::destinations() const { const std::lock_guard guard(modelMutex); return peers; }
juce::ValueTree Processor::settings() const { const std::lock_guard guard(modelMutex); return state.createCopy(); }
void Processor::edit(const std::function<void(juce::ValueTree&)>& change)
{
    {
        const std::lock_guard guard(modelMutex);
        auto edited=state.createCopy();
        change(edited);
        if (!validDocument(edited,isSend) || edited.isEquivalentTo(state)) return;
        state=std::move(edited);
        settingsVersion.fetch_add(1,std::memory_order_release);
    }
    updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
}
void Processor::getStateInformation(juce::MemoryBlock& bytes)
{
    saveWaveDocument(settings(),bytes);
}
bool Processor::restoreState(const void* data,int size)
{
    auto read=readWaveDocument(data,size);
    if (!validDocument(read,isSend)) return false;
    const std::lock_guard guard(modelMutex);
    fileAudition.reset();
    referenceMonitor.clearSelection();
    state=std::move(read);
    presetSessionInvalidated.store(true,std::memory_order_release);
    settingsVersion.fetch_add(1,std::memory_order_release);
    return true;
}
}
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new adi::view::Processor(adi::view::constructingSend); }
