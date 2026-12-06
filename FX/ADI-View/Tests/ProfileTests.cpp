#include "FileAuditionCases.h"
#include "DockingCases.h"
#include "MatchCases.h"
#include "ReferenceSyncCases.h"
#include "ReferenceMonitorCases.h"
#include "ScopeSourceCases.h"
#include "ScopeWaveCases.h"
#include "ScopeBandColourCases.h"
#include "MidiScopeCases.h"
#include "../Source/SpectrumSnapshot.h"
#include "../Source/ScopeSnapshot.h"
#include "../Source/ScopeWindow.h"
#include "../Source/SpectrumDisplay.h"
#include "../Source/Layout.h"
#include "../Source/WorkspaceLayout.h"
#include "../Source/FileProfile.h"
#include "../Source/SpectrogramImage.h"
#include "../Source/SourceRows.h"
#include <chrono>
#include <iostream>
#include <string_view>
#include <thread>

namespace {
bool comparisonRows(double rate)
{
    using namespace adi::view;
    auto local=std::make_shared<adiview::AnalysisSnapshot>(),remote=std::make_shared<adiview::AnalysisSnapshot>();
    local->sampleRate=remote->sampleRate=rate;
    local->integratedLufs=-14.f;
    remote->integratedLufs=-20.f;
    remote->peakDb={-6.f,-48.f};
    remote->rmsDb={-12.f,-54.f};
    std::array<LayerPicture,3> layers{{{0,0xff69cdad,"Master",local},
                                      {23,0xffee9911,"Bass",remote},{34,0xff1099ee,"Silent",{}}}};
    auto paint=[&](int width,int height,bool loudness,int offset)
    {
        juce::Image frame(juce::Image::RGB,width,height,true,juce::SoftwareImageType{});
        juce::Graphics g(frame);
        paintSourceRows(g,frame.getBounds(),layers,loudness,offset);
        return frame;
    };
    // Changing only the master must update the relative reading on the Send.
    for (int width:{315,620})
    {
        local->integratedLufs=-14.f;
        const auto a=paint(width,160,true,0);
        local->integratedLufs=-24.f;
        const auto b=paint(width,160,true,0);
        const auto height=sourceRowHeight(true,width);
        bool changed=false;
        for (int y=19+height;y<19+height*2;++y)
            for (int x=0;x<width;++x)
                if (a.getPixelAt(x,y)!=b.getPixelAt(x,y))
                {
                    if (x<width*8/10) return false;
                    changed=true;
                }
        if (!changed) return false;
    }
    const auto firstSend=paint(315,62,false,1);
    const auto missing=paint(315,62,false,1000);
    const auto at=[](const auto& image,int y){return image.getPixelAt(115,y);};
    return at(firstSend,40).getRed()>180 && at(firstSend,53).getRed()<100 &&
           at(missing,40).getRed()<100;
}
bool spectralRaster(double rate)
{
    constexpr int width = 240;
    constexpr int height = static_cast<int>(adiview::SpectrogramColumn::bands);
    adiview::AnalysisSnapshot data;
    data.sampleRate = rate;
    const int band = static_cast<int>(height * std::log(1000./20.) / std::log(20000./20.));
    for (int i=0; i<3; ++i)
    {
        auto column = std::make_shared<adiview::SpectrogramColumn>();
        column->endSample = static_cast<std::int64_t>(std::llround((i + 1) * rate / 30.));
        column->level[static_cast<std::size_t>(band)] = 255;
        data.spectrogram.push_back(std::move(column));
    }
    auto paint = [&](adi::view::SpectrogramImage& cache, bool reverse, bool sweep) {
        juce::Image target(juce::Image::RGB, width, height, true, juce::SoftwareImageType{});
        juce::Graphics graphics(target);
        cache.paint(graphics,target.getBounds(),data,"adi",reverse,1.,sweep,false,{-1,-1});
        return target;
    };
    adi::view::SpectrogramImage cache;
    const auto scroll = paint(cache,false,false);
    const int y = height - 1 - band;
    const auto hot = scroll.getPixelAt(width-2,y);
    const auto quiet = scroll.getPixelAt(width-2,y+2);
    if (hot.getBrightness() <= quiet.getBrightness() || scroll.getPixelAt(2,y) != juce::Colours::black)
        return false;
    const auto swept = paint(cache,false,true);
    if (swept.getPixelAt(1,y) != hot || swept.getPixelAt(width-2,y) != juce::Colours::black)
        return false;
    const auto reversed = paint(cache,true,false);
    return reversed.getPixelAt(width-2,y) == quiet && reversed.getPixelAt(width-2,y+2) == hot;
}
}
static bool spectrumAxes(double rate)
{
    using namespace adi::view;
    auto node=pane("Spectrum");
    auto settings=SpectrumDisplay::read(node);
    if (settings.low!=10. || settings.high!=20000. || settings.tilt!=4.5
        || settings.bottom!=-80. || settings.top!=-13. || !settings.fill || !settings.cursor) return false;
    const auto old=SpectrumDisplay::read(juce::ValueTree("Pane"));
    if (old.low!=20. || old.tilt!=0. || old.fill || old.cursor) return false;
    node.setProperty("highHz",48000.,nullptr);
    settings=SpectrumDisplay::read(node);
    const double last=std::min(settings.high,.5*rate);
    SpectrumColumns columns;
    for (int width:{83,410,1024})
    {
        const double bin=rate/8192.;
        columns.update(settings,last,bin,4097,width);
        if (columns.bins.back()!=std::lround(last/bin)) return false;
        const double x=settings.position(1000.,last);
        if (std::abs(settings.at(x,last)-1000.)>.0001) return false;
        const int index=juce::roundToInt(x*width);
        if (std::abs(columns.octaves[static_cast<std::size_t>(index)])>std::log2(last/settings.low)/width) return false;
        const auto* cache=columns.bins.data();
        columns.update(settings,last,bin,4097,width);
        if (cache!=columns.bins.data()) return false;
    }
    adiview::AnalysisEngine engine;
    if (!engine.prepare(rate)) return false;
    const auto freq=rate>=96000?32000.:10000.;
    std::vector<float> mono(static_cast<std::size_t>(rate*.14));
    for (std::size_t j=0;j<mono.size();++j) mono[j]=static_cast<float>(.6*std::sin(juce::MathConstants<double>::twoPi*freq*j/rate));
    engine.setDemand(adiview::Spectrum|adiview::ExtendedSpectrum);
    engine.process(mono,{},0,1); engine.publish();
    auto pic=engine.snapshot();
    if (!pic || pic->spectrumDb.empty()) return false;
    auto peak=std::max_element(pic->spectrumDb.begin(),pic->spectrumDb.end());
    if (std::abs(pic->binHz*std::distance(pic->spectrumDb.begin(),peak)-freq)>1.1*pic->binHz) return false;
    engine.setDemand(adiview::Spectrum);
    engine.process(mono,{},static_cast<std::int64_t>(mono.size()),1); engine.publish();
    return rate<96000 || engine.snapshot()->spectrumDb.size()<pic->spectrumDb.size();
}
static bool spectrumRaster(int rate)
{
    using namespace adi::view;
    const int size=1<<std::clamp(static_cast<int>(std::lround(std::log2(rate*(4096./48000.)))),5,16);
    const double binHz=static_cast<double>(rate)/size;
    const int toneBin=static_cast<int>(std::lround(1000./binHz));
    std::vector<float> bins(static_cast<size_t>(size/2+1),-120.f);
    bins[static_cast<size_t>(toneBin)]=-24.f;
    SpectrumDisplay axes;
    axes.low=10.; axes.high=48000.; axes.top=0.; axes.bottom=-96.; axes.fill=true;
    const double upper=std::min(48000.,.5*rate);
    const int width=512,height=160;
    juce::Image image(juce::Image::RGB,width,height,true);
    SpectrumColumns columns;
    {
        juce::Graphics g(image);
        g.fillAll(juce::Colours::black);
        paintSpectrumLayer(g,image.getBounds(),axes,columns,bins,binHz,upper,juce::Colours::white);
    }
    juce::MemoryOutputStream bytes;
    if (!juce::PNGImageFormat().writeImageToStream(image,bytes)) return false;
    const auto decoded=juce::ImageFileFormat::loadFrom(bytes.getData(),bytes.getDataSize());
    if (decoded.getWidth()!=width || decoded.getHeight()!=height) return false;
    const int expected=juce::roundToInt(width*axes.position(toneBin*binHz,upper));
    int peakY=height;
    for (int x=expected-2;x<=expected+2;++x)
        for (int y=0;y<height;++y)
            if (decoded.getPixelAt(x,y).getRed()>48) {peakY=std::min(peakY,y); break;}
    if (std::abs(peakY-40)>2) return false;
    // Only the isolated tone can reach this high on the plot.
    return decoded.getPixelAt(expected-12,45)==juce::Colours::black;
}
static bool spectrumCapture(int rate)
{
    using namespace adi::view;
    auto data=std::make_shared<adiview::AnalysisSnapshot>();
    data->sampleRate=rate;
    data->binHz=rate/8192.;
    data->spectrumDb={-200.f,-70.125f,0.f,-.000000012f,6.125f};
    LayerPicture layer{11,0xff22dddd,"Bass, \"DI\"",data};
    const SpectrumLayers layers{layer,{12,0,"Other",{}}};
    const auto encoded=encodeSpectrum(layers);
    auto tree=pane("Spectrum");
    tree.setProperty("spectrumHold",encoded,nullptr);
    auto xml=tree.createXml();
    const auto reopened=juce::ValueTree::fromXml(*xml);
    auto saved=decodeSpectrum(reopened["spectrumHold"].toString());
    if (!saved || saved->size()!=1 || saved->front().name!=layer.name ||
        saved->front().colour!=layer.colour || saved->front().picture->binHz!=data->binHz ||
        saved->front().picture->sampleRate!=rate || saved->front().picture->spectrumDb!=data->spectrumDb) return false;
    juce::MemoryOutputStream csv;
    if (!writeSpectrumCsv(csv,*saved)) return false;
    const auto lines=juce::StringArray::fromLines(csv.toUTF8());
    if (lines[0]!="Source,SampleRateHz,FrequencyHz,LevelDbFS" ||
        !lines[2].startsWith("\"Bass, \"\"DI\"\"\","+juce::String(rate)+",")) return false;
    for (size_t i=0;i<data->spectrumDb.size();++i)
    {
        const auto line=lines[static_cast<int>(i)+1];
        const auto tail=line.fromLastOccurrenceOf(",",false,false);
        const auto hz=line.upToLastOccurrenceOf(",",false,false).fromLastOccurrenceOf(",",false,false);
        if (static_cast<float>(tail.getDoubleValue())!=data->spectrumDb[i] ||
            hz.getDoubleValue()!=static_cast<double>(i)*data->binHz) return false;
    }
    if (decodeSpectrum(encoded.dropLastCharacters(5)) || decodeSpectrum("AAAAAA==")) return false;
    data->spectrumDb[0]=std::numeric_limits<float>::quiet_NaN();
    return !decodeSpectrum(encodeSpectrum(layers));
}
static bool layoutFiles(const juce::File& folder)
{
    using namespace adi::view;
    const auto startup=folder.getChildFile("Layouts/Startup.adiview");
    auto state=startupDocument(17,startup);
    state.setProperty("shown","8877,6622",nullptr);
    state.setProperty("delay8877",1.75,nullptr);
    auto compare=state.getChild(1);
    const auto original=compare.getChild(0).createCopy();
    compare.removeAllChildren(nullptr);
    compare.appendChild(pane("Reference"),nullptr);
    compare.setProperty("factoryLayout",factoryLayout(compare),nullptr);
    compare.setProperty("name","In context",nullptr);
    state.setProperty("active",1,nullptr);
    if (!duplicateScreen(state,1) || !validDocument(state,false) ||
        state.getChild(2).getChild(0)["id"]==compare.getChild(0)["id"] || factoryLayout(state.getChild(2)).isNotEmpty())
        return false;
    const auto copy=state.getChild(2);
    moveScreen(state,2,0);
    if (state.getChild(0)!=copy || int(state["active"])!=0 || !resetScreen(compare) ||
        compare["name"].toString()!="In context" || compare.getChild(0).getType()!=original.getType() ||
        copy.getChild(0)["viewer"].toString()!="Reference" || resetScreen(copy)) return false;
    moveScreen(state,1,4);
    if (int(state["active"])!=0 || state.getChild(0)!=copy) return false;
    auto full=state.createCopy();
    while (full.getNumChildren()<32) if (!duplicateScreen(full,0)) return false;
    if (duplicateScreen(full,0) || !validDocument(full,false)) return false;
    const auto selected=full.getChild(static_cast<int>(full["active"]));
    removeScreen(full,0);
    if (full.getChild(static_cast<int>(full["active"]))!=selected) return false;
    while (full.getNumChildren()>1) removeScreen(full,0);
    removeScreen(full,0);
    if (full.getNumChildren()!=1 || int(full["active"])!=0 || !validDocument(full,false)) return false;
    state.setProperty("strip",false,nullptr);
    if (!saveScreenLayout(startup,state)) return false;
    Processor firstView(false,startup),otherView(false,startup);
    const auto firstState=firstView.settings(),otherState=otherView.settings();
    if (firstState["id"].toString()==otherState["id"].toString() ||
        screenLayout(firstState).toXmlString()!=screenLayout(state).toXmlString() ||
        screenLayout(otherState).toXmlString()!=screenLayout(state).toXmlString()) return false;
    Processor olderSong(false,folder.getChildFile("no-startup.adiview"));
    olderSong.edit([](auto& doc){doc.setProperty("shown","ddee",nullptr);});
    juce::MemoryBlock oldSettings,reopened;
    olderSong.getStateInformation(oldSettings);
    if (!firstView.restoreState(oldSettings.getData(),static_cast<int>(oldSettings.getSize()))) return false;
    firstView.getStateInformation(reopened);
    if (reopened!=oldSettings || firstView.settings().getNumChildren()!=5 ||
        firstView.settings()["shown"].toString()!="ddee") return false;
    auto second=startupDocument(34,startup);
    if (!validDocument(second,false) || second["id"].toString()!="22" || second.hasProperty("shown") ||
        second.hasProperty("delay8877") || screenLayout(second).toXmlString()!=screenLayout(state).toXmlString()) return false;
    auto song=initialState(false,51);
    song.setProperty("shown","aabb",nullptr);
    song.setProperty("delay1199",-.25,nullptr);
    if (!applyScreenLayout(song,readScreenLayout(startup)) || song["id"].toString()!="33" || song["shown"].toString()!="aabb" ||
        double(song["delay1199"])!=-.25 || song.getNumChildren()!=6) return false;
    auto unchanged=song.createCopy();
    auto invalid=screenLayout(state);
    invalid.setProperty("active",99,nullptr);
    if (applyScreenLayout(song,invalid) || !song.isEquivalentTo(unchanged)) return false;
    if (!startup.replaceWithText("<ViewLayout version=\"22\"/>")) return false;
    if (applyScreenLayout(song,readScreenLayout(startup)) || !song.isEquivalentTo(unchanged)) return false;
    const auto fallback=startupDocument(68,startup);
    return fallback["id"].toString()=="44" && fallback.getNumChildren()==5 &&
        fallback.getChild(0)["name"].toString()=="Main" && bool(fallback["strip"]);
}

static bool scopeFreeze(int rate)
{
    using namespace adi::view;
    ScopeWindow view;
    const int anchor=view.at(.217);
    view.zoom(true,.217);
    if (view.at(.217)!=anchor || view.visible!=256) return false;
    view.pan(view.start,-1.);
    if (view.at(1.)!=511) return false;
    view.pan(view.start,3.);
    if (view.at(0.)!=0) return false;
    for (int i=0;i<10;++i) view.zoom(true,1.);
    if (view.visible!=8) return false;
    for (int i=0;i<10;++i) view.zoom(false,.5);
    if (view.start!=0 || view.visible!=512) return false;
    auto master=std::make_shared<adiview::AnalysisSnapshot>();
    master->sampleRate=rate;
    master->scope={{-.25f,.75f,-123,-120},{-.4f,.3f,-119,-115}};
    master->spectrumDb.assign(8192,-70.f);
    auto send=std::make_shared<adiview::AnalysisSnapshot>(*master);
    send->scope={{-.1f,.2f,-123,-120}};
    std::vector<LayerPicture> live{{0,0xff12bc34,"Master",master},{51,0xcdee3456,"Room",send},{52,1,"Empty",{}}};
    if (!encodeScope({}).isEmpty()) return false;
    auto paneState=pane("Layer Scope");
    paneState.setProperty("splitScopeChannels",true,nullptr);
    const auto encoded=encodeScope(live);
    paneState.setProperty("scopeFreeze",encoded,nullptr);
    const auto restored=juce::ValueTree::fromXml(*paneState.createXml());
    const auto snapshot=decodeScope(restored["scopeFreeze"].toString());
    master->scope.clear();
    if (!snapshot || snapshot->size()!=2 || snapshot->at(0).colour!=0xff12bc34 ||
        snapshot->at(1).name!="Room" || snapshot->at(1).picture->sampleRate!=rate ||
        snapshot->at(1).picture->scope.size()!=1 || snapshot->at(0).picture->scope.size()!=2 ||
        !snapshot->at(0).picture->spectrumDb.empty()) return false;
    Processor producer(false),receiver(false);
    producer.edit([&](auto& doc)
    {
        auto screen=doc.getChild(0);
        screen.removeAllChildren(nullptr);
        screen.appendChild(paneState.createCopy(),nullptr);
    });
    juce::MemoryBlock bytes;
    producer.getStateInformation(bytes);
    if (!receiver.restoreState(bytes.getData(),static_cast<int>(bytes.getSize())) ||
        !bool(receiver.settings().getChild(0).getChild(0)["splitScopeChannels"]) ||
        receiver.settings().getChild(0).getChild(0)["scopeFreeze"].toString()!=encoded)
        return false;
    juce::MemoryBlock roundTrip;
    receiver.getStateInformation(roundTrip);
    if (roundTrip!=bytes) return false;
    const auto& first=snapshot->at(0).picture->scope.front();
    if (first.firstSample!=-123 || first.lastSample!=-120 || first.minimum!=-.25f || first.maximum!=.75f ||
        encodeScope(*snapshot)!=encoded || decodeScope(encoded.dropLastCharacters(8)) || decodeScope("invalid")) return false;
    send->scopeRight={{-.75f,.25f,-123,-120}};
    const auto stereoEncoded=encodeScope(live);
    const auto stereo=decodeScope(stereoEncoded);
    if (!stereo || stereo->size()!=1 || stereo->front().picture->scopeRight.size()!=1 ||
        stereo->front().picture->scopeRight.front().minimum!=-.75f || encodeScope(*stereo)!=stereoEncoded ||
        decodeScope(stereoEncoded.dropLastCharacters(8))) return false;
    send->scopeMidSide=true;
    const auto midSideEncoded=encodeScope(live);
    const auto midSide=decodeScope(midSideEncoded);
    if (!midSide || !midSide->front().picture->scopeMidSide || midSide->front().picture->scopeRight.empty() ||
        midSideEncoded==stereoEncoded || encodeScope(*midSide)!=midSideEncoded ||
        decodeScope(midSideEncoded.dropLastCharacters(8))) return false;
    auto phrase=std::make_shared<adiview::PhraseFrame>();
    phrase->millisecondsPerCell=1.;
    for (int i=400;i<900;++i) phrase->cells[i]={.25f,-.8f,.4f};
    for (int i=1100;i<1600;++i) phrase->cells[i]={.125f,-.2f,.2f};
    // Restore the live master trace cleared above before testing a two-source freeze.
    master->scope=snapshot->front().picture->scope;
    send->phraseFrame=phrase;
    const auto phraseEncoded=encodeScope(live);
    const auto phraseRestored=decodeScope(phraseEncoded);
    if (!phraseRestored || phraseRestored->front().picture->frozenPhrase ||
        !phraseRestored->at(1).picture->frozenPhrase || encodeScope(*phraseRestored)!=phraseEncoded ||
        decodeScope(phraseEncoded.dropLastCharacters(8))) return false;
    const auto& measured=*phraseRestored->at(1).picture->frozenPhrase;
    if (measured.burstCount!=2 || measured.gapCount!=1 || std::abs(measured.loudest50Db+12.0412f)>.001f ||
        measured.shortestGapMs<190. || measured.shortestGapMs>205.) return false;
    auto restoredPane=paneState.createCopy();
    restoredPane.setProperty("scopeFreeze",phraseEncoded,nullptr);
    producer.edit([&](auto& doc) {
        auto page=doc.getChild(0);
        page.removeAllChildren(nullptr);page.appendChild(restoredPane,nullptr);
    });
    bytes.reset();producer.getStateInformation(bytes);
    if (!receiver.restoreState(bytes.getData(),static_cast<int>(bytes.getSize())) ||
        receiver.settings().getChild(0).getChild(0)["scopeFreeze"].toString()!=phraseEncoded) return false;
    send->scope.front().maximum=std::numeric_limits<float>::infinity();
    return encodeScope(live).isEmpty();
}
static bool musicalScopeGrid() {
    using namespace adi::view;
    for (double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
        const HostMusicalPosition start{143.,-1.5,-3.5,-487, -1,7,8,true};
        MusicalClockExchange publisher;
        publisher.update(&start,rate,8);
        MusicalClock clock; std::uint64_t version{};
        if (!publisher.readIfChanged(version,clock) || !clock.valid()) return false;
        const double beatFrames=rate*60./143.;
        for (auto duration:{ScopeDuration::sixteenth,ScopeDuration::beat,ScopeDuration::bar,ScopeDuration::twoBars,ScopeDuration::fourBars}) {
            const auto cycle=MusicalCycle::from(clock,duration);
            const double quarters=duration==ScopeDuration::sixteenth ? .25 : duration==ScopeDuration::beat ? .5 :
                duration==ScopeDuration::bar ? 3.5 : duration==ScopeDuration::twoBars ? 7. : 14.;
            if (!cycle || std::abs(cycle->samples-quarters*beatFrames)>.001) return false;
            const auto origin=start.sample+(0.-start.ppq)*beatFrames;
            for (int n=-17;n<103;++n) {
                const auto predicted=static_cast<std::int64_t>(std::llround(origin+quarters*beatFrames*n));
                std::array<float,33> edges; cycle->edges(predicted-16,edges);
                if (edges[16]!=1.f || std::count(edges.begin(),edges.end(),1.f)!=1) return false;
            }
        }
        auto next=start; next.sample+=125; next.ppq+=125./beatFrames;
        publisher.update(&next,rate,8); if (publisher.readIfChanged(version,clock)) return false;
        next.denominator=4; publisher.update(&next,rate,8);
        if (!publisher.readIfChanged(version,clock)) return false;
        next.bpm=std::numeric_limits<double>::infinity(); publisher.update(&next,rate,8);
        if (!publisher.readIfChanged(version,clock) || clock.valid()) return false;
    }
    return true;
}

static bool tunedScopePeriods() {
    using namespace adi::view;
    auto node=pane("Layer Scope");
    node.setProperty("scopeDuration",static_cast<int>(ScopeDuration::frequency),nullptr);
    node.setProperty("scopeMilliHz",261626,nullptr);
    node.setProperty("scopeTrigger",3,nullptr);
    for (int count:ScopeAcquisition::periods) {
        node.setProperty("scopeCycles",count,nullptr);
        const auto saved=ScopeAcquisition::read(juce::ValueTree::fromXml(*node.createXml()));
        if (saved.ordinary() || !saved.grid || saved.milliHz!=261626 || saved.cycles!=count) return false;
        for (double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
            const auto period=saved.period({},rate);
            if (!period || std::abs(period->samples/rate-count/261.626)>1.e-12) return false;
            for (int i=1;i<=1000;++i) {
                const auto at=std::llround(rate*(i*count)/261.626);
                std::array<float,5> edges;
                period->edges(at-2,edges);
                if (edges[2]!=1.f || std::count(edges.begin(),edges.end(),1.f)!=1) return false;
            }
        }
    }
    node.setProperty("scopeMilliHz",-1,nullptr);
    node.setProperty("scopeCycles",3,nullptr);
    const auto recovered=ScopeAcquisition::read(node);
    return recovered.milliHz==440000 && recovered.cycles==1 && !followsTempo(recovered.duration);
}

int main(int argc, char** argv)
{
    using namespace adi::view;
    for (int rate:{48000,768000})
        if (!tests::classicSourceRouting(rate)) { std::cerr<<"Scope source routing "<<rate<<" Hz\n";return 37; }
    if (argc == 2 && std::string_view(argv[1]) == "--scope-source") {
        std::cout<<"Scope source routing passed at 48000 and 768000 Hz\n";
        return 0;
    }
    if (!musicalScopeGrid()) { std::cerr<<"Musical scope grid timing\n"; return 42; }
    if (!tunedScopePeriods()) { std::cerr<<"Frequency scope and cycle recall\n"; return 43; }
    for (const auto rate:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
        if (!adi::view::tests::midiScopeRouting(rate)) { std::cerr<<"MIDI scope routing at "<<rate<<'\n'; return 44; }
    if (!tests::paneDocking()) { std::cerr<<"Pane docking contract\n";return 38; }
    auto root=juce::File::createTempFile("view-guide-test");
    if (root.createDirectory().failed()) return 1;
    juce::TemporaryFile cleanup(root);
    if (!tests::longFrozenWave()) {std::cerr<<"Long frozen audio retention or seek mismatch\n";return 42;}
    if (!layoutFiles(root)) {std::cerr<<"Layout file or screen identity mismatch\n"; return 31;}
    const auto reference=root.getChildFile("playback-fixture.wav");
    if(!tests::loopRecall() || !tests::writeAuditionFile(reference))return 23;
    const auto syncFile=root.getChildFile("sync-content.wav"),periodic=root.getChildFile("sync-periodic.wav");
    if(!tests::writeSyncFixture(syncFile,false) || !tests::writeSyncFixture(periodic,true) ||
       !tests::syncAtRate(periodic,48000,true) || !tests::syncAtRate(syncFile,48000,false,true) ||
       !tests::syncAtRate(syncFile,48000,false,false,2344,19) ||
       !tests::syncAtRate(syncFile,48000,false,false,43200,19,false,true) ||
       !tests::syncAtRate(syncFile,48000,false,false,90000,19,true)) return 26;
    if(!tests::syncTransport(syncFile)){std::cerr<<"Sync transport mismatch\n";return 27;}
    for (const int rate:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
    {
        if(!tests::scopeWaveFile(root,rate)){std::cerr<<"Frozen scope WAV at "<<rate<<" Hz\n";return 46;}
        if (rate==48000 && !tests::sampleTraceStroke()) {std::cerr<<"Scope stroke tolerance failed\n";return 47;}
        if (!tests::scopeBandColourCases(rate)) {std::cerr<<"Scope and Waveform band colour at "<<rate<<" Hz\n";return 50;}
        if (!tests::broadScopePeakMarks()) {std::cerr<<"Scope overview extrema or shared worker at "<<rate<<" Hz\n";return 49;}
        if (!tests::scopePeakMarks()) {std::cerr<<"Signed scope peak marks at "<<rate<<" Hz\n";return 47;}
        if (!tests::sampleTraceForms(rate)) {std::cerr<<"Projected sample trace mismatch at "<<rate<<" Hz\n";return 46;}
        if (!tests::frozenWaveDrag(root,rate)) {std::cerr<<"Frozen audio drag payload mismatch at "<<rate<<" Hz\n";return 45;}
        if (!tests::frozenWaveState(root,rate)) {std::cerr<<"Frozen audio state mismatch at "<<rate<<" Hz\n";return 41;}
        if(!scopeFreeze(rate)){std::cerr<<"Scope freeze mismatch at "<<rate<<" Hz\n";return 30;}
        if(!tests::syncAtRate(syncFile,rate))return 28;
        if(!tests::spectrumListenAtRate(rate)){ std::cerr<<"Spectrum listen failed at "<<rate<<" Hz\n"; return 30; }
        if(!tests::meterFilterAtRate(rate) || !tests::meterFilterWarmAtRate(rate)){std::cerr<<"Meter filter mismatch at "<<rate<<" Hz\n"; return 36;}
        if(!tests::meterSoloAtRate(rate)){std::cerr<<"Meter solo routing mismatch at "<<rate<<" Hz\n";return 35;}
        if(!tests::monitorAtRate(rate)){std::cerr<<"Reference monitor mismatch at "<<rate<<" Hz\n";return 29;}
        if(!tests::monitorFileRouting(reference,rate)){std::cerr<<"Reference monitor routing mismatch at "<<rate<<" Hz\n";return 30;}
        if(!tests::matchAtRate(root,rate)) { std::cerr<<"Loudness match failed at "<<rate<<" Hz\n";return 25; }
        if(!tests::auditionAtRate(reference,rate)){std::cerr<<"Reference audition mismatch at "<<rate<<" Hz\n";return 24;}
        if (!spectrumRaster(rate)) { std::cerr<<"Spectrum PNG peak coordinates failed at "<<rate<<" Hz\n"; return 14; }
        if (!spectrumCapture(rate)) { std::cerr<<"Spectrum snapshot or CSV failed at "<<rate<<" Hz\n"; return 13; }
        if (!spectrumAxes(rate)) { std::cerr<<"Spectrum axes/extended bins failed at "<<rate<<" Hz\n"; return 12; }
        if (!comparisonRows(rate)) { std::cerr<<"Source comparison raster failed at "<<rate<<" Hz\n"; return 11; }
        if (!spectralRaster(rate)) { std::cerr << "Spectrogram pixel/clock failure at " << rate << " Hz\n"; return 10; }
        const auto wave=root.getChildFile(juce::String(rate)+".wav");
        const int n=1<<std::clamp(int(std::lround(std::log2(rate*4096./48000.))),5,16);
        const int bin=std::max(1,int(std::round(1000.*n/rate)));
        const auto hz=double(bin)*rate/n;
        {
            juce::WavAudioFormat format;
            auto fileStream=wave.createOutputStream();
            std::unique_ptr<juce::OutputStream> stream(std::move(fileStream));
            auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}
                .withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
            if (!writer) return 2;
            juce::AudioBuffer<float> tone(2,n);
            for (int i=0;i<n;++i)
            {
                const auto v=float(.5*std::sin(juce::MathConstants<double>::twoPi*i*bin/n));
                tone.setSample(0,i,v); tone.setSample(1,i,-v);
            }
            if (!writer->writeFromAudioSampleBuffer(tone,0,n)) return 3;
        }
        ProfileReader reader(wave);
        std::shared_ptr<const FileProfile> data;
        auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while (!(data=reader.get()) && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!data || !data->usable() || data->sampleRate!=rate || data->windows!=1) return 4;
        auto peak=std::max_element(data->average.begin(),data->average.end());
        auto measured=data->frequency(size_t(peak-data->average.begin()));
        if (std::abs(*peak+6.0206f)>.01f || std::abs(std::log2(measured/hz))>.04)
        { std::cerr<<rate<<" Hz: "<<measured<<" Hz "<<*peak<<" dB\n"; return 5; }
        auto guide=wave.withFileExtension("adiguide");
        if (!data->saveGuide(guide)) return 6;
        auto recalled=FileProfile::readGuide(guide);
        if (!recalled.usable() || recalled.average!=data->average || recalled.high!=data->high || recalled.low!=data->low) return 7;
    }
    // Only the selected file has an active reader. Recalling a finished slot
    // must return its cached bins, even when the other file has a different clock.
    ReferenceBank bank;
    auto paneState=pane("Reference");
    if (ReferenceBank::selected(paneState)!=0 || ReferenceBank::pathKey(0)!=juce::Identifier("referenceFile")) return 15;
    const auto waitForBank=[&]() -> std::shared_ptr<const FileProfile> {
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while (bank.loading() && std::chrono::steady_clock::now()<end)
        {
            bank.poll();
            if (bank.loading()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return bank.picture();
    };
    const auto audioPath=root.getChildFile("44100.wav").getFullPathName();
    const auto secondPath=root.getChildFile("768000.wav").getFullPathName();
    paneState.setProperty(ReferenceBank::pathKey(0),audioPath,nullptr);
    paneState.setProperty(ReferenceBank::pathKey(7),secondPath,nullptr);
    paneState.setProperty("referenceSlot",7,nullptr);
    const auto restored=juce::ValueTree::fromXml(*paneState.createXml());
    if (ReferenceBank::selected(restored)!=7) return 16;
    bank.select(0,restored[ReferenceBank::pathKey(0)].toString());
    auto first=waitForBank();
    if (!first || first->sampleRate!=44100. || bank.poll()) return 17;
    bank.select(7,restored[ReferenceBank::pathKey(7)].toString());
    auto second=waitForBank();
    if (!second || second->sampleRate!=768000. || first==second) return 18;
    bank.select(0,audioPath);
    if (bank.loading() || bank.picture()!=first) return 19;
    bank.select(0,{});
    if (bank.loading() || bank.picture()) return 20;
    bank.select(7,secondPath);
    if (bank.loading() || bank.picture()!=second) return 21;
    for (int i=0;i<ReferenceBank::capacity;++i)
        for (int j=0;j<i;++j)
            if (ReferenceBank::pathKey(i)==ReferenceBank::pathKey(j)) return 22;
    root.deleteRecursively();
    std::cout<<"File profile frequency, stereo energy, absolute gain and named guide recall at all ten rates passed\n";
}
