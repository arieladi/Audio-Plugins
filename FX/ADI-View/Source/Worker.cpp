#include "Worker.h"
#include "MidiScopeTimeline.h"
#include "DetectedScopeTimeline.h"
#include "CombinedScope.h"
#include "Layout.h"
#include <set>
#include <chrono>

namespace adi::view
{
namespace
{
struct ClassicLane
{
    Smexoscope capture;
    std::shared_ptr<const ClassicPicture> published;
    std::uint64_t nextPacket {}, epoch {};
    double rate {};
    ClassicRequest request;
    std::optional<std::uint64_t> liveSource;
    bool bind(std::optional<std::uint64_t> source,double hz)
    {
        // A stopped tap or disconnected Send cannot replace a held picture.
        // Rebind to the current source and rate as soon as the pane resumes.
        if ((!request.acceptsAudio() && rate>0.) || (source==liveSource && rate==hz)) return false;
        liveSource=source;
        rate=hz;
        nextPacket=0;
        static const auto blank=Smexoscope{}.getPeaks();
        capture.setPicture(blank,hz);
        if (hz>0.) capture.prepareToPlay(hz);
        published.reset();
        return true;
    }
    void apply(const ClassicRequest& requested)
    {
        if (request.band!=requested.band && rate>0. && requested.acceptsAudio()) {
            static const auto blank=Smexoscope{}.getPeaks();
            capture.setPicture(blank,rate);
            capture.prepareToPlay(rate);
            nextPacket=0;
        }
        request=requested;
        load(request.values);
    }
    void load(const ClassicValues& values)
    {
        published.reset();
        for (int i=0;i<Smexoscope::kNumParams;++i) capture.setParameter(i,values[static_cast<std::size_t>(i)]);
        // Freeze retains the visible trace and rearms acquisition for the next unfreeze.
        if (capture.getParameter(Smexoscope::kFreeze)>.5f) capture.process(nullptr,nullptr,0);
    }
    void beginPacket(double hz,const AudioStamp& stamp,std::uint64_t sequence)
    {
        if (rate!=hz || stamp.transportEpoch!=epoch || nextPacket!=sequence)
        {
            capture.prepareToPlay(hz);
            rate=hz;
            epoch=stamp.transportEpoch;
        }
        nextPacket=sequence+1;
        published.reset();
    }
    void feed(double hz,const AudioStamp& stamp,std::uint64_t sequence,AudioParts l,AudioParts r)
    {
        beginPacket(hz,stamp,sequence);
        if (!l.first.empty()) capture.process(l.first.data(),r.first.data(),static_cast<int>(l.first.size()));
        if (!l.second.empty()) capture.process(l.second.data(),r.second.data(),static_cast<int>(l.second.size()));
    }
    std::shared_ptr<const ClassicPicture> picture()
    {
        if (!published)
            published=std::make_shared<ClassicPicture>(ClassicPicture{
                capture.getParameter(Smexoscope::kSyncDraw)>.5f ? capture.getCopy() : capture.getPeaks(), rate});
        return published;
    }
};
// Panes with the same input and cutoffs share the filtered audio. Each
// original scope keeps its own trigger, capture and face.
class ClassicFilters {
    struct Feed {
        AnalysisBandFilter filter;
        std::vector<ClassicLane*> listeners;
        std::uint64_t nextPacket{},epoch{};
        std::optional<std::int64_t> nextPosition;
        double rate{};
    };
    using Key=std::pair<std::uint64_t,AnalysisBand>;
    std::map<Key,Feed> groups;
    std::array<float,512> scratchL,scratchR;
public:
    void subscribe(std::map<std::string,ClassicLane>& panes) {
        for (auto& [key,feed]:groups) feed.listeners.clear();
        for (auto& [name,pane]:panes)
            if (pane.liveSource && pane.request.band.enabled() && pane.request.acceptsAudio())
                groups[{*pane.liveSource,pane.request.band}].listeners.push_back(&pane);
        std::erase_if(groups,[](const auto& entry){return entry.second.listeners.empty();});
    }
    bool process(std::uint64_t source,double rate,const AudioStamp& stamp,std::uint64_t sequence,AudioParts l,AudioParts r) {
        if (groups.empty()) return false;
        bool any=false;
        for (auto it=groups.lower_bound({source,{}});it!=groups.end() && it->first.first==source;++it) {
            auto& feed=it->second;
            const auto pos=stamp.playing && stamp.hasSongSample ? std::optional<std::int64_t>(stamp.songSample) : std::nullopt;
            if (feed.rate!=rate) {feed.filter.setup(it->first.second,rate);feed.rate=rate;}
            if (feed.epoch!=stamp.transportEpoch || feed.nextPacket!=sequence || feed.nextPosition!=pos) feed.filter.reset();
            feed.epoch=stamp.transportEpoch;
            feed.nextPacket=sequence+1;
            const auto count=static_cast<std::int64_t>(l.first.size()+l.second.size());
            feed.nextPosition=pos && *pos<=std::numeric_limits<std::int64_t>::max()-count ? std::optional<std::int64_t>(*pos+count) : std::nullopt;
            for (auto* pane:feed.listeners) pane->beginPacket(rate,stamp,sequence);
            const auto render=[&](std::span<const float> left,std::span<const float> right) {
                if (right.empty()) right=left;
                for (std::size_t index=0;index<left.size();) {
                    const auto n=std::min(scratchL.size(),left.size()-index);
                    const auto outL=std::span(scratchL).first(n),outR=std::span(scratchR).first(n);
                    feed.filter.render(left.subspan(index,n),right.subspan(index,n),outL,outR);
                    for (auto* pane:feed.listeners) pane->capture.process(outL.data(),outR.data(),static_cast<int>(n));
                    index+=n;
                }
            };
            render(l.first,r.first);render(l.second,r.second);
            any=true;
        }
        return any;
    }
};
AudioParts sliceAudio(AudioParts audio,std::size_t offset,std::size_t count) {
    if (audio.first.empty() && audio.second.empty()) return {};
    if (offset>=audio.first.size()) return {audio.second.subspan(offset-audio.first.size(),count),{}};
    const auto head=audio.first.subspan(offset,std::min(count,audio.first.size()-offset));
    return {head,audio.second.first(count-head.size())};
}
struct Lane
{
    adiview::AnalysisEngine engine;
    ScopeWaveBookmarks waveBookmarks;
    double rate {};
    std::uint64_t nextPacket {}, epoch {};
    std::int64_t end {};
    bool dirty {};

    void process(std::span<const float> left,std::span<const float> right,std::int64_t first,
                 std::uint64_t group,const MusicalCycle* grid) {
        if (!grid) { engine.process(left,right,first,group); return; }
        std::array<float,512> pulses;
        while (!left.empty()) {
            const auto n=std::min(left.size(),pulses.size());
            const std::span<float> edge(pulses.data(),n);
            grid->edges(first,edge);
            engine.process(left.first(n),right.empty()?left.first(n):right.first(n),first,group,edge);
            first+=static_cast<std::int64_t>(n); left=left.subspan(n);
            if (!right.empty()) right=right.subspan(n);
        }
    }
    void feed(double hz,std::uint32_t demand,const AudioStamp& stamp,std::uint64_t sequence,
              AudioParts left,AudioParts right,const MusicalCycle* grid=nullptr)
    {
        if (rate!=hz)
        {
            if (!engine.prepare(hz)) return;
            rate=hz;
            nextPacket=0;
        }
        engine.setDemand(demand);
        if (nextPacket!=sequence || lastTransport!=stamp.transportEpoch)
        {
            ++epoch;
            end=0;
        }
        std::int64_t start=stamp.hasSongSample && stamp.playing ? stamp.songSample : end;
        lastTransport=stamp.transportEpoch;
        nextPacket=sequence+1;
        auto part=[&](std::span<const float> l,std::span<const float> r)
        {
            if (l.empty()) return;
            process(l,r.empty()?l:r,start,epoch,grid);
            start+=static_cast<std::int64_t>(l.size());
        };
        part(left.first,right.first);
        part(left.second,right.second);
        end=start;
        dirty=true;
    }
    void aligned(double hz,std::uint32_t mask,const TimedAudio& raw,std::int64_t start,std::int64_t finish,
                 std::int64_t trim,std::uint64_t groupEpoch,const TimedAudio* edgeSource=nullptr,
                 adiview::ScopeChannel edgeChannel=adiview::ScopeChannel::Left,const MusicalCycle* grid=nullptr)
    {
        if (rate!=hz) { if (!engine.prepare(hz)) return; rate=hz; }
        engine.setDemand(mask);
        while (start<finish)
        {
            const auto block=raw.read(start-trim,static_cast<std::size_t>(finish-start));
            if (block.left.empty()) break;
            auto count=block.left.size();
            if (edgeSource) {
                std::array<float,512> folded;
                const auto edgeBlock=edgeSource->read(start,std::min(count,folded.size()));
                const auto edge=adiview::scopeProjection(edgeBlock.left,edgeBlock.right,edgeChannel,false,folded);
                count=edge.size();
                if (!count) break;
                engine.process(block.left.first(count),block.right.first(count),start,groupEpoch,edge);
            } else process(block.left,block.right,start,groupEpoch,grid);
            start+=static_cast<std::int64_t>(count);
            dirty=true;
        }
        end=start;
    }
    std::uint64_t lastTransport {};
    std::optional<adiview::ScopeChannel> configuredChannel;
    double configuredSeconds=-1.;
    void configure(const ScopeAcquisition& request,adiview::ScopeChannel channel,double seconds=0.)
    {
        if ((channel!=configuredChannel || seconds!=configuredSeconds) && engine.setScope(request.settings(channel,seconds))) {
            configuredChannel=channel;
            configuredSeconds=seconds;
        }
    }
    void renderNote(double hz,const ScopeAcquisition& request,adiview::ScopeChannel channel,
                    std::int64_t first,std::uint64_t serial,const MusicalCycle& cycle,AudioParts left,AudioParts right) {
        if (rate!=hz) { if (!engine.prepare(hz)) return; rate=hz; }
        configure(request,channel,cycle.samples/hz);
        engine.setDemand(adiview::Scope);
        const auto* grid=request.grid ? &cycle : nullptr;
        process(left.first,right.first,first,serial,grid);
        if (!left.second.empty()) process(left.second,right.second,first+static_cast<std::int64_t>(left.first.size()),serial,grid);
        dirty=true;
    }
};
class ConfiguredSpectra {
    struct Entry {
        adiview::AnalysisEngine analysis;
        AnalysisBandFilter filter;
        double rate{};
        std::uint64_t epoch{};
        std::int64_t next{};
        bool dirty{};
    };
    std::map<SpectrumRequest,std::map<std::uint64_t,Entry>> groups;
    std::array<float,512> channelL{},channelR{};
public:
    bool empty() const noexcept { return groups.empty(); }
    void subscribe(const SpectrumRequests* requests) {
        if (!requests) { groups.clear(); return; }
        std::erase_if(groups,[&](const auto& row){ return !requests->contains(row.first); });
        for (const auto& request:*requests) groups.try_emplace(request);
    }
    void clearSources() { for (auto& [request,sources]:groups) sources.clear(); }
    void keepSources(const auto& active) {
        for (auto& [request,sources]:groups)
            std::erase_if(sources,[&](const auto& row){ return !active.contains(row.first); });
    }
    void process(std::uint64_t id,double rate,std::int64_t first,std::uint64_t epoch,
                 std::span<const float> left,std::span<const float> right) {
        if (left.empty()) return;
        if (right.empty()) right=left;
        if (right.size()!=left.size()) return;
        for (auto& [request,sources]:groups) {
            auto& lane=sources[id];
            if (lane.rate!=rate) {
                if (!lane.analysis.prepare(rate) || !lane.analysis.setSpectrum(request.settings)) continue;
                lane.analysis.setDemand(adiview::Spectrum | (request.extended ? adiview::ExtendedSpectrum : 0u));
                if (request.band.enabled()) lane.filter.setup(request.band,rate);
                lane.rate=rate;
            }
            if (request.band.enabled()) {
                if (lane.next!=first || lane.epoch!=epoch) lane.filter.reset();
                for (std::size_t offset=0;offset<left.size();) {
                    const auto count=std::min(left.size()-offset,channelL.size());
                    auto l=std::span(channelL).first(count),r=std::span(channelR).first(count);
                    lane.filter.render(left.subspan(offset,count),right.subspan(offset,count),l,r);
                    lane.analysis.process(l,r,first+static_cast<std::int64_t>(offset),epoch);
                    offset+=count;
                }
            } else lane.analysis.process(left,right,first,epoch);
            lane.next=first+static_cast<std::int64_t>(left.size());
            lane.epoch=epoch;
            lane.dirty=true;
        }
    }
    bool publish() {
        bool changed=false;
        for (auto& [request,sources]:groups) for (auto& [id,lane]:sources) {
            if (!lane.dirty) continue;
            lane.analysis.publish();
            lane.dirty=false;
            changed=true;
        }
        return changed;
    }
    void pictures(std::uint64_t source,auto&& append) const {
        for (const auto& [request,sources]:groups) {
            const auto lane=sources.find(source);
            if (lane!=sources.end()) append(request,lane->second.analysis.snapshot());
        }
    }
};
class ConfiguredSpectrograms {
    struct Entry {
        adiview::AnalysisEngine analysis;
        AnalysisBandFilter filter;
        double rate{};
        std::uint64_t epoch{};
        std::int64_t next{};
        bool dirty{};
    };
    std::map<SpectrogramRequest,Entry> groups;
    std::array<float,512> channelL{},channelR{};
public:
    bool empty() const noexcept { return groups.empty(); }
    void subscribe(const SpectrogramRequests* requests) {
        if (!requests) { groups.clear(); return; }
        std::erase_if(groups,[&](const auto& row){ return !requests->contains(row.first); });
        for (const auto& request:*requests) groups.try_emplace(request);
    }
    void clearSources() {
        for (auto& [request,lane]:groups) { lane.rate=0.; lane.dirty=false; }
    }
    void process(double rate,std::int64_t first,std::uint64_t epoch,
                 std::span<const float> left,std::span<const float> right) {
        if (left.empty()) return;
        if (right.empty()) right=left;
        if (right.size()!=left.size()) return;
        for (auto& [request,lane]:groups) {
            if (lane.rate!=rate) {
                if (!lane.analysis.prepare(rate) || !lane.analysis.setSpectrogram(request.settings)) continue;
                lane.analysis.setDemand(adiview::Spectrogram | (request.settings.highHz>adiview::spectrumDisplayUpperHz ? adiview::ExtendedSpectrum : 0u));
                if (request.band.enabled()) lane.filter.setup(request.band,rate);
                lane.rate=rate;
            }
            if (request.band.enabled()) {
                if (lane.next!=first || lane.epoch!=epoch) lane.filter.reset();
                for (std::size_t offset=0;offset<left.size();) {
                    const auto count=std::min(left.size()-offset,channelL.size());
                    auto l=std::span(channelL).first(count),r=std::span(channelR).first(count);
                    lane.filter.render(left.subspan(offset,count),right.subspan(offset,count),l,r);
                    lane.analysis.process(l,r,first+static_cast<std::int64_t>(offset),epoch);
                    offset+=count;
                }
            } else lane.analysis.process(left,right,first,epoch);
            lane.next=first+static_cast<std::int64_t>(left.size());
            lane.epoch=epoch;
            lane.dirty=true;
        }
    }
    bool publish() {
        bool changed=false;
        for (auto& [request,lane]:groups) {
            if (!lane.dirty) continue;
            lane.analysis.publish();
            lane.dirty=false;
            changed=true;
        }
        return changed;
    }
    void pictures(auto&& append) const {
        for (const auto& [request,lane]:groups)
            if (lane.rate>0.) append(request,lane.analysis.snapshot());
    }
};
}
Worker::Worker(Processor& p) : processor(p), thread([this]{run();}) {}
Worker::~Worker()
{
    { const std::lock_guard guard(sleepMutex); stopping=true; }
    cv.notify_one();
    thread.join();
}
void Worker::setDemand(std::uint32_t mask) { demand.store(mask,std::memory_order_relaxed); }
void Worker::run()
{
    using namespace std::chrono_literals;
    LayerTransport transport(processor.hostFamily,processor.liveId);
    LocalMapping storage;
    SendRing local;
    std::map<std::uint64_t,Lane> lanes;
    BandAnalysis filtered;
    std::shared_ptr<const BandRequests> previousBands;
    ConfiguredSpectra configuredSpectra;
    std::shared_ptr<const SpectrumRequests> previousSpectra;
    ConfiguredSpectrograms configuredSpectrograms;
    std::shared_ptr<const SpectrogramRequests> previousSpectrograms;
    std::map<std::string,ClassicLane> classicLanes;
    ClassicFilters classicFilters;
    std::map<ScopeAcquisition,std::map<std::uint64_t,Lane>> captures;
    std::shared_ptr<const ScopeRequests> previousScopes;
    MusicalClock clock;
    std::uint64_t clockRevision{};
    bool clockWanted=false;
    bool midiWanted=false;
    MidiScopeTimeline notes;
    std::map<std::optional<std::uint64_t>,DetectedScopeTimeline> detectors;
    DetectedScopeTimeline* ownDetector=nullptr;
    DetectedScopeTimeline* shownSumDetector=nullptr;
    const auto visitPitch=[&](const ScopeAcquisition& request,std::int64_t first,std::int64_t end,auto&& consume) {
        if (request.duration==ScopeDuration::midi) notes.visit(first,end,request.cycles,consume);
        else detectors.at(request.pitchSource).visit(request.duration,first,end,request.cycles,request.alignment,consume);
    };
    const auto tracked=[](ScopeDuration duration) { return duration==ScopeDuration::midi || detectsAudioPitch(duration); };
    std::int64_t midiEnd{};
    std::uint64_t midiPacket{}, midiEpoch{}, midiGeneration{};
    double cycleRate=0.;
    std::map<ScopeAcquisition,MusicalCycle> cycles;
    const auto cycleFor=[&](const ScopeAcquisition& request) -> const MusicalCycle* {
        const auto it=cycles.find(request); return it==cycles.end() ? nullptr : &it->second;
    };
    const auto resetCaptures=[&](bool preserveStoppedGrid=false) {
        for (auto& [request,bySource]:captures)
            if (!preserveStoppedGrid || !followsTempo(request.duration)) bySource.clear();
    };
    std::array<std::unique_ptr<adiview::AnalysisEngine>,2> combined;
    std::array<ScopeWaveBookmarks,2> combinedBookmarks;
    using WaveKey=std::pair<ScopeMix,std::uint64_t>;
    std::map<WaveKey,adiview::ScopeAudioHistory> waveAudio;
    std::vector<ScopeSource> scopeSources;
    std::array<std::uint64_t,16> orderedSends{};
    std::shared_ptr<const ClassicRequests> previous;
    EndpointInfo self;
    std::vector<FoundEndpoint> sources;
    std::uint64_t lastRefresh {}, groupEpoch {};
    std::map<std::uint64_t,TimedAudio> raw;
    std::map<std::uint64_t,std::int64_t> trim;
    std::map<std::uint64_t,adiview::ScopeChannel> scopeChannels;
    std::map<std::uint64_t,std::uint64_t> generations;
    std::optional<std::int64_t> cursor;
    std::optional<int> measured;
    std::uint64_t measuredSource {};
    unsigned completed=0;
    unsigned settingsVersion=~0u;
    for (;;)
    {
        const auto now=Processor::nowMs();
        const double hz=processor.sampleRate();
        const auto mask=demand.load(std::memory_order_relaxed);
        bool changed=false;
        for (std::size_t i=0;i<combined.size();++i)
            if (combined[i] && !(mask & (i ? differenceScopeDemand : sumScopeDemand)))
            { combined[i].reset(); changed=true; }
        const auto requestedBands=(mask & filteredAnalysisDemand) ? bands.load() : nullptr;
        if (requestedBands!=previousBands) {
            filtered.subscribe(requestedBands.get());
            previousBands=requestedBands;
            changed=true;
        }
        const auto requestedSpectra=(mask & configuredSpectrumDemand) ? spectra.load() : nullptr;
        if (requestedSpectra!=previousSpectra) {
            configuredSpectra.subscribe(requestedSpectra.get());
            previousSpectra=requestedSpectra;
            changed=true;
        }
        const auto requestedSpectrograms=(mask & configuredSpectrogramDemand) ? spectrograms.load() : nullptr;
        if (requestedSpectrograms!=previousSpectrograms) {
            configuredSpectrograms.subscribe(requestedSpectrograms.get());
            previousSpectrograms=requestedSpectrograms;
            changed=true;
        }
        const auto liveScopes=mask & configuredScopeDemand ? scopes.load() : nullptr;
        const bool requestChanged=liveScopes!=previousScopes;
        if (requestChanged) {
            std::erase_if(captures,[&](const auto& entry){ return !liveScopes || !liveScopes->contains(entry.first); });
            if (liveScopes) for (const auto& request:*liveScopes) captures.try_emplace(request);
            clockWanted=std::any_of(captures.begin(),captures.end(),[](const auto& row){return followsTempo(row.first.duration);});
            processor.wantsMusicalClock.store(clockWanted,std::memory_order_relaxed);
            const bool wantsNotes=std::any_of(captures.begin(),captures.end(),[](const auto& row){return row.first.duration==ScopeDuration::midi;});
            if (midiWanted!=wantsNotes) {
                midiWanted=wantsNotes;
                processor.requestScopeMidi(wantsNotes);
                notes.clear();
            }
            std::map<std::optional<std::uint64_t>,std::array<DetectedScopeTimeline::Subscription,2>> pitchSources;
            for (const auto& [request,bySource]:captures) {
                if (!detectsAudioPitch(request.duration)) continue;
                auto& subscription=pitchSources[request.pitchSource][request.duration==ScopeDuration::spectral ? 1 : 0];
                subscription.enabled=true;
                subscription.waveform |= request.grid && request.alignment==adiview::PitchAlignment::waveform;
            }
            std::erase_if(detectors,[&](const auto& entry) { return !pitchSources.contains(entry.first); });
            for (const auto& [source,modes]:pitchSources) detectors[source].subscribe(modes[0],modes[1]);
            const auto findDetector=[&](std::optional<std::uint64_t> source)->DetectedScopeTimeline* {
                const auto it=detectors.find(source);
                return it==detectors.end() ? nullptr : &it->second;
            };
            ownDetector=findDetector(0);
            shownSumDetector=findDetector(std::nullopt);
            previousScopes=liveScopes;
            changed=true;
        }
        const bool clockChanged=clockWanted && processor.musicalClock.readIfChanged(clockRevision,clock);
        if (clockChanged || requestChanged || hz!=cycleRate) {
            cycleRate=hz;
            cycles.clear();
            for (auto& [request,bySource]:captures) if (request.duration!=ScopeDuration::fixed) {
                if (clockChanged && followsTempo(request.duration)) bySource.clear();
                if (const auto period=request.period(clock,hz)) cycles.emplace(request,*period);
            }
            changed=true;
        }
        const auto requests=classic.load();
        bool classicSubscriptionsChanged=requests!=previous;
        if (classicSubscriptionsChanged)
        {
            std::erase_if(classicLanes,[&](const auto& entry){return !requests || !requests->contains(entry.first);});
            if (requests) for (const auto& [key,request]:*requests) {
                auto [it,added]=classicLanes.try_emplace(key);
                if (added || it->second.request!=request) it->second.apply(request);
            }
            previous=requests;
            changed=true;
        }
        const auto wantedRate = mask ? hz : 0.0;
        std::array<bool,3> wantsWave{(mask&adiview::Scope)!=0,(mask&sumScopeDemand)!=0,(mask&differenceScopeDemand)!=0};
        const int ordinaryRetention=scopeWaveRetention(hz,.05,false);
        std::array<int,3> retention{ordinaryRetention,ordinaryRetention,ordinaryRetention};
        for (const auto& row:captures) {
            const auto& request=row.first;
            const auto* cycle=cycleFor(request);
            if (request.duration!=ScopeDuration::fixed && !tracked(request.duration) && !cycle) continue;
            double seconds=cycle && hz>0. ? cycle->samples/hz : request.windowMs*.001;
            if (tracked(request.duration)) {
                double pitch=0.;
                if (request.duration==ScopeDuration::midi) {
                    const int note=notes.latestNote();
                    if (note>=0) pitch=juce::MidiMessage::getMidiNoteInHertz(note);
                } else pitch=detectors.at(request.pitchSource).hertz(request.duration);
                // No trace can be exported until pitch locks. Short polls then
                // adapt the sample budget to the actual number of visible cycles.
                if (pitch<=0.) continue;
                seconds=request.cycles/pitch;
            }
            const auto index=static_cast<std::size_t>(request.mix);
            wantsWave[index]=true;
            const bool everyPrefix=seconds*hz>=adiview::ScopeAudioWindow::maximumFrames &&
                !row.second.empty() && std::all_of(row.second.begin(),row.second.end(),
                    [](const auto& lane){return lane.second.waveBookmarks.hasPendingPrefix();});
            retention[index]=std::max(retention[index],scopeWaveRetention(hz,seconds,everyPrefix));
        }
        std::erase_if(waveAudio,[&](const auto& item) {return !wantsWave[static_cast<std::size_t>(item.first.first)];});
        const auto remember=[&](WaveKey key,auto first,auto epoch,auto left,auto right) {
            const auto frames=retention[static_cast<std::size_t>(key.first)];
            auto& history=waveAudio.try_emplace(key,frames).first->second;
            history.setLimit(frames);
            history.append(first,epoch,left,right);
        };
        if (local.rate()!=wantedRate)
        {
            processor.attachLocal(nullptr);
            local={};
            storage={};
            filtered.clearSources();
            configuredSpectra.clearSources();
            configuredSpectrograms.clearSources();
            lanes.clear(); raw.clear(); waveAudio.clear(); combinedBookmarks={}; cursor.reset(); combined={}; resetCaptures();
            notes.clear();
            for (auto& entry:detectors) entry.second.clear();
            const auto bytes=SendRing::bytesFor(hz);
            if (bytes && mask)
            {
                storage=LocalMapping::create("local-"+std::to_string(processor.liveId),bytes,MappingScope::module);
                if (SendRing::initialise(storage.memory(),hz))
                {
                    local=SendRing(storage.memory());
                    local.listen(true);
                    processor.attachLocal(&local);
                }
            }
            changed=true;
        }
        const bool refreshed=now-lastRefresh>=150 || changed || settingsVersion!=processor.settingsVersion.load();
        if (refreshed)
        {
            self=processor.endpoint();
            self.available=hz>0 && mask;
            auto current=transport.refresh(self,now);
            auto same=[](const FoundEndpoint& a,const FoundEndpoint& b)
            {
                return a.liveId==b.liveId && a.info.colour==b.info.colour && a.info.name==b.info.name
                    && a.info.rate==b.info.rate && a.info.available==b.info.available
                    && a.info.connectedReceiver==b.info.connectedReceiver;
            };
            changed|=!std::equal(current.begin(),current.end(),sources.begin(),sources.end(),same);
            sources=std::move(current);
            for (auto it=lanes.begin();it!=lanes.end();)
            {
                if (it->first==0) { ++it; continue; }
                auto found=std::find_if(sources.begin(),sources.end(),[&](const auto& s){return s.liveId==it->first;});
                const bool keep=found!=sources.end() && found->info.available && found->info.rate==hz
                    && found->info.connectedReceiver==processor.liveId && std::find(self.shownSends.begin(),self.shownSends.end(),found->info.projectId)!=self.shownSends.end();
                if (keep) ++it;
                else { it=lanes.erase(it); changed=true; }
            }
            lastRefresh=now;
        }
        const auto selectionChanged=settingsVersion!=processor.settingsVersion.load();
        if (selectionChanged || changed)
        {
            settingsVersion=processor.settingsVersion.load();
            auto state=processor.settings();
            std::map<std::uint64_t,std::int64_t> live;
            for (const auto& peer:sources)
            {
                auto& target=self.shownSends;
                if (!peer.info.available || peer.info.connectedReceiver!=processor.liveId || peer.info.rate!=hz ||
                    std::find(target.begin(),target.end(),peer.info.projectId)==target.end()) continue;
                const juce::Identifier key("delay"+juce::String::toHexString(static_cast<juce::int64>(peer.info.projectId)));
                const double ms=static_cast<double>(state.getProperty(key,0.));
                live[peer.liveId]=static_cast<std::int64_t>(std::llround((std::isfinite(ms)?std::clamp(ms,-100.,100.):0)*hz/1000.));
            }
            std::array<std::uint64_t,16> order{};
            std::map<std::uint64_t,adiview::ScopeChannel> channels{{0,readScopeChannel(state,0)}};
            for (const auto& peer:sources) if (live.contains(peer.liveId)) {
                const auto index=std::find(self.shownSends.begin(),self.shownSends.end(),peer.info.projectId)-self.shownSends.begin();
                if (static_cast<std::size_t>(index)<order.size()) order[static_cast<std::size_t>(index)]=peer.liveId;
                channels.emplace(peer.liveId,readScopeChannel(state,peer.info.projectId));
            }
            if (channels!=scopeChannels) { scopeChannels=std::move(channels); combined={}; resetCaptures(); changed=true; }
            if (order!=orderedSends) { orderedSends=order; combined={}; resetCaptures(); changed=true; }
            for (auto& [key,lane]:classicLanes) {
                std::optional<std::uint64_t> source;
                if (lane.request.source==0) source=0;
                else {
                    const auto index=std::find(self.shownSends.begin(),self.shownSends.end(),lane.request.source)-self.shownSends.begin();
                    if (static_cast<std::size_t>(index)<order.size() && order[static_cast<std::size_t>(index)])
                        source=order[static_cast<std::size_t>(index)];
                }
                if (lane.bind(source,hz)) {changed=true;classicSubscriptionsChanged=true;}
            }
            for (auto& [project,detector]:detectors) {
                if (!project) continue;
                std::optional<std::uint64_t> selected;
                if (project==0) selected=0;
                else {
                    const auto it=std::find(self.shownSends.begin(),self.shownSends.end(),*project);
                    const auto index=static_cast<std::size_t>(it-self.shownSends.begin());
                    if (index<order.size() && order[index]) selected=order[index];
                }
                if (selected!=detector.live) { detector.clear(); detector.live=selected; changed=true; }
            }
            if (live!=trim)
            {
                ++groupEpoch; cursor.reset(); generations.clear();
                waveAudio.clear();combinedBookmarks={};
                if (live.empty() || trim.empty()) { raw.clear(); lanes.clear(); notes.clear(); }
                else std::erase_if(raw,[&](const auto& entry){return entry.first && !live.contains(entry.first);});
                filtered.clearSources();
                configuredSpectra.clearSources();
                configuredSpectrograms.clearSources();
                trim=std::move(live); combined={}; resetCaptures(); changed=true;
            }
        }
        if (classicSubscriptionsChanged) classicFilters.subscribe(classicLanes);
        if (hz>0 && mask)
        {
            const bool ownSum=shownSumDetector && trim.empty()
                && std::none_of(self.shownSends.begin(),self.shownSends.end(),[](auto id){return id!=0;});
            const auto pending=local.queuedPackets();
            for (std::uint64_t i=0;i<pending;++i)
                if (!local.read([&](const auto& stamp,auto seq,auto l,auto r)
                {
                    std::int64_t midiStart=0;
                    const auto appendNote=[&](std::int64_t start,std::int64_t earliest,std::uint64_t generation) {
                        const auto before=notes.latestNote();
                        notes.append(start,earliest,generation,static_cast<int>(stamp.scopeNotePlusOne)-1,stamp.scopeNoteStarts,hz,440.);
                        changed|=before!=notes.latestNote();
                    };
                    if (!trim.empty()) {
                        auto& master=raw[0];
                        master.append(hz,stamp,seq,l,r);
                        if (midiWanted) {
                            const auto start=master.end-static_cast<std::int64_t>(l.first.size()+l.second.size());
                            appendNote(start,master.begin,master.generation);
                        }
                    }
                    else {
                        if (mask & 0xffffu) {
                            auto& lane=lanes[0];
                            if (mask & adiview::Scope) lane.engine.setScopeChannel(scopeChannels.at(0));
                            lane.feed(hz,mask,stamp,seq,l,r);
                        }
                        if (midiWanted || ownDetector || shownSumDetector || wantsWave[0] || !filtered.empty() || !configuredSpectra.empty() || !configuredSpectrograms.empty()) {
                            if (seq!=midiPacket || stamp.transportEpoch!=midiEpoch) { midiEnd=0; ++midiGeneration; }
                            midiPacket=seq+1; midiEpoch=stamp.transportEpoch;
                            midiStart=stamp.playing && stamp.hasSongSample ? stamp.songSample : midiEnd;
                            midiEnd=midiStart+static_cast<std::int64_t>(l.first.size()+l.second.size());
                            if (!filtered.empty()) {
                                filtered.process(0,hz,midiStart,midiGeneration,l.first,r.first);
                                if (!l.second.empty()) filtered.process(0,hz,midiStart+static_cast<std::int64_t>(l.first.size()),midiGeneration,l.second,r.second);
                            }
                            if (!configuredSpectra.empty()) {
                                configuredSpectra.process(0,hz,midiStart,midiGeneration,l.first,r.first);
                                if (!l.second.empty()) configuredSpectra.process(0,hz,midiStart+static_cast<std::int64_t>(l.first.size()),midiGeneration,l.second,r.second);
                            }
                            if (!configuredSpectrograms.empty()) {
                                configuredSpectrograms.process(hz,midiStart,midiGeneration,l.first,r.first);
                                if (!l.second.empty()) configuredSpectrograms.process(hz,midiStart+static_cast<std::int64_t>(l.first.size()),midiGeneration,l.second,r.second);
                            }
                            if (wantsWave[0]) {
                                remember({ScopeMix::layers,0},midiStart,midiGeneration,l.first,r.first);
                                if (!l.second.empty()) remember({ScopeMix::layers,0},midiStart+static_cast<std::int64_t>(l.first.size()),midiGeneration,l.second,r.second);
                            }
                            if (midiWanted) appendNote(midiStart,midiStart,midiGeneration);
                            const auto feedLocal=[&](DetectedScopeTimeline& detector) {
                                const auto before=detector.frequencies();
                                detector.feed(l,r,scopeChannels.at(0),midiStart,midiStart,midiGeneration,hz);
                                changed |= detector.frequencies()!=before;
                            };
                            if (ownDetector) feedLocal(*ownDetector);
                            if (ownSum) feedLocal(*shownSumDetector);
                            else if (shownSumDetector) shownSumDetector->clear();
                        }
                    }
                    if (trim.empty()) for (auto& [request,bySource]:captures) {
                        if (request.mix!=ScopeMix::layers) continue;
                        if (tracked(request.duration)) {
                            visitPitch(request,midiStart,midiEnd,[&](auto from,auto to,const auto& cycle,auto serial) {
                                const auto offset=static_cast<std::size_t>(from-midiStart);
                                const auto count=static_cast<std::size_t>(to-from);
                                bySource[0].renderNote(hz,request,scopeChannels.at(0),from,serial,cycle,
                                    sliceAudio(l,offset,count),sliceAudio(r,offset,count));
                            });
                            continue;
                        }
                        const auto* period=cycleFor(request);
                        if (request.duration==ScopeDuration::frequency && !period) continue;
                        if (followsTempo(request.duration) && (!period || !stamp.playing || !stamp.hasSongSample ||
                            stamp.transportEpoch!=clock.transport || stamp.songSample<clock.anchor.sample || hz!=clock.rate)) continue;
                        auto& lane=bySource[0];
                        lane.configure(request,scopeChannels.at(0),period ? period->samples/hz : 0.);
                        lane.feed(hz,adiview::Scope,stamp,seq,l,r,request.grid ? period : nullptr);
                    }
                    for (auto& [key,lane]:classicLanes)
                        if (lane.liveSource==0 && !lane.request.band.enabled() && lane.request.acceptsAudio()) {
                            lane.feed(hz,stamp,seq,l,r); changed=true;
                        }
                    if (!classicLanes.empty()) changed|=classicFilters.process(0,hz,stamp,seq,l,r);
                })) break;
            transport.read([&](auto id,const auto& stamp,auto seq,auto l,auto r)
            {
                if (trim.contains(id)) raw[id].append(hz,stamp,seq,l,r);
                for(auto& [key,lane]:classicLanes)
                    if (lane.liveSource==id && !lane.request.band.enabled() && lane.request.acceptsAudio()) {
                        lane.feed(hz,stamp,seq,l,r); changed=true;
                    }
                if (!classicLanes.empty()) changed|=classicFilters.process(id,hz,stamp,seq,l,r);
            });
            // Compare every active lane at the same song sample. A newly opened
            // Send joins when its first packet arrives; it cannot stall the main.
            if (!trim.empty() && raw.contains(0))
            {
                const auto& master=raw.at(0);
                std::map<std::uint64_t,std::uint64_t> active{{0,master.generation}};
                auto begin=master.begin,end=master.end;
                for (const auto& [id,delay]:trim)
                {
                    const auto found=raw.find(id);
                    if (found==raw.end()) continue;
                    const auto& lane=found->second;
                    if (lane.songTime!=master.songTime || lane.rate!=hz || lane.end+delay<=master.begin ||
                        lane.begin+delay>=master.end || lane.end+delay<master.end-static_cast<std::int64_t>(hz*.25)) continue;
                    active[id]=lane.generation;
                    begin=std::max(begin,lane.begin+delay);
                    end=std::min(end,lane.end+delay);
                }
                if (generations!=active)
                {
                    ++groupEpoch; cursor.reset(); generations=active; combined={}; resetCaptures(!master.songTime); changed=true;
                    filtered.keepSources(active);
                    configuredSpectra.keepSources(active);
                    std::erase_if(lanes,[&](const auto& entry){return !active.contains(entry.first);});
                    std::erase_if(waveAudio,[&](const auto& row){return row.first.first!=ScopeMix::layers || !active.contains(row.first.second);});
                    combinedBookmarks={};
                }
                if (!cursor || *cursor<begin || *cursor>master.end) { ++groupEpoch; cursor=begin; }
                if (end>*cursor)
                {
                    // Acquire a selected source once, before rendering every viewport aligned to it.
                    for (auto& [project,detector]:detectors) {
                        if (!project) continue;
                        if (!detector.live || !active.contains(*detector.live)) { detector.clear(); continue; }
                        const auto id=*detector.live;
                        const auto delay=id?trim.at(id):0;
                        auto from=*cursor;
                        const auto before=detector.frequencies();
                        while (from<end) {
                            const auto samples=raw.at(id).read(from-delay,static_cast<std::size_t>(end-from));
                            if (samples.left.empty()) break;
                            detector.feed({samples.left,{}},{samples.right,{}},scopeChannels.at(id),from,begin,groupEpoch,hz);
                            from+=static_cast<std::int64_t>(samples.left.size());
                        }
                        changed |= before!=detector.frequencies();
                    }
                    const auto needsMix=[&](ScopeMix mix) {
                        return std::any_of(captures.begin(),captures.end(),[&](const auto& row){ return row.first.mix==mix; });
                    };
                    const auto sumDetector=detectors.find(std::nullopt);
                    const bool sum=(mask & sumScopeDemand) || needsMix(ScopeMix::sum) || sumDetector!=detectors.end();
                    const bool difference=(mask & differenceScopeDemand) || needsMix(ScopeMix::difference);
                    const auto selected=(sum || difference) ? std::count_if(self.shownSends.begin(),self.shownSends.end(),
                        [](auto id){return id!=0;}) : 0;
                    const bool allSelected=selected>0 && static_cast<size_t>(selected)+1==active.size();
                    const bool canSum=sum && allSelected;
                    if (sumDetector!=detectors.end() && !canSum) sumDetector->second.clear();
                    const bool canDifference=difference && orderedSends[0] && active.contains(orderedSends[0]);
                    if (canSum || canDifference)
                    {
                        scopeSources.clear();
                        for (const auto id:orderedSends) if (id && active.contains(id)) {
                            scopeSources.push_back({&raw.at(id),trim.at(id),scopeChannels.at(id)});
                            if (!canSum) break;
                        }
                        for (std::size_t i=0;i<combined.size();++i)
                        {
                            if (!(i ? canDifference && (mask & differenceScopeDemand) : canSum && (mask & sumScopeDemand))) { combined[i].reset(); continue; }
                            if (combined[i]) continue;
                            auto engine=std::make_unique<adiview::AnalysisEngine>();
                            if (engine->prepare(hz)) { engine->setDemand(adiview::Scope); combined[i]=std::move(engine); }
                        }
                        for (auto& [request,bySource]:captures)
                            if ((master.songTime || !followsTempo(request.duration)) &&
                                ((request.mix==ScopeMix::sum && !canSum) || (request.mix==ScopeMix::difference && !canDifference))) bySource.clear();
                        combineStereoScopes(master,scopeChannels.at(0),scopeSources,*cursor,end,canSum,canDifference,
                            [&](auto first,auto plus,auto plusRight,auto minus,auto minusRight)
                            {
                                if (canSum && wantsWave[1]) remember({ScopeMix::sum,0},first,groupEpoch,plus,plusRight);
                                if (canDifference && wantsWave[2]) remember({ScopeMix::difference,0},first,groupEpoch,minus,minusRight);
                                if (sumDetector!=detectors.end() && canSum) {
                                    const auto channel=plusRight.empty()?adiview::ScopeChannel::Left:adiview::ScopeChannel::Stereo;
                                    sumDetector->second.feed({plus,{}},{plusRight,{}},channel,first,begin,groupEpoch,hz);
                                }
                                if (combined[0]) {
                                    combined[0]->setScopeChannel(plusRight.empty()?adiview::ScopeChannel::Left:adiview::ScopeChannel::Stereo);
                                    combined[0]->process(plus,plusRight,first,groupEpoch);
                                }
                                if (combined[1]) {
                                    combined[1]->setScopeChannel(minusRight.empty()?adiview::ScopeChannel::Left:adiview::ScopeChannel::Stereo);
                                    combined[1]->process(minus,minusRight,first,groupEpoch);
                                }
                                for (auto& [request,bySource]:captures) {
                                    if (request.mix==ScopeMix::layers) continue;
                                    const bool plusRequested=request.mix==ScopeMix::sum;
                                    if (plusRequested ? !canSum : !canDifference) continue;
                                    auto left=plusRequested ? plus : minus;
                                    auto right=plusRequested ? plusRight : minusRight;
                                    if (tracked(request.duration)) {
                                        visitPitch(request,first,first+static_cast<std::int64_t>(left.size()),
                                            [&](auto from,auto to,const auto& cycle,auto serial) {
                                                const auto offset=static_cast<std::size_t>(from-first), count=static_cast<std::size_t>(to-from);
                                                bySource[0].renderNote(hz,request,right.empty()?adiview::ScopeChannel::Left:adiview::ScopeChannel::Stereo,
                                                    from,serial,cycle,{left.subspan(offset,count),{}},{right.empty()?right:right.subspan(offset,count),{}});
                                            });
                                        continue;
                                    }
                                    const auto* period=cycleFor(request);
                                    auto captureStart=first;
                                    if (request.duration==ScopeDuration::frequency && !period) continue;
                                    if (followsTempo(request.duration)) {
                                        if (!period || !master.songTime || master.transportEpoch()!=clock.transport || hz!=clock.rate) continue;
                                        if (first<clock.anchor.sample) {
                                            const auto skip=static_cast<std::size_t>(clock.anchor.sample-first);
                                            if (skip>=left.size()) continue;
                                            left=left.subspan(skip); if (!right.empty()) right=right.subspan(skip);
                                            captureStart=clock.anchor.sample;
                                        }
                                    }
                                    auto& lane=bySource[0];
                                    if (lane.rate!=hz) { if (!lane.engine.prepare(hz)) continue; lane.rate=hz; }
                                    lane.configure(request,right.empty()?adiview::ScopeChannel::Left:adiview::ScopeChannel::Stereo,period ? period->samples/hz : 0.);
                                    lane.engine.setDemand(adiview::Scope);
                                    lane.process(left,right,captureStart,groupEpoch,request.grid ? period : nullptr);
                                    lane.dirty=true;
                                }
                            });
                        for (auto& lane:combined)
                            if (lane) lane->publish();
                        changed=true;
                    }
                    else
                    {
                        if (combined[0] || combined[1]) { combined={}; changed=true; }
                        for (auto& [request,bySource]:captures)
                            if (request.mix!=ScopeMix::layers && !bySource.empty() &&
                                (master.songTime || !followsTempo(request.duration))) { bySource.clear(); changed=true; }
                    }
                    for (const auto& entry:active)
                    {
                        const auto id=entry.first;
                        if (wantsWave[0] || !filtered.empty() || !configuredSpectra.empty() || (!id && !configuredSpectrograms.empty())) {
                            auto from=*cursor;
                            const auto delay=id?trim.at(id):0;
                            while (from<end) {
                                const auto audio=raw.at(id).read(from-delay,static_cast<std::size_t>(end-from));
                                if (audio.left.empty()) break;
                                if (wantsWave[0]) remember({ScopeMix::layers,id},from,groupEpoch,audio.left,audio.right);
                                if (!filtered.empty()) filtered.process(id,hz,from,groupEpoch,audio.left,audio.right);
                                if (!configuredSpectra.empty()) configuredSpectra.process(id,hz,from,groupEpoch,audio.left,audio.right);
                                if (!id && !configuredSpectrograms.empty()) configuredSpectrograms.process(hz,from,groupEpoch,audio.left,audio.right);
                                from+=static_cast<std::int64_t>(audio.left.size());
                            }
                        }
                        const auto laneMask=(id ? mask & ~adiview::Spectrogram : mask) & 0xffffu;
                        if (laneMask) {
                            auto& lane=lanes[id];
                            if (laneMask & adiview::Scope) lane.engine.setScopeChannel(scopeChannels.at(id));
                            lane.aligned(hz,laneMask,raw.at(id),*cursor,end,id?trim.at(id):0,groupEpoch);
                        }
                        for (auto& [request,bySource]:captures) {
                            if (request.mix!=ScopeMix::layers) continue;
                            if (tracked(request.duration)) {
                                visitPitch(request,*cursor,end,[&](auto from,auto to,const auto& cycle,auto serial) {
                                    auto& lane=bySource[id];
                                    lane.configure(request,scopeChannels.at(id),cycle.samples/hz);
                                    const auto* edge=id && !request.grid && request.edge!=adiview::ScopeTrigger::Free ? &master : nullptr;
                                    lane.aligned(hz,adiview::Scope,raw.at(id),from,to,id?trim.at(id):0,serial,
                                                 edge,scopeChannels.at(0),request.grid ? &cycle : nullptr);
                                });
                                continue;
                            }
                            const auto* period=cycleFor(request);
                            auto first=*cursor;
                            if (request.duration==ScopeDuration::frequency && !period) continue;
                            if (followsTempo(request.duration)) {
                                if (!period || !master.songTime || master.transportEpoch()!=clock.transport || hz!=clock.rate) continue;
                                first=std::max(first,clock.anchor.sample);
                                if (first>=end) continue;
                            }
                            auto& lane=bySource[id];
                            lane.configure(request,scopeChannels.at(id),period ? period->samples/hz : 0.);
                            const auto* edge=id && !request.grid && request.edge!=adiview::ScopeTrigger::Free ? &master : nullptr;
                            lane.aligned(hz,adiview::Scope,raw.at(id),first,end,id?trim.at(id):0,groupEpoch,edge,scopeChannels.at(0),request.grid ? period : nullptr);
                        }
                    }
                    cursor=end;
                }
            }
        }
        for (auto& [request,bySource]:captures) for (auto& [id,lane]:bySource)
            if (lane.dirty) { lane.engine.publish(); lane.dirty=false; changed=true; }
        if (!filtered.empty()) changed|=filtered.publish();
        if (!configuredSpectra.empty()) changed|=configuredSpectra.publish();
        if (!configuredSpectrograms.empty()) changed|=configuredSpectrograms.publish();
        const auto pendingRequest=alignmentRequest.load();
        if (completed!=pendingRequest)
        {
            completed=pendingRequest; measuredSource=alignmentSource.load(); measured.reset();
            if (raw.contains(0) && raw.contains(measuredSource))
                measured=measureDisplayDelay(raw.at(0),raw.at(measuredSource));
            changed=true;
        }
        for (auto& [id,lane]:lanes)
            if (lane.dirty) { lane.engine.publish(); lane.dirty=false; changed=true; }
        if (changed || !displayed.load())
        {
            auto frame=std::make_shared<DisplayFrame>();
            frame->sources=sources;
            frame->hasMusicalClock=clockWanted && clock.valid() && hz==clock.rate;
            frame->scopeMidiNote=midiWanted ? notes.latestNote() : -1;
            for (const auto& [project,detector]:detectors) {
                const auto hzByMode=detector.frequencies();
                if (hzByMode[0]) frame->detectedPitchHz.emplace(project,*hzByMode[0]);
                if (hzByMode[1]) frame->spectralPitchHz.emplace(project,*hzByMode[1]);
            }
            if (combined[0]) frame->sumScope=combined[0]->snapshot();
            if (combined[1]) frame->differenceScope=combined[1]->snapshot();
            const auto capturedWave=[&](WaveKey key,auto& bookmarks,const auto& picture) {
                const auto stored=waveAudio.find(key);
                if (stored==waveAudio.end() || !picture) return ScopeWaveLayer{};
                const auto channel=key.first==ScopeMix::layers ? scopeChannels.at(key.second) :
                                   picture->scopeRight.empty() ? adiview::ScopeChannel::Left : adiview::ScopeChannel::Stereo;
                return bookmarks.read(stored->second,*picture,channel);
            };
            frame->combinedWave[0]=capturedWave({ScopeMix::sum,0},combinedBookmarks[0],frame->sumScope);
            frame->combinedWave[1]=capturedWave({ScopeMix::difference,0},combinedBookmarks[1],frame->differenceScope);
            frame->alignmentRequest=completed; frame->alignedSource=measuredSource; frame->measuredDelay=measured;
            for (auto& [key,capture]:classicLanes) frame->classic.emplace(key,capture.picture());
            const auto addLayer=[&](std::uint64_t id,const EndpointInfo& info)
            {
                if (!filtered.empty()) filtered.pictures(id,[&](const auto& band,auto picture) {
                    frame->bandPictures[band].push_back({id,info.colour,info.name.data(),std::move(picture),{}});
                });
                if (!configuredSpectra.empty()) configuredSpectra.pictures(id,[&](const auto& req,auto picture) {
                    frame->spectrumCaptures[req].push_back({id,info.colour,info.name.data(),std::move(picture),{}});
                });
                if (!id && !configuredSpectrograms.empty()) configuredSpectrograms.pictures([&](const auto& req,auto picture) {
                    frame->spectrogramCaptures[req].push_back({0,info.colour,info.name.data(),std::move(picture),{}});
                });
                if (const auto lane=lanes.find(id);lane!=lanes.end()) {
                    auto picture=lane->second.engine.snapshot();
                    frame->layers.push_back({id,info.colour,info.name.data(),picture,
                        capturedWave({ScopeMix::layers,id},lane->second.waveBookmarks,picture)});
                }
            };
            addLayer(0,self);
            for (const auto id:orderedSends) if (id) {
                const auto peer=std::find_if(sources.begin(),sources.end(),[&](const auto& source){return id==source.liveId;});
                if (peer!=sources.end()) addLayer(id,peer->info);
            }
            for (auto& [request,bySource]:captures) {
                auto& layers=frame->scopeCaptures[request];
                if (detectsAudioPitch(request.duration) && detectors.at(request.pitchSource).hertz(request.duration)<=0.) continue;
                const auto append=[&](std::uint64_t id,const EndpointInfo& info) {
                    const auto lane=bySource.find(id);
                    if (lane!=bySource.end()) {
                        auto picture=lane->second.engine.snapshot();
                        layers.push_back({id,info.colour,info.name.data(),picture,
                            capturedWave({request.mix,id},lane->second.waveBookmarks,picture)});
                    }
                };
                append(0,self);
                if (request.mix!=ScopeMix::layers) {
                    if (!layers.empty()) layers.front().name=request.mix==ScopeMix::sum ? "Sum" : "Difference";
                    continue;
                }
                for (const auto id:orderedSends) if (id && bySource.contains(id)) {
                    const auto peer=std::find_if(sources.begin(),sources.end(),[&](const auto& source){return source.liveId==id;});
                    if (peer!=sources.end()) append(id,peer->info);
                }
            }
            displayed.store(std::move(frame));
        }
        std::unique_lock lock(sleepMutex);
        if (cv.wait_for(lock,33ms,[this]{return stopping;})) break;
    }
    processor.wantsMusicalClock.store(false,std::memory_order_relaxed);
    processor.requestScopeMidi(false);
    processor.attachLocal(nullptr);
}
}
