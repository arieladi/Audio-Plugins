// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Source/ScopeWaveFile.h"
#include "../Source/ScopeTracePaint.h"
#include "../Source/ScopePeakOverviewJobs.h"
#include "../Source/ScopeDragFiles.h"
#include "../Source/ScopeWaveAssets.h"
#include "../Source/Processor.h"
#include "../Source/WorkspaceLayout.h"

namespace adi::view::tests {
inline bool sampleTraceStroke() {
    for (bool steps:{false,true}) {
        juce::Path reduced;ScopeStroke stroke(reduced);
        std::vector<juce::Point<float>> input;
        for (int i=0;i<=1200;++i) {
            const float x=i*.5f;
            const float y=75.f+44.f*std::sin(i*.031f)+float(i%7)*.007f;
            input.push_back({x,y});
            if (steps && i%29==0) input.push_back({x,y+15.f});
        }
        for (auto pt:input) stroke.add(pt.x,pt.y);
        stroke.finish();
        std::vector<juce::Point<float>> drawn;
        juce::Path::Iterator it(reduced);
        while (it.next()) drawn.push_back({it.x1,it.y1});
        double maximum=0.;size_t segment=1;
        for (auto pt:input) {
            while (segment+1<drawn.size() && drawn[segment].x<pt.x) ++segment;
            const auto a=drawn[segment-1],b=drawn[segment];
            if (a.x==b.x || (pt.x==b.x && segment+1<drawn.size() && drawn[segment+1].x==pt.x)) continue;
            const double t=(pt.x-a.x)/(b.x-a.x);
            maximum=std::max(maximum,std::abs(pt.y-(a.y+t*(b.y-a.y))));
        }

        if (maximum>.10002 || drawn.size()>=input.size()) return false;
    }
    return true;
}
inline bool broadScopePeakMarks() {
    using adiview::ScopeChannel;
    constexpr int frames=8192;
    constexpr std::int64_t first=-6521;
    std::array<float,frames> signal,opposite;
    const auto quarter=static_cast<float>(std::sqrt(.5));
    for (int i=0;i<frames;++i) {
        signal[i]=i%4<2 ? quarter : -quarter;
        opposite[i]=-signal[i];
    }
    adiview::ScopeAudioHistory history(frames);
    history.append(first,4,signal,opposite);
    const auto wave=history.window(first,first+frames);
    if (!wave) return false;
    std::vector<adiview::ScopeColumn> columns;
    for (int i=0;i<frames;i+=16) columns.push_back({-quarter,quarter,first+i,first+i+15});
    const ScopeWaveLayer stereo{wave,ScopeChannel::Stereo};
    const ScopeWaveLayer midSide{wave,ScopeChannel::MidSide};
    const auto measured=scopePeakOverview(stereo,false,columns,[]{return false;});
    if (!measured || measured->size()!=columns.size()) return false;
    for (std::size_t i=1;i+1<measured->size();++i) {
        const auto& m=(*measured)[i];
        if (m.positive<.98f || m.positive>1.005f || m.negative>-.98f || m.negative<-1.005f ||
            m.positivePosition<0.f || m.positivePosition>=1.f || m.negativePosition<0.f || m.negativePosition>=1.f)
            return false;
    }
    const auto mid=scopePeakOverview(midSide,false,columns,[]{return false;});
    const auto side=scopePeakOverview(midSide,true,columns,[]{return false;});
    if (!mid || !side || (*side)[100].positive!=(*measured)[100].positive ||
        std::any_of(mid->begin(),mid->end(),[](const auto& item){return item.positive!=0.f || item.negative!=0.f;}))
        return false;
    int checks=0;
    if (scopePeakOverview(stereo,false,columns,[&]{return ++checks==2;}) || checks!=2) return false;
    auto malformed=columns;
    malformed.front().firstSample=std::numeric_limits<std::int64_t>::min();
    if (scopePeakOverview(stereo,false,malformed,[]{return false;})) return false;
    const juce::Rectangle<float> area{0.f,0.f,640.f,180.f};
    int shown=0;
    visitOverviewMarks(area,columns,ScopeWindow{0,512},*measured,[&](float x,float level) {
        if (x>=0.f && x<=640.f && std::abs(level)>.98f) ++shown;
    });
    if (shown<1000) return false;
    ScopePeakOverviewJobs jobs;
    const auto wait=[&](const juce::String& name,const ScopeWaveLayer& source,bool partner) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        for (;;) {
            if (auto answer=jobs.request(name,0,partner,source,columns)) return answer;
            if (std::chrono::steady_clock::now()>=deadline) return ScopePeakOverviewJobs::Result{};
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto firstPane=wait("first",stereo,false);
    const auto shared=wait("second",stereo,false);
    if (!firstPane || firstPane!=shared || !jobs.takeUpdates() || jobs.takeUpdates()) return false;
    const auto changed=wait("second",midSide,false);
    if (!changed || changed==firstPane || (*changed)[100].positive!=0.f ||
        jobs.request("first",0,false,stereo,columns)!=firstPane) return false;
    jobs.endPane("second",0);
    jobs.clearSlot("first",0,false);
    return true;
}
inline bool scopePeakMarks() {
    using adiview::ScopeChannel;
    if (ScopeAudioRange{std::numeric_limits<std::int64_t>::min(),std::numeric_limits<std::int64_t>::max()}.fitsPixels(1920) ||
        !ScopeAudioRange{-15,16}.fitsPixels(31) || ScopeAudioRange{-15,16}.fitsPixels(30)) return false;
    constexpr int frames=256;
    constexpr std::int64_t origin=-1021;
    std::array<float,frames> stereoLeft{},stereoRight{};
    const auto quarter=static_cast<float>(std::sqrt(.5));
    for (int i=0;i<frames;++i) {
        stereoLeft[i]=(i%4<2 ? quarter : -quarter);
        stereoRight[i]=-stereoLeft[i];
    }
    adiview::ScopeAudioHistory history(frames);
    history.append(origin,4,stereoLeft,stereoRight);
    const auto recording=history.window(origin,origin+frames);
    if (!recording) return false;
    ScopeSampleTrace trace;
    for (auto channel:{ScopeChannel::Left,ScopeChannel::Right,ScopeChannel::Stereo,ScopeChannel::MidSide}) {
        for (bool second:{false,true}) {
            if (!trace.read({recording,channel},second,{origin,origin+frames},frames,ScopeLine::Smooth)) return false;
            int positive=0,negative=0;
            bool correct=true;
            trace.intersamplePeaks(.001,[&](double location,float amplitude) {
                const auto position=location*(frames-1);
                if (position<15. || position>frames-15. || std::abs(amplitude)<.98 || std::abs(amplitude)>1.005)
                    correct=false;
                const int sample=static_cast<int>(position);
                const bool inverted=channel==ScopeChannel::Right || (channel==ScopeChannel::Stereo && second);
                const auto physical=inverted ? stereoRight[sample] : stereoLeft[sample];
                if (physical*amplitude<=0.f || sample%2!=0) correct=false;
                if (amplitude>0.f) ++positive; else ++negative;
            });
            const bool midSilent=channel==ScopeChannel::MidSide && !second;
            if (!correct || (midSilent ? positive!=0 || negative!=0 : positive<50 || negative<50)) return false;
            bool exceeds=false;
            trace.intersamplePeaks(.5,[&](double,float){exceeds=true;});
            if (exceeds) return false;
            // Repainting a held pane may interleave different forms and
            // projections. Reuse exactly the marks of this source and crop.
            const ScopeWaveLayer layer{recording,channel};
            const ScopeAudioRange crop{origin,origin+frames};
            for (auto form:{ScopeLine::Steps,ScopeLine::Straight}) {
                if (!trace.read(layer,second,crop,frames,form)) return false;
                int marked=0;
                trace.visiblePeaks(layer,second,crop,frames,form,.001,[&](double,float){++marked;});
                if (marked!=positive+negative) return false;
            }
            const auto selected=trace.peakNear(layer,second,crop,100.5/(frames-1),.25/(frames-1),.001);
            if (midSilent!=!selected || (selected && std::abs(*selected)<.98f)) return false;
            if (trace.peakNear(layer,second,crop,100./(frames-1),.05/(frames-1),.001)) return false;
            int above=0;
            trace.visiblePeaks(layer,second,crop,frames,ScopeLine::Straight,.5,[&](double,float){++above;});
            if (above!=0) return false;
        }
    }
    // A section without either side of the kernel does not invent a peak.
    const auto shortRecording=history.window(origin,origin+19);
    if (!trace.read({shortRecording,ScopeChannel::Left},false,{origin,origin+19},64,ScopeLine::Smooth)) return false;
    bool atBoundary=false;
    trace.intersamplePeaks(.001,[&](double,float){atBoundary=true;});
    const juce::Rectangle<float> area{0.f,12.f,640.f,180.f};
    return !atBoundary && scopePeakY(area,2.f)==12.75f && scopePeakY(area,-2.f)==191.25f &&
           scopePeakY(area,0.f)==area.getCentreY();
}
inline bool sampleTraceForms(int rate) {
    using namespace adiview;
    constexpr int frames=4096;
    constexpr std::int64_t origin=-1937;
    std::vector<float> signal(frames),right(frames);
    for (int i=0;i<frames;++i) {
        signal[i]=(i%64)<32 ? 0.f : 1.f;
        right[i]=float(.4*std::sin(i*2.*std::numbers::pi*400./rate));
    }
    ScopeAudioHistory history(frames);
    history.append(origin,1,signal,right);
    const auto audio=history.window(origin,origin+frames);
    ScopeSampleTrace trace;
    if (!audio || trace.read({audio,ScopeChannel::Left},false,{origin,origin+frames},400)) return false;
    for (auto channel:{ScopeChannel::Left,ScopeChannel::Right,ScopeChannel::MidSide}) {
        for (bool partner:{false,true}) {
            std::array<float,frames> scratch;
            const auto expected=scopeProjection(signal,right,channel,partner,scratch);
            for (auto line:{ScopeLine::Steps,ScopeLine::Straight,ScopeLine::Cubic,ScopeLine::Adaptive,ScopeLine::Lanczos,ScopeLine::Smooth}) {
                if (!trace.read({audio,channel},partner,{origin+1024,origin+1088},630,line)) return false;
                int emitted=0;
                bool good=true;
                double highest=0.;
                trace.points(line,630,[&](double pos,float value) {
                    const int point=static_cast<int>(std::lround(pos*63));
                    if (std::abs(pos*63-point)<1.e-9 &&
                        (line!=ScopeLine::Steps || emitted==0 || (emitted%2==0)))
                        good=good && value==expected[1024+point];
                    highest=std::max(highest,double(value));
                    ++emitted;
                });
                if (!good || emitted!=(line==ScopeLine::Steps ? 127 : line==ScopeLine::Straight ? 64 : 631)) return false;
                if (channel==ScopeChannel::Left) {
                    if ((line==ScopeLine::Steps || line==ScopeLine::Straight) && highest!=1.) return false;
                    if (line==ScopeLine::Cubic && (highest<1.07 || highest>1.075)) return false;
                    if (line==ScopeLine::Adaptive && std::abs(highest-1.125)>1.e-6) return false;
                    if ((line==ScopeLine::Smooth || line==ScopeLine::Lanczos) && (highest<1.13 || highest>1.145)) return false;
                }
            }
        }
    }
    for (auto form:{ScopeLine::Steps,ScopeLine::Straight,ScopeLine::Cubic,ScopeLine::Adaptive,ScopeLine::Lanczos,ScopeLine::Smooth}) {
        for (const int offset:{0,frames-32}) {
            if (!trace.read({audio,ScopeChannel::Right},false,{origin+offset,origin+offset+32},248,form)) return false;
            bool good=true;
            float last{};
            trace.points(form,248,[&](double position,float value) {
                good=good && std::isfinite(value);
                if (position==0.) good=good && value==right[offset];
                last=value;
            });
            if (!good || last!=right[offset+31]) return false;
        }
    }
    std::array<ScopeColumn,512> columns;
    for (int i=0;i<512;++i) {columns[i].firstSample=origin+i*8;columns[i].lastSample=origin+i*8+7;}
    ScopeWindow zoom;
    for (int i=0;i<11;++i) zoom.zoom(true,.25,1.);
    auto range=scopeAudioRange(columns,zoom);
    if (range.end-range.first!=8) return false;
    zoom.pan(zoom.panOrigin(),-1000.);range=scopeAudioRange(columns,zoom);
    if (range.end!=origin+frames || range.first!=range.end-8) return false;
    zoom.pan(zoom.panOrigin(),1000.);range=scopeAudioRange(columns,zoom);
    if (range.first!=origin || range.end!=origin+8) return false;
    for (int i=0;i<20;++i) zoom.zoom(false,.25,1.);
    return zoom.visible==512 && zoom.detailColumns==0. && scopeAudioRange(columns,zoom).first==origin;
}
inline bool frozenWaveDrag(const juce::File& root,int rate) {
    const auto folder=root.getChildFile("scope-drags-"+juce::String(rate));
    std::array<float,32> l,r;
    for (int i=0;i<32;++i) {l[i]=float(i-11)/8.f;r[i]=float(21-i)/4.f;}
    adiview::ScopeAudioHistory history(32);
    history.append(-16,5,l,r);
    const auto pcm=history.window(-16,16);
    std::array<ScopeDragLane,2> lanes{{{"CON",{pcm,adiview::ScopeChannel::Left},double(rate),{-11,12}},
                                      {"CON",{pcm,adiview::ScopeChannel::Right},double(rate),{-11,12}}}};
    std::atomic<bool> cancel{true};
    {
        ScopeDragFiles files;
        if (files.prepare(folder,lanes,cancel) || folder.exists()) return false;
    }
    cancel=false;
    {
        ScopeDragFiles files;
        if (!files.prepare(folder,lanes,cancel)) return false;
        if (files.handOff([](const auto&){return false;})) return false;
    }
    if (folder.getNumberOfChildFiles(juce::File::findFilesAndDirectories)!=0) return false;
    {
        auto broken=lanes;broken[1].audio.wave={};
        ScopeDragFiles files;
        if (files.prepare(folder,broken,cancel) || files.handOff([](const auto&){return true;})) return false;
    }
    if (folder.getNumberOfChildFiles(juce::File::findFilesAndDirectories)!=0) return false;
    juce::StringArray saved;
    {
        ScopeDragFiles files;
        if (!files.prepare(folder,lanes,cancel) || !files.handOff([&](const auto& paths){saved=paths;return true;}) ||
            files.handOff([](const auto&){return true;})) return false;
    }
    if (saved.size()!=2 || saved[0]==saved[1]) return false;
    for (int lane=0;lane<2;++lane) {
        const juce::File file(saved[lane]);
        std::unique_ptr<juce::AudioFormatReader> reader(juce::WavAudioFormat{}.createReaderFor(file.createInputStream().release(),true));
        if (!reader || !reader->usesFloatingPointData || reader->sampleRate!=rate || reader->lengthInSamples!=23 || reader->numChannels!=1) return false;
        juce::AudioBuffer<float> result(1,23);
        if (!reader->read(&result,0,23,0,true,false)) return false;
        for (int i=0;i<23;++i) if (result.getSample(0,i)!=(lane ? r[i+5] : l[i+5])) return false;
    }
    return true;
}
inline bool longFrozenWave() {
    constexpr int hz=768000, period=4*hz, cap=adiview::ScopeAudioWindow::maximumFrames;
    const auto run=[&](int blocks) {
        adiview::ScopeAudioHistory history(1);
        ScopeWaveBookmarks pins;
        ScopeWaveLayer old;
        adiview::AnalysisSnapshot picture;
        const std::array<float,509> positive{.75f},negative{-.625f};
        int frame=0,published=0;
        while (frame<3*period) {
            const int count=std::min(509,3*period-frame);
            const int keep=scopeWaveRetention(hz,4.,pins.hasPendingPrefix());
            if (keep>cap+hz/2 || (pins.hasPendingPrefix() && keep>hz/2)) return false;
            history.setLimit(keep);
            history.append(frame,5,std::span(positive).first(count),std::span(negative).first(count));
            frame+=count;
            if (frame-published<blocks*509 && frame!=3*period) continue;
            published=frame;
            const auto incoming=(frame/period)*period;
            const auto first=std::max(0,incoming-period),last=incoming ? incoming-1 : frame-1;
            picture.scope={{0.f,.75f,first,last}};picture.pendingScopeStart=incoming;
            const auto lane=pins.read(history,picture,adiview::ScopeChannel::Stereo);
            if (!lane.wave || lane.wave->begin()!=first || lane.wave->end()!=std::min(last+1,first+cap)) return false;
            if (frame>=period && !old.wave) old=lane;
        }
        // The same timestamp on a new history must never resolve to the old PCM.
        adiview::ScopeAudioHistory next(509);
        next.append(0,5,negative,positive);
        picture.scope={{-.625f,0.f,0,508}};picture.pendingScopeStart=0;
        const auto restarted=pins.read(next,picture,adiview::ScopeChannel::Stereo);
        const auto check=[](const auto& lane,auto a,auto b) {
            return lane.wave && lane.wave->visit(0,1,[&](auto l,auto r){return l[0]==a && r[0]==b;});
        };
        return check(restarted,-.625f,.75f) && check(old,.75f,-.625f);
    };
    return run(43) && run(733);
}
inline bool frozenWaveState(const juce::File& folder,int rate) {
    constexpr int frames=8193;
    std::vector<float> a(frames),b(frames);
    for (int i=0;i<frames;++i) {a[i]=float(i%221-88)*.03125f;b[i]=float(i%93-9)*.0625f;}
    adiview::ScopeAudioHistory history(frames);
    constexpr std::int64_t first=-4099;
    history.append(first,4,a,b);
    auto source=std::make_shared<adiview::AnalysisSnapshot>();
    source->sampleRate=rate;
    source->scope={{-2.75f,4.125f,first,first+4095},{-2.75f,4.125f,first+4096,first+frames-1}};
    auto picture=LayerPicture{51,0xff33aadd,"Return",source,
                              {history.window(first,first+frames),adiview::ScopeChannel::Side}};
    auto frozen=pane("Layer Scope");
    frozen.setProperty("scopeFreeze",encodeScope(std::span(&picture,1)),nullptr);
    auto assets=ScopeWaveAssets::capture(std::span(&picture,1));
    if (!assets) return false;
    ScopeWaveAssets::attach(frozen,assets);
    const auto layoutFile=folder.getChildFile("held-wave-"+juce::String(rate)+".adiview");
    Processor receiver(false),restored(false);
    receiver.edit([&](auto& doc) {
        auto page=doc.getChild(0);
        page.removeAllChildren(nullptr);
        page.appendChild(frozen.createCopy(),nullptr);
    });
    juce::MemoryBlock bytes,again;
    receiver.getStateInformation(bytes);
    if (bytes.getSize()<2*frames*sizeof(float) || !ScopeWaveAssets::at(frozen) ||
        !ScopeWaveAssets::at(receiver.settings().getChild(0).getChild(0)) ||
        !restored.restoreState(bytes.getData(),static_cast<int>(bytes.getSize())) ||
        restored.restoreState(bytes.getData(),static_cast<int>(bytes.getSize())-3)) return false;
    auto state=restored.settings();
    const auto content=[&](const auto& model) {
        const auto read=ScopeWaveAssets::at(model.getChild(0).getChild(0));
        if (!read || read->lanes.size()!=1 || read->lanes[0].channel!=adiview::ScopeChannel::Side) return false;
        const auto pcm=read->lanes[0].wave;
        if (!pcm || pcm->begin()!=first || pcm->end()!=first+frames || !pcm->hasStereo()) return false;
        std::size_t offset=0;
        return pcm->visit(pcm->begin(),pcm->end(),[&](auto l,auto r){
            const bool equal=std::equal(l.begin(),l.end(),a.begin()+static_cast<std::ptrdiff_t>(offset)) &&
                             std::equal(r.begin(),r.end(),b.begin()+static_cast<std::ptrdiff_t>(offset));
            offset+=l.size();return equal;
        }) && offset==a.size();
    };
    restored.getStateInformation(again);
    if (!content(state) || again!=bytes || !saveScreenLayout(layoutFile,state)) return false;
    auto layout=readScreenLayout(layoutFile);
    auto clean=initialState(false,11);
    if (!applyScreenLayout(clean,layout) || !content(clean)) return false;
    const auto pictureOnly=ScopeWaveAssets::at(frozen);
    ScopeWaveAssets::attach(frozen,{});
    return !ScopeWaveAssets::at(frozen) && content(state) && bool(pictureOnly);
}
inline bool scopeWaveFile(const juce::File& folder,int hz) {
    using adiview::ScopeChannel;
    constexpr std::int64_t origin=-900;
    std::array<float,1024> left,right;
    for (int i=0;i<1024;++i) {
        left[i]=static_cast<float>(i%103-61)/16.f;
        right[i]=static_cast<float>(i%43-13)/8.f;
    }
    adiview::ScopeAudioHistory history(1024);
    history.append(origin,5,left,right);
    const auto audio=history.window(origin,origin+1024);
    if (!audio) return false;
    std::array<adiview::ScopeColumn,512> columns;
    for (int i=0;i<512;++i) {
        columns[i].firstSample=origin+i*2;
        columns[i].lastSample=origin+i*2+1;
    }
    if (!scopeAudioRange(columns,{-1,8}).empty() || !scopeAudioRange(std::span(columns).first(12),{31,8}).empty()) return false;
    for (auto channel:{ScopeChannel::Left,ScopeChannel::Right,ScopeChannel::Mid,ScopeChannel::Side,ScopeChannel::Stereo,ScopeChannel::MidSide}) {
        for (auto zoom:{ScopeWindow{0,512},ScopeWindow{31,128}}) {
            const auto range=scopeAudioRange(columns,zoom);
            const auto file=folder.getChildFile("scope-"+juce::String(hz)+"-"+juce::String(static_cast<int>(channel))+"-"+juce::String(zoom.start)+".wav");
            if (range.first!=origin+2*zoom.start || range.end!=range.first+2*zoom.visible ||
                !writeScopeWave(file,hz,channel,*audio,range)) return false;
            auto reader=juce::WavAudioFormat{}.createReaderFor(file.createInputStream().release(),true);
            std::unique_ptr<juce::AudioFormatReader> owner(reader);
            const int lanes=adiview::scopeIsPair(channel)?2:1;
            if (!reader || !reader->usesFloatingPointData || reader->bitsPerSample!=32 ||
                reader->sampleRate!=hz || reader->numChannels!=static_cast<unsigned>(lanes) || reader->lengthInSamples!=range.end-range.first) return false;
            juce::AudioBuffer<float> samples(lanes,static_cast<int>(reader->lengthInSamples));
            if (!reader->read(&samples,0,samples.getNumSamples(),0,true,true)) return false;
            for (int i=0;i<samples.getNumSamples();++i) {
                const auto index=static_cast<std::size_t>(range.first-origin+i);
                const auto l=left[index],r=right[index],m=(l+r)*.5f,side=(l-r)*.5f;
                const auto a=channel==ScopeChannel::Right ? r : channel==ScopeChannel::Side ? side :
                             channel==ScopeChannel::Mid || channel==ScopeChannel::MidSide ? m : l;
                if (samples.getSample(0,i)!=a || (lanes==2 && samples.getSample(1,i)!=(channel==ScopeChannel::MidSide?side:r))) return false;
            }
            if (writeScopeWave(file,hz,channel,*audio,{range.first,range.first})) return false;
        }
    }
    return true;
}
}
