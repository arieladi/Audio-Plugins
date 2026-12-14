#include "Worker.h"
#include "Layout.h"
#include "WorkspaceLayout.h"
#include "PaneDock.h"
#include "FileProfile.h"
#include "ReferenceControls.h"
#include "SpectrumSnapshot.h"
#include "ScopeSnapshot.h"
#include "ScopeWindow.h"
#include "ScopeTracePaint.h"
#include "ScopePeakOverviewJobs.h"
#include "ScopeWaveFile.h"
#include "ScopeDragFiles.h"
#include "SpectrogramImage.h"
#include "SpectrumDisplay.h"
#include "../Classic/ClassicFace.h"
#include <cmath>
#include <cstring>
#include <deque>
#include <tuple>

namespace adi::view
{
namespace
{
using Box=juce::Rectangle<int>;
const juce::Colour base {0xff1c1d21}, well {0xff15171b}, panel {0xff282a30}, edge {0xff41434a},
    ink {0xffd8dbe2}, muted {0xff9b9eaa}, accent {0xff69cdad};
void text(juce::Graphics& g,const juce::String& label,Box box,float height,juce::Colour colour,
          juce::Justification justify=juce::Justification::centredLeft)
{
    g.setColour(colour); g.setFont(juce::FontOptions(height));
    g.drawText(label,box,justify,true);
}
juce::String reading(float v,const char* units)
{
    return !std::isfinite(v) || v<=-160 ? juce::String::fromUTF8("−∞ ")+units : juce::String(v,1)+" "+units;
}
juce::String idText(std::uint64_t id) { return juce::String::toHexString(static_cast<juce::int64>(id)); }

juce::MemoryBlock encodeViewState(const juce::ValueTree& tree)
{
    juce::MemoryBlock bytes;
    saveWaveDocument(tree, bytes);
    return bytes;
}

juce::ValueTree parsePresetDocument(const juce::MemoryBlock& bytes)
{
    if (bytes.getSize() == 0)
        return {};
    auto tree = readWaveDocument(bytes.getData(), static_cast<int>(bytes.getSize()));
    if (tree.isValid())
        return tree;
    const auto xmlText = juce::String::fromUTF8(static_cast<const char*>(bytes.getData()),
                                                static_cast<int>(bytes.getSize()));
    if (const auto xml = juce::parseXML(xmlText))
        return juce::ValueTree::fromXml(*xml);
    return {};
}

bool isSessionRoutingProperty(const juce::Identifier& key)
{
    const auto name = key.toString();
    return name == "id"
        || name == "shown"
        || name == "name"
        || name == "colour"
        || name == "enabled"
        || name == "target"
        || name.startsWith("delay")
        || (name.startsWith("scopeChannels") && name != "scopeChannels0");
}

void stripSessionRoutingProperties(juce::ValueTree& root)
{
    for (int i = root.getNumProperties() - 1; i >= 0; --i)
    {
        const auto key = root.getPropertyName(i);
        if (isSessionRoutingProperty(key))
            root.removeProperty(key, nullptr);
    }
}

void stripVolatilePresetProperties(juce::ValueTree& node)
{
    if (node.hasType("View"))
        stripSessionRoutingProperties(node);
    if (node.hasType("Pane"))
    {
        node.removeProperty("id", nullptr);
        ScopeWaveAssets::attach(node, {});
    }
    for (int i = 0; i < node.getNumChildren(); ++i)
    {
        auto child = node.getChild(i);
        stripVolatilePresetProperties(child);
    }
}

std::span<const char> waveTrailer(const juce::MemoryBlock& bytes) noexcept
{
    if (bytes.getSize() < 9u)
        return {};
    const auto* data = static_cast<const char*>(bytes.getData());
    const auto len = juce::ByteOrder::littleEndianInt(data + 4);
    const auto meta = static_cast<std::size_t>(len) + 9u;
    if (len == 0u || meta >= bytes.getSize())
        return {};
    return { data + meta, bytes.getSize() - meta };
}

bool viewStatesEqual(const juce::MemoryBlock& a, const juce::MemoryBlock& b)
{
    if (a == b)
        return true;
    const auto trailerA = waveTrailer(a);
    const auto trailerB = waveTrailer(b);
    if (trailerA.size() != trailerB.size()
        || (!trailerA.empty() && std::memcmp(trailerA.data(), trailerB.data(), trailerA.size()) != 0))
        return false;
    auto treeA = parsePresetDocument(a);
    auto treeB = parsePresetDocument(b);
    if (!treeA.isValid() || !treeB.isValid())
        return false;
    stripVolatilePresetProperties(treeA);
    stripVolatilePresetProperties(treeB);
    return treeA.isEquivalentTo(treeB);
}

std::vector<adi::FactoryPreset> viewFactoryPresets()
{
    auto makeSingleScreen = [](const char* screenName, juce::ValueTree rootPane)
    {
        juce::ValueTree tree("View", { { "version", 1 }, { "id", "1" } });
        tree.setProperty("stereoScopes", true, nullptr);
        juce::ValueTree screenNode("Screen", { { "name", screenName } });
        screenNode.appendChild(std::move(rootPane), nullptr);
        tree.appendChild(screenNode, nullptr);
        tree.setProperty("active", 0, nullptr);
        tree.setProperty("strip", true, nullptr);
        return encodeViewState(tree);
    };

    return {
        { "Default", [] { return encodeViewState(initialState(false, 1)); } },
        { "Spectrum & Spectrogram", [=]
          {
              return makeSingleScreen("Spectrum", split(false, 0.55, pane("Spectrum"), pane("Spectrogram")));
          } },
        { "Loudness & Meters", [=]
          {
              return makeSingleScreen("Meters",
                  split(true, 0.62, pane("Loudness"), split(false, 0.55, pane("Level Meter"), pane("Phase"))));
          } },
        { "Mix & Compare", [=]
          {
              auto grid = pane("Layer Scope");
              grid.setProperty("scopeDisplay", "Grid", nullptr);
              return makeSingleScreen("Compare",
                  split(false, 0.52, split(true, 0.55, pane("Spectrum"), pane("Reference")), grid));
          } },
    };
}

class SendEditor final : public juce::AudioProcessorEditor,private juce::Timer
{
public:
    explicit SendEditor(Processor& processor) : AudioProcessorEditor(processor), p(processor)
    {
        name.setTextToShowWhenEmpty("Track name",muted);
        name.onReturnKey=[this]{p.edit([&](auto& s){s.setProperty("name",name.getText().trim(),nullptr);}); grabKeyboardFocus();};
        name.onFocusLost=[this]{if (name.getText()!=lastName) p.edit([&](auto& s){s.setProperty("name",name.getText().trim(),nullptr);});};
        on.onClick=[this]{p.edit([&](auto& s){s.setProperty("enabled",on.getToggleState(),nullptr);});};
        target.onChange=[this]
        {
            const int i=target.getSelectedId()-2;
            if (i < -1 || i>=static_cast<int>(choices.size())) return;
            p.edit([&](auto& s){s.setProperty("target",i<0?"":idText(choices[static_cast<std::size_t>(i)].info.projectId),nullptr);});
        };
        colour.onClick=[this]
        {
            juce::PopupMenu menu;
            static constexpr std::array<std::uint32_t,6> colours{0xff68d9bb,0xff65baff,0xffffb449,0xffde7cbe,0xffa4d46a,0xffd97070};
            const char* names[]={"Mint","Blue","Amber","Pink","Green","Red"};
            menu.addItem(1,"Use track colour",true,!p.settings().hasProperty("colour"));
            for (int i=0;i<6;++i) menu.addColouredItem(i+2,names[i],juce::Colour(colours[static_cast<std::size_t>(i)]));
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(colour),[self=juce::Component::SafePointer(this)](int choice)
            {
                if (self && choice>=1 && choice<=7) self->p.edit([&](auto& s)
                {
                    if (choice==1) s.removeProperty("colour",nullptr);
                    else s.setProperty("colour",idText(colours[static_cast<std::size_t>(choice-2)]),nullptr);
                });
            });
        };
        addAndMakeVisible(name); addAndMakeVisible(on); addAndMakeVisible(target); addAndMakeVisible(colour);
        setWantsKeyboardFocus(true); setSize(420,136); startTimerHz(10); timerCallback();
    }
    ~SendEditor() override { stopTimer(); p.setMeterVisible(false); }
    void resized() override
    {
        on.setBounds(getWidth()-65,2,60,26); name.setBounds(58,32,115,24); colour.setBounds(177,32,65,24);
        target.setBounds(58,62,184,24);
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(base); text(g,"ADI-View Send",{8,2,215,25},20,ink);
        text(g,"Name",{8,32,52,24},13,muted); text(g,"Target",{8,62,52,24},13,muted);
        const char* status[]={"Waiting for ADI-View","Different sample rate","Connected","Sending"};
        text(g,on.getToggleState()?status[static_cast<int>(p.connection())]:"Send off",{8,105,390,22},14,accent);
        auto meter=[&](const char* title,float linear,int y)
        {
            g.setColour(well); g.fillRect(257,y,155,7);
            const float db=juce::Decibels::gainToDecibels(linear,-90.f);
            g.setColour(accent); g.fillRect(257,y,juce::roundToInt(155.f*juce::jlimit(0.f,1.f,(db+60.f)/60.f)),8);
            text(g,title,{257,y-19,50,18},12,muted); text(g,reading(db,"dB"),{343,y-19,69,18},12,ink);
        };
        meter("Peak",p.peak(),50); meter("RMS",p.rms(),83);
    }
private:
    void timerCallback() override
    {
        const bool visible=isShowing() && (!getPeer() || !getPeer()->isMinimised());
        p.setMeterVisible(visible);
        if (!visible) return;
        const auto peakValue=p.peak(), rmsValue=p.rms();
        const auto link=p.connection();
        const auto revision=p.settingsVersion.load(std::memory_order_acquire);
        const bool dirty=peakValue!=lastPeak || rmsValue!=lastRms || lastLink!=link || lastRevision!=revision;
        lastPeak=peakValue; lastRms=rmsValue; lastLink=link; lastRevision=revision;
        auto s=p.settings();
        if (!name.hasKeyboardFocus(false))
        {
            auto actual=p.endpoint();
            auto display=juce::String::fromUTF8(actual.name.data());
            lastName=display;
            if (display!=name.getText()) name.setText(display,false);
        }
        on.setToggleState(bool(s["enabled"]),juce::dontSendNotification);
        if (!target.isPopupActive())
        {
            auto peers=p.destinations();
            auto same=[](const auto& a,const auto& b){return a.liveId==b.liveId && a.info.name==b.info.name;};
            if (!target.getNumItems() || !std::equal(peers.begin(),peers.end(),choices.begin(),choices.end(),same))
            {
                choices=std::move(peers);
                target.clear(juce::dontSendNotification); target.addItem("Automatic (master)",1);
                for (std::size_t i=0;i<choices.size();++i) target.addItem(juce::String::fromUTF8(choices[i].info.name.data()),static_cast<int>(i+2));
            }
            const auto saved=p.endpoint().targetId;
            int choice=saved?0:1;
            for (std::size_t i=0;i<choices.size();++i) if (choices[i].info.projectId==saved) choice=static_cast<int>(i+2);
            target.setTextWhenNothingSelected("Waiting for saved target");
            target.setSelectedId(choice,juce::dontSendNotification);
        }
        if (dirty) repaint();
    }
    Processor& p;
    unsigned lastRevision=~0u;
    float lastPeak=-1,lastRms=-1;
    LinkState lastLink=LinkState::waiting;
    juce::TextEditor name;
    juce::String lastName;
    juce::ToggleButton on {"On"};
    juce::ComboBox target;
    juce::TextButton colour {"Colour"};
    std::vector<FoundEndpoint> choices;
};

class SpectrumControls final : public juce::Component
{
public:
    SpectrumControls(SpectrumDisplay initial,std::function<void(SpectrumDisplay)> commit)
        : settings(initial),applySettings(std::move(commit))
    {
        const std::array<const char*,5> titles{"Low (Hz)","High (Hz)","Bottom (dB)","Top (dB)","Tilt (dB/oct)"};
        const std::array<double,5> values{settings.low,settings.high,settings.bottom,settings.top,settings.tilt};
        const std::array<double,5> low{5,1000,-140,-60,0},high{500,48000,-20,12,12};
        for (std::size_t i=0;i<sliders.size();++i)
        {
            auto& slider=sliders[i];
            labels[i].setText(titles[i],juce::dontSendNotification);
            slider.setName(titles[i]); slider.setSliderStyle(juce::Slider::LinearHorizontal);
            slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,64,23);
            slider.setRange(low[i],high[i],i<2?1.:.1);
            if (i<2) slider.setSkewFactorFromMidPoint(std::sqrt(low[i]*high[i]));
            slider.setValue(values[i],juce::dontSendNotification);
            addAndMakeVisible(labels[i]); addAndMakeVisible(slider);
        }
        apply.onClick=[this]
        {
            settings.low=sliders[0].getValue(); settings.high=sliders[1].getValue();
            settings.top=sliders[3].getValue(); settings.bottom=std::min(settings.top-1.,sliders[2].getValue());
            settings.tilt=sliders[4].getValue();
            applySettings(settings);
            if (auto* callout=findParentComponentOfClass<juce::CallOutBox>()) callout->dismiss();
        };
        addAndMakeVisible(apply); setSize(338,190);
    }
    void resized() override
    {
        auto box=getLocalBounds().reduced(8);
        for (std::size_t i=0;i<sliders.size();++i)
        {
            auto line=box.removeFromTop(28);
            labels[i].setBounds(line.removeFromLeft(88)); sliders[i].setBounds(line);
        }
        apply.setBounds(box.removeFromBottom(27).removeFromRight(74));
    }
private:
    SpectrumDisplay settings;
    std::function<void(SpectrumDisplay)> applySettings;
    std::array<juce::Slider,5> sliders;
    std::array<juce::Label,5> labels;
    juce::TextButton apply{"Apply"};
};

class SpectrogramControls final : public juce::Component
{
public:
    SpectrogramControls(SpectrogramDisplay initial,std::function<void(SpectrogramDisplay)> commit)
        : settings(initial),applySettings(std::move(commit))
    {
        const std::array<const char*,4> titles{"Low (Hz)","High (Hz)","Floor (dB)","Ceiling (dB)"};
        const std::array<double,4> values{settings.lowHz,settings.highHz,settings.floorDb,settings.ceilingDb};
        const std::array<double,4> low{5,100,-140,-60},high{10000,48000,-20,12};
        for (std::size_t i=0;i<sliders.size();++i)
        {
            auto& slider=sliders[i];
            labels[i].setText(titles[i],juce::dontSendNotification);
            slider.setName(titles[i]); slider.setSliderStyle(juce::Slider::LinearHorizontal);
            slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,64,23);
            slider.setRange(low[i],high[i],i<2?1.:.5);
            if (i<2) slider.setSkewFactorFromMidPoint(std::sqrt(low[i]*high[i]));
            slider.setValue(values[i],juce::dontSendNotification);
            addAndMakeVisible(labels[i]); addAndMakeVisible(slider);
        }
        apply.onClick=[this]
        {
            settings.lowHz=sliders[0].getValue();
            settings.highHz=std::max(settings.lowHz*1.25,sliders[1].getValue());
            settings.ceilingDb=sliders[3].getValue();
            settings.floorDb=std::min(settings.ceilingDb-6.,sliders[2].getValue());
            applySettings(settings);
            if (auto* callout=findParentComponentOfClass<juce::CallOutBox>()) callout->dismiss();
        };
        addAndMakeVisible(apply); setSize(338,162);
    }
    void resized() override
    {
        auto box=getLocalBounds().reduced(8);
        for (std::size_t i=0;i<sliders.size();++i)
        {
            auto line=box.removeFromTop(28);
            labels[i].setBounds(line.removeFromLeft(88)); sliders[i].setBounds(line);
        }
        apply.setBounds(box.removeFromBottom(27).removeFromRight(74));
    }
private:
    SpectrogramDisplay settings;
    std::function<void(SpectrogramDisplay)> applySettings;
    std::array<juce::Slider,4> sliders;
    std::array<juce::Label,4> labels;
    juce::TextButton apply{"Apply"};
};

bool hasAnalysisBand(const juce::String& type) {
    return type=="Spectrum" || type=="Waveform" || type=="Phase" || type=="Third-Octave Bars" ||
           type=="Spectrogram" || type=="Level Meter" || type=="Loudness" || type=="Classic Scope";
}
AnalysisBand readAnalysisBand(const juce::ValueTree& pane) {
    if (!hasAnalysisBand(pane["viewer"].toString())) return {};
    const double low=pane.getProperty("analysisLowCut",0.);
    const double high=pane.getProperty("analysisHighCut",0.);
    if ((low!=0. && !(low>=20. && low<=2000.)) || (high!=0. && !(high>=200. && high<=20000.)) ||
        (low>0. && high>0. && high-low<1.)) return {};
    return {low,high};
}
struct Tile {
    Box area; juce::String id,type,scopeDisplay; bool sourceRows; SpectrumDisplay spectrum; SpectrogramDisplay spectrogram; bool held = false; int meterWeighting = 0; juce::String scopeSourceName; ScopeAcquisition acquisition; bool splitChannels=false; ScopeLine line=ScopeLine::Smooth; bool showScopePeaks=true; bool scopeFrequencyColour=false; AnalysisBand band;
    SpectrumRequest spectrumRequest() const noexcept { return {spectrum.acquisition(),band,spectrum.high>adiview::spectrumDisplayUpperHz}; }
    bool customSpectrum() const noexcept { return type=="Spectrum" && !held && !spectrum.acquisition().isDefault(); }
    SpectrogramRequest spectrogramRequest() const noexcept { return {spectrogram.acquisition(),band}; }
    bool customSpectrogram() const noexcept { return type=="Spectrogram" && !held && !spectrogram.acquisition().isDefault(); }
};
Box referencePlot(const Tile& tile)
{
    auto plot=tile.area.withTrimmedTop(31).reduced(6,5);
    plot.removeFromBottom(ReferenceBar::preferredHeight(plot.getWidth())+3);
    return plot.withTrimmedTop(19);
}
struct Divider { Box area,full; juce::String path; bool horizontal; };
void arrange(const juce::ValueTree& node,Box area,juce::String path,std::vector<Tile>& tiles,std::vector<Divider>& dividers,
             std::span<const SplitLimits> limits,std::size_t& nextLimit)
{
    if (node.hasType("Pane"))
    {
        tiles.push_back({area,node["id"].toString(),node["viewer"].toString(),
                         node.getProperty("scopeDisplay","Overlay").toString(),bool(node["sourceRows"]),SpectrumDisplay::read(node),SpectrogramDisplay::read(node),
                         (node["viewer"].toString()=="Spectrum" && node.hasProperty("spectrumHold")) ||
                         (node["viewer"].toString()=="Spectrogram" && node.hasProperty("spectrogramFreeze")) ||
                         (node["viewer"].toString()=="Layer Scope" && node.hasProperty("scopeFreeze")),
                         std::clamp(int(node.getProperty("meterWeighting",0)),0,3),node["scopeSourceName"].toString(),ScopeAcquisition::read(node),bool(node["splitScopeChannels"]),
                         static_cast<ScopeLine>(std::clamp(int(node.getProperty("scopeLine",2)),0,5)),bool(node.getProperty("scopePeakMarks",true)),bool(node.getProperty("scopeFrequencyColour",false)),readAnalysisBand(node)});
        return;
    }
    const bool h=node["horizontal"];
    auto first=area,second=area;
    const int length=h?area.getWidth():area.getHeight();
    const int position=nextLimit<limits.size()?splitPosition(node,length,limits[nextLimit++]):splitPosition(node,length);
    const auto a=h?second.removeFromLeft(position):second.removeFromTop(position);
    const auto bar=h?second.removeFromLeft(paneGap):second.removeFromTop(paneGap);
    dividers.push_back({bar,first,path,h});
    arrange(node.getChild(0),a,path+"0",tiles,dividers,limits,nextLimit);
    arrange(node.getChild(1),second,path+"1",tiles,dividers,limits,nextLimit);
}
std::uint32_t analysisFor(const juce::String& type)
{
    if (type=="Reference" || type=="Spectrum") return adiview::Spectrum;
    if (type=="Classic Scope") return classicScopeDemand;
    if (type=="Layer Scope") return adiview::Scope;
    if (type=="Spectrogram") return adiview::Spectrogram;
    if (type=="Waveform") return adiview::Waveform;
    if (type=="Third-Octave Bars") return adiview::Bars;
    if (type=="Phase") return adiview::Phase;
    if (type=="Loudness") return adiview::LoudnessHistory;
    return adiview::Levels;
}

class ScreenTab final : public juce::TextButton
{
public:
    std::function<void()> openMenu;
    std::function<void(juce::Point<int>)> drop;
    void mouseDown(const juce::MouseEvent& event) override
    {
        popup=event.mods.isPopupMenu();
        if (!popup) juce::TextButton::mouseDown(event);
    }
    void mouseUp(const juce::MouseEvent& event) override
    {
        if (popup) { popup=false; openMenu(); return; }
        juce::TextButton::mouseUp(event);
        if (event.mouseWasDraggedSinceMouseDown()) drop(event.getScreenPosition());
    }
private:
    bool popup=false;
};

class ViewEditor final : public juce::AudioProcessorEditor, private juce::Timer, public juce::FileDragAndDropTarget
{
public:
    explicit ViewEditor(Processor& processor) : AudioProcessorEditor(processor), p(processor)
    {
        setWantsKeyboardFocus(true);
        for (auto* control:{&editMode,&sources,&layoutMenu,&strip,&undo,&redo}) addAndMakeVisible(*control);
        addAndMakeVisible(presetBar);
        if (p.presetSessionInvalidated.exchange(false, std::memory_order_acquire))
            p.presetSession = {};
        presetBar.configure({
            p.getName(),
            p.effectivePresetDirectory(),
            ".adipreset",
            adi::PresetStore::defaultMaxFileBytes,
            &p.presetSession,
            viewFactoryPresets(),
            [this] { return capturePresetState(); },
            [this](const juce::MemoryBlock& bytes) { return applyPresetState(bytes); },
            viewStatesEqual,
            [this] { return static_cast<std::uint64_t>(p.settingsVersion.load(std::memory_order_acquire)); }
        });
        editMode.setClickingTogglesState(true);
        editMode.onClick=[this]{placeMeterButtons(); repaint();};
        sources.onClick=[this]{showSources();};
        layoutMenu.onClick=[this]{showLayoutMenu();};
        strip.onClick=[this]{change([](auto& s){s.setProperty("strip",!bool(s["strip"]),nullptr);});};
        undo.onClick=[this]{step(undoStack,redoStack);};
        redo.onClick=[this]{step(redoStack,undoStack);};
        setResizable(true,true); setResizeLimits(960,560,4096,2560);
        setSize(1280,760); rebuild(); startTimerHz(30);
    }
    ~ViewEditor() override { stopTimer(); peakJobs.reset(); p.referenceMonitor.requestMeterWeights(0); clearMeterSolo(); endSweep(); hideReference(); worker.reset(); }
    bool isInterestedInFileDrag(const juce::StringArray& files) override
    {
        return files.size()==1 && juce::File(files[0]).hasFileExtension("wav;aif;aiff;flac;ogg;mp3;adiguide")
            && std::any_of(tiles.begin(),tiles.end(),[](const auto& tile){return tile.type=="Reference";});
    }
    void filesDropped(const juce::StringArray& files,int x,int y) override
    {
        if(!isInterestedInFileDrag(files)) return;
        for(const auto& tile:tiles)
            if(tile.type=="Reference" && tile.area.contains(x,y))
            {
                const auto node=findPane(screen,tile.id);
                int slot=ReferenceBank::selected(node);
                if(const auto found=referenceBars.find(tile.id);found!=referenceBars.end())
                {
                    const auto position=found->second->getLocalPoint(this,juce::Point<int>(x,y));
                    const auto targetSlot=found->second->slotAt(position);
                    if(targetSlot>=0)slot=targetSlot;
                }
                setReferenceFile(tile.id,slot,juce::File(files[0]),true);
                return;
            }
    }
    void resized() override
    {
        auto header=getLocalBounds().removeFromTop(44).reduced(10,7);
        redo.setBounds(header.removeFromRight(48)); undo.setBounds(header.removeFromRight(48));
        header.removeFromRight(8); layoutMenu.setBounds(header.removeFromRight(68));
        strip.setBounds(header.removeFromRight(70)); sources.setBounds(header.removeFromRight(68));
        editMode.setBounds(header.removeFromRight(74));
        header.removeFromLeft(155);
        header.removeFromRight(8);
        presetBar.setBounds(header.removeFromLeft(std::min(240, std::max(0, header.getWidth()))));
        auto bar=Box(10,48,getWidth()-20,30);
        const int count=static_cast<int>(tabs.size());
        for (auto& b:tabs) { b->setBounds(bar.removeFromLeft(std::min(112,std::max(1,(getWidth()-20)/std::max(1,count)))-1)); bar.removeFromLeft(1); }
        endSweep();
        tiles.clear(); dividers.clear(); spectrumColumns.clear();
        if (screen.isValid())
        {
            Box area=getLocalBounds().reduced(10,0).withTrimmedTop(87).withTrimmedBottom(bool(current["strip"])?42:10);
            std::size_t nextLimit=0;
            arrange(screen.getChild(0),area,{},tiles,dividers,splitLimits,nextLimit);
        }
        updateFrozenPlots();
        std::erase_if(spectrumPeakHolds,[this](const auto& entry) {
            return std::none_of(tiles.begin(),tiles.end(),[&](const auto& tile) {
                return tile.type=="Spectrum" && !tile.held && tile.spectrum.peakHold && tile.id==entry.first;
            });
        });
        for (const auto& tile:tiles) {
            if (tile.type!="Spectrum" || tile.held || !tile.spectrum.peakHold) continue;
            auto& state=spectrumPeakHolds[tile.id];
            const auto req=tile.spectrumRequest();
            if (state.key!=req) { state.key=req; state.hold.clear(); }
        }
        std::erase_if(spectrograms,[this](const auto& entry) {
            return std::none_of(tiles.begin(),tiles.end(),[&](const auto& tile) {
                return tile.type=="Spectrogram" && tile.id.toStdString()==entry.first;
            });
        });
        std::erase_if(rowOffsets,[this](const auto& entry) {
            return std::none_of(tiles.begin(),tiles.end(),[&](const auto& tile) {
                return tile.sourceRows && tile.id.toStdString()==entry.first;
            });
        });
        placeClassic();
        placeMeterButtons();
        placeReferenceBars();
        repaint();
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(base); text(g,"ADI-View",{14,6,145,33},24,ink);
        for (auto& tile:tiles)
        {
            if (!g.clipRegionIntersects(tile.area)) continue;
            const auto beforeScope=scopePaintSerial;
            const juce::ScopeGuard releaseMissingScope{[&] {
                if (tile.type=="Layer Scope" && peakJobs && beforeScope==scopePaintSerial) peakJobs->endPane(tile.id,0);
            }};
            juce::Graphics::ScopedSaveState save(g); g.reduceClipRegion(tile.area);
            g.setColour(well); g.fillRect(tile.area);
            g.setColour(panel); g.fillRect(tile.area.withHeight(28));
            auto title=tile.type;
            if (tile.held) title+=(tile.type=="Spectrum" ? " (held)" : " (frozen)");
            if (tile.type=="Classic Scope" && tile.scopeSourceName.isNotEmpty()) title+="  "+tile.scopeSourceName;
            auto titleBox=tile.area.withHeight(28).reduced(9,0);
            if (tile.held && tile.type=="Layer Scope" && !editMode.getToggleState() &&
                hasDraggableAudio(tile)) {
                const auto handle=dragHandle(tile);
                titleBox.setRight(std::max(titleBox.getX(),handle.getX()-3));
                text(g,"Drag WAV",handle,12,accent,juce::Justification::centred);
            }
            text(g,title,titleBox,14,ink);
            if (editMode.getToggleState()) text(g,"•••",tile.area.withHeight(28).reduced(9,0),16,accent,juce::Justification::centredRight);
            auto plot=tile.area.withTrimmedTop(31).reduced(6,5);
            if (tile.type=="Reference")
            {
                plot.removeFromBottom(ReferenceBar::preferredHeight(plot.getWidth())+3);
                auto title=plot.removeFromTop(19);
                drawPlot(g,"Spectrum",plot);
                drawReference(g,tile.id,plot,title);
            }
            else if (tile.type=="Spectrogram")
            {
                if (auto* snap=localPicture(layersFor(tile)))
                {
                    auto& display=spectrograms[tile.id.toStdString()];
                    display.paint(g,plot,*snap,tile.spectrogram,getMouseXYRelative());
                }
                else if (tile.held) text(g,"Saved spectrogram unavailable",plot,13,muted);
            }
            else if (tile.type=="Layer Scope")
            {
                const auto* capture=layersFor(tile);
                if (tile.held && !capture) text(g,"Saved scope unavailable",plot,13,muted);
                else if (!tile.held && detectsAudioPitch(tile.acquisition.duration) &&
                         (!last || last->pitchHz(tile.acquisition)<=0.))
                    text(g,"No pitch",plot,13,muted);
                else if (!tile.held && tile.acquisition.duration==ScopeDuration::midi && (!last || last->scopeMidiNote<0))
                    text(g,"Waiting for a MIDI note",plot,13,muted);
                else if (!tile.held && followsTempo(tile.acquisition.duration) && (!last || !last->hasMusicalClock))
                    text(g,"Waiting for host tempo and song position",plot,13,muted);
                else if (!tile.held && tile.acquisition.grid && capture && !capture->empty() &&
                         std::none_of(capture->begin(),capture->end(),hasScope))
                    text(g,followsTempo(tile.acquisition.duration) ? "Waiting for the next grid line" : "Waiting for the next cycle",plot,13,muted);
                else if (!tile.held && !tile.acquisition.ordinary() && (!capture || capture->empty()))
                    text(g,tile.acquisition.mix==ScopeMix::layers ? "Waiting for audio" : "Waiting for an aligned Send",plot,13,muted);
                else drawPlot(g,tile.type,plot,tile.scopeDisplay,{},tile.held || !tile.acquisition.ordinary() ? capture : nullptr,
                              true,tile.held ? &frozenPlots.at(tile.id).window : nullptr,0,tile.splitChannels,tile.line,
                              tile.held ? frozenPlots.at(tile.id).audio.get() : nullptr,tile.showScopePeaks,tile.id,tile.scopeFrequencyColour);
            }
            else if (tile.sourceRows && (tile.type=="Loudness" || tile.type=="Level Meter"))
            {
                const auto* layers=layersFor(tile);
                paintSourceRows(g,plot,layers ? std::span<const LayerPicture>(*layers) : std::span<const LayerPicture>{},
                                tile.type=="Loudness",rowOffsets[tile.id.toStdString()],tile.meterWeighting);
            }
            else if (tile.type=="Spectrum")
            {
                const auto holdIt=!tile.held && tile.spectrum.peakHold ? spectrumPeakHolds.find(tile.id) : spectrumPeakHolds.end();
                const auto* holdPtr=holdIt!=spectrumPeakHolds.end() ? &holdIt->second.hold : nullptr;
                if (tile.held && !layersFor(tile)) text(g,"Saved spectrum unavailable",plot,13,muted);
                else drawPlot(g,tile.type,plot,{},tile.spectrum,tile.held || tile.band.enabled() || tile.customSpectrum() ? layersFor(tile) : nullptr,
                              true,nullptr,0,false,ScopeLine::Smooth,nullptr,true,{},false,holdPtr);
                if (sweep && sweep->id == tile.id)
                {
                    const double halfWidth = SpectrumListen::bandwidth(sweepWidth) * .5;
                    const auto edgeX = [&](double hz) {
                        return plot.getX() + juce::roundToInt(plot.getWidth() * std::clamp(
                            tile.spectrum.position(hz, sweep->upper), 0., 1.));
                    };
                    const int lo = edgeX(sweep->hz * std::exp2(-halfWidth));
                    const int hi = edgeX(sweep->hz * std::exp2(halfWidth));
                    const juce::Colour onAir {0xffff9a8f};
                    g.setColour(onAir.withAlpha(.13f));
                    g.fillRect(lo, plot.getY(), std::max(1, hi-lo), plot.getHeight());
                    g.setColour(onAir);
                    g.drawVerticalLine(edgeX(sweep->hz), static_cast<float>(plot.getY()), static_cast<float>(plot.getBottom()));
                    text(g, "Listening  " + juce::String(sweep->hz) + " Hz   " +
                         juce::String(2. * halfWidth, 2) + " oct", plot.withHeight(24).reduced(8, 0),
                         13, onAir, juce::Justification::centredRight);
                }
            }
            else if (tile.type=="Level Meter")
                drawPlot(g,tile.type,plot,{},{},tile.band.enabled()?layersFor(tile):nullptr,true,nullptr,tile.meterWeighting);
            else if (tile.type!="Classic Scope") drawPlot(g,tile.type,plot,{},{},tile.band.enabled() ? layersFor(tile) : nullptr);
        }
        if (bool(current["strip"]) && g.clipRegionIntersects(getLocalBounds().removeFromBottom(36)))
        {
            auto b=getLocalBounds().removeFromBottom(36).reduced(14,3);
            const auto* snap=localPicture(last ? &last->layers : nullptr);
            juce::String values;
            if (snap)
            {
                const float plr=snap->integratedLufs>-199.f && snap->truePeakDb>-199.f
                    ? snap->truePeakDb-snap->integratedLufs : -200.f;
                values="I  "+reading(snap->integratedLufs,"LUFS")+"    S  "+reading(snap->shortTermLufs,"LUFS")
                    +"    M  "+reading(snap->momentaryLufs,"LUFS")+"    TP  "+reading(snap->truePeakDb,"dBTP")
                    +"    Range  "+(snap->loudnessRange>=0 ? reading(snap->loudnessRange,"LU") : juce::String::fromUTF8("\xe2\x80\x94"))
                    +"    PLR  "+(plr>-199.f ? reading(plr,"dB") : juce::String::fromUTF8("\xe2\x80\x94"))
                    +"    Correlation  "+juce::String(snap->correlation,2);
            }
            else values="Waiting for audio";
            text(g,values,b,13,muted);
        }
    }
    void mouseMove(const juce::MouseEvent& event) override
    {
        Box next;
        for (const auto& tile:tiles)
            if (((tile.type=="Spectrum" && tile.spectrum.cursor) || ((tile.type=="Layer Scope" || tile.type=="Spectrogram") && tile.held)) &&
                tile.area.contains(event.getPosition())) {next=tile.area; break;}
        if (!cursorArea.isEmpty() && cursorArea!=next) repaint(cursorArea);
        if (!next.isEmpty()) repaint(next);
        cursorArea=next;
    }
    void mouseExit(const juce::MouseEvent&) override
    {
        if (!cursorArea.isEmpty()) repaint(cursorArea);
        cursorArea={};
    }
    void mouseDown(const juce::MouseEvent& event) override
    {
        endSweep();
        cancelFileDrag();
        dragged.clear(); setDockOutline({}); resizing.reset(); scopePan.reset();
        const auto pos=event.getPosition();
        if (!event.mods.isPopupMenu())
            for (const auto& tile:tiles)
            {
                if (tile.held && tile.type=="Layer Scope" && event.mods.isLeftButtonDown() &&
                    !editMode.getToggleState() && dragHandle(tile).contains(pos) && hasDraggableAudio(tile)) {
                    grabKeyboardFocus();
                    fileDragId=tile.id;
                    return;
                }
                const auto spectrumPlot = tile.area.withTrimmedTop(31).reduced(6,5);
                if (tile.type == "Spectrum" && event.mods.isCommandDown() && event.mods.isLeftButtonDown()
                    && spectrumPlot.contains(pos) && p.sampleRate() > 0. && !p.isNonRealtime())
                {
                    const double upper = std::min(tile.spectrum.high, .5 * p.sampleRate());
                    if (upper <= tile.spectrum.low) return;
                    grabKeyboardFocus();
                    sweep = SweepGesture { tile.id, spectrumPlot, tile.spectrum, upper, 0, p.settingsVersion.load() };
                    moveSweep(pos.x);
                    return;
                }
                if (tile.type=="Layer Scope" && tile.held && tile.area.withTrimmedTop(31).reduced(6,5).contains(pos))
                {
                    if (const auto entry=frozenPlots.find(tile.id);entry!=frozenPlots.end() && entry->second.layers)
                        scopePan=ScopePan{tile.id,entry->second.window.panOrigin(),scopeLaneWidth(tile,entry->second.layers->size())};
                    return;
                }
                if (tile.type!="Reference") continue;
                const auto plot=referencePlot(tile);
                if (!plot.contains(pos)) continue;
                const auto node=findPane(screen,tile.id);
                const auto opts=readMonitor(node);
                if (!opts.band) continue;
                const auto x=[&](int hz){return plot.getX()+plot.getWidth()*std::log(hz/20.)/referenceSpan();};
                const auto dl=std::abs(pos.x-x(opts.low)), dh=std::abs(pos.x-x(opts.high));
                if (std::min(dl,dh)>8.) continue;
                bandDrag=BandDrag{tile.id,plot,dl<=dh,opts,p.settingsVersion.load()};
                monitor(node,p.monitorPane==tile.id && p.fileAudition.hearing());
                grabKeyboardFocus();
                return;
            }
        if (!editMode.getToggleState() && !event.mods.isPopupMenu()) return;
        const auto position=event.getPosition();
        for (const auto& d:dividers) if (d.area.contains(position) && editMode.getToggleState()) { grabKeyboardFocus(); resizing=d; dragVersion=p.settingsVersion.load(); return; }
        for (const auto& tile:tiles) if (tile.area.contains(position))
        {
            if (event.mods.isPopupMenu() || (tile.area.withHeight(28).contains(position) && position.x>tile.area.getRight()-30))
                paneMenu(tile,event.getScreenPosition());
            else if (tile.area.withHeight(28).contains(position)) { grabKeyboardFocus(); dragged=tile.id; dragVersion=p.settingsVersion.load(); }
            return;
        }
    }
    void mouseWheelMove(const juce::MouseEvent& event,const juce::MouseWheelDetails& wheel) override
    {
        if (wheel.deltaY==0) return;
        if (sweep)
        {
            if (!sweepHeld(event.mods)) { endSweep(); return; }
            sweepWidth = std::clamp(sweepWidth + (wheel.deltaY > 0 ? 10 : -10), 1, SpectrumListen::maximumWidth);
            moveSweep(event.x);
            return;
        }
        for (const auto& tile:tiles)
        {
            const auto plot=tile.area.withTrimmedTop(31).reduced(6,5);
            if (tile.type!="Layer Scope" || !tile.held || !plot.contains(event.getPosition())) continue;
            auto entry=frozenPlots.find(tile.id);
            if (entry==frozenPlots.end() || !entry->second.layers) return;
            const double width=scopeLaneWidth(tile,entry->second.layers->size());
            const auto x=std::fmod(event.x-plot.getX(),width)/width;
            double minimumColumns=8.;
            if (entry->second.audio && !entry->second.layers->empty()) {
                const auto& layer=entry->second.layers->front();
                if (hasScope(layer)) {
                    const auto full=scopeAudioRange(layer.picture->scope,{});
                    if (!full.empty()) minimumColumns=std::min(8.,8.*ScopeWindow::columns/(double(static_cast<std::uint64_t>(full.end)-static_cast<std::uint64_t>(full.first))));
                }
            }
            entry->second.window.zoom(wheel.deltaY>0,x,minimumColumns);
            repaint(tile.area);
            return;
        }
        if (!last) return;
        for (const auto& tile:tiles)
            if (tile.sourceRows && (tile.type=="Loudness" || tile.type=="Level Meter") && tile.area.contains(event.getPosition()))
            {
                auto& offset=rowOffsets[tile.id.toStdString()];
                const auto plot=tile.area.withTrimmedTop(31).reduced(6,5);
                const int step=wheel.deltaY>0 ? -1 : 1;
                const int shown=std::max(1,(plot.getHeight()-19)/sourceRowHeight(tile.type=="Loudness",plot.getWidth()));
                offset=juce::jlimit(0,std::max(0,int(last->layers.size())-shown),offset+step);
                repaint(tile.area);
                break;
            }
    }
    void mouseUp(const juce::MouseEvent& event) override
    {
        if (fileDragId.isNotEmpty()) {cancelFileDrag();return;}
        if (sweep) { endSweep(); return; }
        if (scopePan) { scopePan.reset(); return; }
        if (bandDrag)
        {
            const auto gesture=*bandDrag;
            bandDrag.reset();
            if (p.settingsVersion.load()==gesture.version)
                change([&](auto& document)
                {
                    auto n=findPane(active(document),gesture.id);
                    if (!n.isValid() || n["viewer"].toString()!="Reference")return;
                    const auto saved=readMonitor(n);
                    if (saved.low==gesture.options.low && saved.high==gesture.options.high) return;
                    n.setProperty("listenLowHz",gesture.options.low,nullptr);
                    n.setProperty("listenHighHz",gesture.options.high,nullptr);
                });
            referenceLayoutChanged=true;
            repaint();
            return;
        }
        if (resizing && dragVersion==p.settingsVersion.load())
        {
            const auto d=*resizing; resizing.reset();
            const auto pos=event.getPosition();
            change([&](auto& state){
                auto n=active(state).getChild(0);
                for (auto c:d.path) n=n.getChild(c=='0'?0:1);
                setSplitPosition(n,d.horizontal?d.full.getWidth():d.full.getHeight(),
                                   d.horizontal?pos.x-d.full.getX():pos.y-d.full.getY());
            });
        }
        if (dragged.isNotEmpty() && event.mouseWasDraggedSinceMouseDown() && dragVersion==p.settingsVersion.load())
            for (const auto& tile:tiles) if (tile.area.contains(event.getPosition()) && tile.id!=dragged)
            {
                const auto source=dragged,target=tile.id;
                const auto at=dockAt(tile.area,event.getPosition());
                change([&](auto& state){dockPane(active(state),source,target,at);});
                break;
            }
        setDockOutline({});
        dragged.clear();
    }
    void mouseDrag(const juce::MouseEvent& event) override
    {
        if (fileDragId.isNotEmpty()) {
            if (!fileDragCanceled && event.getDistanceFromDragStart()>=5) dragScopeFiles();
            return;
        }
        if (sweep)
        {
            if (sweepHeld(event.mods)) moveSweep(event.x); else endSweep();
            return;
        }
        if (scopePan)
        {
            if (const auto entry=frozenPlots.find(scopePan->id);entry!=frozenPlots.end())
            {
                entry->second.window.pan(scopePan->start,event.getDistanceFromDragStartX()/scopePan->width);
                if (const auto tile=std::find_if(tiles.begin(),tiles.end(),[&](const auto& t){return t.id==scopePan->id;});
                    tile!=tiles.end()) repaint(tile->area);
            }
            return;
        }
        if (bandDrag)
        {
            if (bandDrag->version!=p.settingsVersion.load()) { cancelBandDrag();return; }
            const auto& plot=bandDrag->area;
            const auto fraction=std::clamp(double(event.x-plot.getX())/std::max(1,plot.getWidth()),0.,1.);
            const int hz=std::clamp(static_cast<int>(std::lround(20.*std::exp(fraction*referenceSpan()))),20,20000);
            auto& opts=bandDrag->options;
            if (bandDrag->lower)opts.low=std::min(hz,static_cast<int>(std::floor(opts.high/1.01)));
            else opts.high=std::max(hz,static_cast<int>(std::ceil(opts.low*1.01)));
            p.referenceMonitor.configure(opts);
            repaint(plot);
            return;
        }
        if (dragged.isNotEmpty() && event.mouseWasDraggedSinceMouseDown()) {
            Box next;
            if (dragVersion==p.settingsVersion.load())
                for (const auto& tile:tiles) if (tile.id!=dragged && tile.area.contains(event.getPosition())) {
                    next=dockPreview(tile.area,dockAt(tile.area,event.getPosition())); break;
                }
            setDockOutline(next);
            return;
        }
        if (!resizing || dragVersion!=p.settingsVersion.load()) return;
        auto d=*resizing; const auto pos=event.getPosition();
        auto n=screen.getChild(0);
        for (auto c:d.path) n=n.getChild(c=='0'?0:1);
        setSplitPosition(n,d.horizontal?d.full.getWidth():d.full.getHeight(),
                           d.horizontal?pos.x-d.full.getX():pos.y-d.full.getY());
        resized();
    }
    bool keyPressed(const juce::KeyPress& key) override
    {
        if (fileDragId.isNotEmpty() && key==juce::KeyPress::escapeKey) {cancelFileDrag();return true;}
        if (resizing && key==juce::KeyPress::escapeKey) {
            resizing.reset(); current=p.settings(); screen=active(current); resized(); return true;
        }
        if (dragged.isNotEmpty() && key==juce::KeyPress::escapeKey) {dragged.clear();setDockOutline({});return true;}
        if (sweep && key==juce::KeyPress::escapeKey) { endSweep(); return true; }
        if (bandDrag && key==juce::KeyPress::escapeKey) { cancelBandDrag(); return true; }
        return juce::AudioProcessorEditor::keyPressed(key);
    }
    void focusLost(FocusChangeType reason) override
    {
        cancelFileDrag();
        endSweep();
        dragged.clear(); setDockOutline({});
        juce::AudioProcessorEditor::focusLost(reason);
    }
    void modifierKeysChanged(const juce::ModifierKeys& modifiers) override
    {
        if (sweep && !sweepHeld(modifiers)) endSweep();
        juce::AudioProcessorEditor::modifierKeysChanged(modifiers);
    }
private:
    struct SweepGesture { juce::String id; Box plot; SpectrumDisplay display; double upper; int hz; unsigned version; };
    std::optional<SweepGesture> sweep;
    int sweepWidth = SpectrumListen::defaultWidth;
    bool sweepHeld(const juce::ModifierKeys& mods) const noexcept
    {
        return mods.isCommandDown() && mods.isLeftButtonDown() && !p.isNonRealtime()
               && sweep && sweep->version == p.settingsVersion.load();
    }
    void moveSweep(int x)
    {
        const double fraction = std::clamp(double(x - sweep->plot.getX()) / std::max(1, sweep->plot.getWidth()), 0., 1.);
        sweep->hz = std::clamp(juce::roundToInt(sweep->display.at(fraction, sweep->upper)), 20, 48000);
        p.referenceMonitor.listenTo(sweep->hz, sweepWidth);
        repaint(sweep->plot);
    }
    void endSweep()
    {
        if (!sweep) return;
        p.referenceMonitor.releaseListen();
        repaint(sweep->plot);
        sweep.reset();
    }
    struct BandDrag {juce::String id; Box area; bool lower; MonitorOptions options; unsigned version;};
    std::optional<BandDrag> bandDrag;
    MonitorOptions readMonitor(const juce::ValueTree& node) const
    {
        MonitorOptions options;
        if(p.monitorPane==node["id"].toString())p.referenceMonitor.readSelection(options);
        options.low=int(node.getProperty("listenLowHz",2000));
        options.high=int(node.getProperty("listenHighHz",5000));
        options.constrain();
        return options;
    }
    double referenceSpan() const noexcept
    {
        const double hz=p.sampleRate();
        return std::log((hz>=44100.?std::min(24000.,hz*.5):24000.)/20.);
    }
    void cancelBandDrag()
    {
        if (bandDrag && p.monitorPane==bandDrag->id)
        {
            auto paneState=findPane(active(p.settings()),bandDrag->id);
            p.referenceMonitor.configure(paneState.isValid()?readMonitor(paneState):MonitorOptions{});
        }
        bandDrag.reset();
        repaint();
    }
    struct UndoEntry
    {
        juce::ValueTree state;
        adi::PresetSession preset;
    };
    using History=std::deque<UndoEntry>;
    static juce::ValueTree active(juce::ValueTree s) { return s.getChild(int(s["active"])); }
    void syncPresetBar(bool force = false)
    {
        if (p.presetSessionInvalidated.exchange(false, std::memory_order_acquire))
        {
            p.presetSession = {};
            force = true;
        }
        presetBar.sync(force);
    }
    juce::MemoryBlock capturePresetState() const
    {
        auto tree = p.settings();
        stripSessionRoutingProperties(tree);
        tree.setProperty("id", "1", nullptr);
        return encodeViewState(tree);
    }
    bool applyPresetState(const juce::MemoryBlock& bytes)
    {
        auto parsed = parsePresetDocument(bytes);
        if (!validDocument(parsed, false) || !scopeDocumentFits(parsed))
            return false;

        // Keep the running session's identity and Sources Send routing intact across preset loads.
        stripSessionRoutingProperties(parsed);
        const auto live = p.settings();
        for (int i = 0; i < live.getNumProperties(); ++i)
        {
            const auto key = live.getPropertyName(i);
            if (isSessionRoutingProperty(key))
                parsed.setProperty(key, live.getProperty(key), nullptr);
        }
        if (!validDocument(parsed, false) || !scopeDocumentFits(parsed))
            return false;

        // Smoothly release transient monitoring and reference audition so loading a preset never clicks.
        endSweep();
        clearMeterSolo();
        cancelSync();
        cancelMatch();
        bandDrag.reset();
        p.referenceMonitor.clearSelection();
        p.fileAudition.reset();
        p.monitorPane.clear();

        change([&](auto& state) { state = parsed; });
        return true;
    }
    void change(std::function<void(juce::ValueTree&)> f)
    {
        auto before=p.settings(); auto beforePreset=p.presetSession; const auto prevVersion=p.settingsVersion.load();
        p.edit(f);
        if (prevVersion==p.settingsVersion.load()) return;
        undoStack.push_back({std::move(before),std::move(beforePreset)}); if (undoStack.size()>32) undoStack.pop_front();
        redoStack.clear(); rebuild();
    }
    void step(History& from,History& to)
    {
        if (from.empty()) return;
        to.push_back({p.settings(),p.presetSession}); auto saved=std::move(from.back()); from.pop_back();
        p.presetSession=std::move(saved.preset);
        p.edit([&](auto& s){s=saved.state;}); rebuild();
    }
    void rebuild()
    {
        peakJobs.reset();
        if (bandDrag)cancelBandDrag();
        cancelFileDrag();
        dragged.clear(); resizing.reset(); setDockOutline({});
        version=p.settingsVersion.load(); current=p.settings(); screen=active(current);
        splitLimits.clear();
        const auto minimum=minimumPaneSize(screen.getChild(0),&splitLimits);
        const int width=std::clamp(minimum.width+20,960,4096);
        const int height=std::clamp(minimum.height+(bool(current["strip"])?129:97),560,2560);
        if (width!=minScreenWidth || height!=minScreenHeight) {
            minScreenWidth=width; minScreenHeight=height;
            setResizeLimits(width,height,4096,2560);
            if (getWidth()<width || getHeight()<height)
                setSize(std::max(width,getWidth()),std::max(height,getHeight()));
        }
        // Destroying a tab button in its own onClick is unsafe. Reuse existing
        // controls and defer the rebuild from tab callbacks to the next tick.
        while (tabs.size()>static_cast<std::size_t>(current.getNumChildren())) tabs.pop_back();
        for (int i=0;i<current.getNumChildren();++i)
        {
            if (static_cast<std::size_t>(i)==tabs.size())
            {
                auto button=std::make_unique<ScreenTab>();
                button->onClick=[this,i]{p.edit([&](auto& s){s.setProperty("active",i,nullptr);});};
                button->openMenu=[this,i]{screenMenu(i);};
                button->drop=[this,i](juce::Point<int> at)
                {
                    for (int j=0;j<static_cast<int>(tabs.size());++j)
                        if (i!=j && tabs[static_cast<size_t>(j)]->getScreenBounds().contains(at))
                        {
                            change([&](auto& state){moveScreen(state,i,j);});
                            break;
                        }
                };
                addAndMakeVisible(*button); tabs.push_back(std::move(button));
            }
            auto& b=*tabs[static_cast<std::size_t>(i)];
            b.setButtonText(current.getChild(i)["name"].toString());
            b.setColour(juce::TextButton::textColourOffId,i==int(current["active"])?accent:muted);
        }
        strip.setToggleState(bool(current["strip"]),juce::dontSendNotification);
        undo.setEnabled(!undoStack.empty()); redo.setEnabled(!redoStack.empty());
        referenceLayoutChanged = true;
        resized();
        syncPresetBar(true);
    }
    std::map<std::tuple<int,double,double>,SpectrumColumns> spectrumColumns;
    struct FrozenPlot { juce::String encoded; std::shared_ptr<const std::vector<LayerPicture>> layers; ScopeWindow window; ScopeWaveAssets::Ptr audio; };
    std::map<juce::String,FrozenPlot> frozenPlots;
    ScopeSampleTrace scopeTrace;
    std::unique_ptr<ScopePeakOverviewJobs> peakJobs;
    std::uint64_t scopePaintSerial{};
    using PeakPair=std::array<ScopePeakOverviewJobs::Result,2>;
    PeakPair broadPeaks(const juce::String& pane,int row,const ScopeWaveLayer& wave,
                        const adiview::AnalysisSnapshot& picture,ScopeWindow window,int pixels,bool shown) {
        ++scopePaintSerial;
        PeakPair results;
        const auto range=scopeAudioRange(picture.scope,window);
        const auto audible=[](const auto& columns) {
            return std::any_of(columns.begin(),columns.end(),[](const auto& column) {
                return column.minimum!=0.f || column.maximum!=0.f;
            });
        };
        const auto rangeSize=static_cast<std::uint64_t>(range.end)-static_cast<std::uint64_t>(range.first);
        const bool hasBroadAudio=shown && pane.isNotEmpty() && wave.wave && !range.empty() && pixels>0 &&
                                 rangeSize>static_cast<unsigned>(pixels) && range.first<wave.wave->end() &&
                                 range.end>wave.wave->begin();
        const auto first=hasBroadAudio && audible(picture.scope);
        const auto second=hasBroadAudio && audible(picture.scopeRight);
        if (!first && !second) {
            if (peakJobs) peakJobs->clearSource(pane,row,ScopePeakOverviewJobs::Analysis::Peaks);
            return results;
        }
        if (!peakJobs) peakJobs=std::make_unique<ScopePeakOverviewJobs>();
        if (first) results[0]=peakJobs->request(pane,row,false,wave,picture.scope);
        else peakJobs->clearSlot(pane,row,false);
        if (second) results[1]=peakJobs->request(pane,row,true,wave,picture.scopeRight);
        else peakJobs->clearSlot(pane,row,true);
        return results;
    }
    using ColourPair=std::array<ScopePeakOverviewJobs::Colours,2>;
    ColourPair scopeColours(const juce::String& pane,int row,const ScopeWaveLayer& wave,
                            const adiview::AnalysisSnapshot& picture,bool shown) {
        ColourPair results;
        if (!shown) return results;
        if (pane.isEmpty() || !wave.wave || picture.sampleRate<=8000.) {
            if (peakJobs) peakJobs->clearSource(pane,row,ScopePeakOverviewJobs::Analysis::Colours);
            return results;
        }
        if (!peakJobs) peakJobs=std::make_unique<ScopePeakOverviewJobs>();
        const std::array<const std::vector<adiview::ScopeColumn>*,2> channels{&picture.scope,&picture.scopeRight};
        for (std::size_t i=0;i<channels.size();++i) {
            if (channels[i]->empty()) peakJobs->clearSlot(pane,row,i!=0,ScopePeakOverviewJobs::Analysis::Colours);
            else results[i]=peakJobs->requestColours(pane,row,i!=0,wave,*channels[i],picture.sampleRate);
        }
        return results;
    }
    struct ScopePan { juce::String id; double start; double width; };
    std::optional<ScopePan> scopePan;
    static double scopeLaneWidth(const Tile& tile,std::size_t lanes)
    {
        const auto width=tile.area.withTrimmedTop(31).reduced(6,5).getWidth();
        return std::max(1.,width/(tile.scopeDisplay=="Grid" && lanes>1 ? 2. : 1.));
    }
    std::shared_ptr<std::atomic<bool>> exportFailed=std::make_shared<std::atomic<bool>>(false);
    std::unique_ptr<juce::ThreadPool> exportPool;
    void updateFrozenPlots()
    {
        std::erase_if(frozenPlots,[&](const auto& entry) {
            return std::none_of(tiles.begin(),tiles.end(),[&](const auto& tile) {
                return tile.id == entry.first && tile.held;
            });
        });
        for (const auto& tile : tiles)
        {
            if (!tile.held) continue;
            const bool scope=tile.type=="Layer Scope";
            const bool sonogram=tile.type=="Spectrogram";
            const auto node=findPane(screen,tile.id);
            const auto encoded=node[scope ? "scopeFreeze" : sonogram ? "spectrogramFreeze" : "spectrumHold"].toString();
            auto& held=frozenPlots[tile.id];
            if (held.encoded!=encoded) held={encoded,scope ? decodeScope(encoded) : sonogram ? decodeSpectrogram(encoded) : decodeSpectrum(encoded),{},nullptr};
            held.audio=scope ? ScopeWaveAssets::at(node) : nullptr;
        }
    }
    const std::vector<LayerPicture>* layersFor(const Tile& tile) const
    {
        if (!tile.held) {
            if (tile.customSpectrum()) {
                static const std::vector<LayerPicture> empty;
                if (!last) return &empty;
                const auto found=last->spectrumCaptures.find(tile.spectrumRequest());
                return found==last->spectrumCaptures.end() ? &empty : &found->second;
            }
            if (tile.customSpectrogram()) {
                static const std::vector<LayerPicture> empty;
                if (!last) return &empty;
                const auto found=last->spectrogramCaptures.find(tile.spectrogramRequest());
                return found==last->spectrogramCaptures.end() ? &empty : &found->second;
            }
            if (tile.band.enabled()) {
                static const std::vector<LayerPicture> empty;
                if (!last) return &empty;
                const auto found=last->bandPictures.find(tile.band);
                return found==last->bandPictures.end() ? &empty : &found->second;
            }
            if (last && tile.type=="Layer Scope" && !tile.acquisition.ordinary()) {
                const auto found=last->scopeCaptures.find(tile.acquisition);
                return found==last->scopeCaptures.end() ? nullptr : &found->second;
            }
            return last ? &last->layers : nullptr;
        }
        const auto entry=frozenPlots.find(tile.id);
        return entry!=frozenPlots.end() ? entry->second.layers.get() : nullptr;
    }
    void exportSpectrum(const Tile&, bool png);
    void exportScope(const juce::String& id,std::size_t lane);
    static Box dragHandle(const Tile& tile) {return tile.area.withHeight(28).removeFromRight(76).reduced(4,1);}
    bool hasDraggableAudio(const Tile& tile) const {
        const auto capture=frozenPlots.find(tile.id);
        if (capture==frozenPlots.end()) return false;
        const auto& asset=capture->second.audio;
        if (!asset || !capture->second.layers ||
            asset->lanes.size()!=capture->second.layers->size()) return false;
        for (std::size_t i=0;i<asset->lanes.size();++i) {
            const auto& layer=capture->second.layers->at(i);
            const auto& audio=asset->lanes[i].wave;
            if (!audio || !hasScope(layer)) continue;
            const auto bounds=scopeAudioRange(layer.picture->scope,capture->second.window);
            if (std::max(audio->begin(),bounds.first)<std::min(audio->end(),bounds.end)) return true;
        }
        return false;
    }
    void dragScopeFiles();
    void cancelFileDrag() {
        if (fileDragCanceled) fileDragCanceled->store(true);
        fileDragCanceled.reset();fileDragId.clear();
    }
    juce::String fileDragId;
    std::shared_ptr<std::atomic<bool>> fileDragCanceled;

    struct ScopePane
    {
        std::unique_ptr<ClassicFace> face;
        ClassicValues saved=defaultClassicValues;
    };
    struct SpectrumHoldState
    {
        SpectrumRequest key;
        SpectrumPeakHold hold;
    };
    std::map<juce::String,SpectrumHoldState> spectrumPeakHolds;
    std::vector<float> spectrumSmoothScratch;
    std::map<std::string,ScopePane> classicPanes;
    std::shared_ptr<const ClassicRequests> requests;
    std::shared_ptr<const ScopeRequests> scopeRequests,assignedScopes;
    std::shared_ptr<const BandRequests> bandRequests,assignedBands;
    std::shared_ptr<const SpectrumRequests> spectrumRequests,assignedSpectra;
    std::shared_ptr<const SpectrogramRequests> spectrogramRequests,assignedSpectrograms;
    unsigned paneMeterWeights{};
    static juce::Identifier settingKey(std::size_t index)
    {
        return juce::Identifier("scope"+juce::String(static_cast<int>(index)));
    }
    void placeClassic()
    {
        ClassicRequests wanted;
        ScopeRequests scopes;
        BandRequests bands;
        SpectrumRequests spectra;
        SpectrogramRequests spectrogramsReq;
        unsigned wantedMeterWeights=0;
        for (const auto& tile:tiles)
        {
            if (tile.type=="Level Meter" && tile.meterWeighting>0) wantedMeterWeights|=1u<<(tile.meterWeighting-1);
            if (tile.customSpectrum()) spectra.insert(tile.spectrumRequest());
            else if (tile.customSpectrogram()) spectrogramsReq.insert(tile.spectrogramRequest());
            else if (tile.band.enabled() && !tile.held && tile.type!="Classic Scope") {
                auto& bits=bands[tile.band];
                if (tile.type=="Level Meter") bits|=adiview::meterDemand(tile.meterWeighting);
                else if (tile.type=="Loudness" && tile.sourceRows) bits|=adiview::Loudness;
                else bits|=analysisFor(tile.type);
                if (tile.type=="Spectrum" && tile.spectrum.high>adiview::spectrumDisplayUpperHz)
                    bits|=adiview::ExtendedSpectrum;
            }
            if (tile.type=="Layer Scope" && !tile.held && !tile.acquisition.ordinary()) scopes.insert(tile.acquisition);
            if (tile.type!="Classic Scope") continue;
            const auto key=tile.id.toStdString();
            auto& slot=classicPanes[key];
            ClassicValues values=defaultClassicValues;
            auto node=findPane(screen,tile.id);
            for (std::size_t i=0;i<values.size();++i)
            {
                const auto property=settingKey(i);
                if (node.hasProperty(property))
                {
                    const float value=node[property];
                    if (std::isfinite(value)) values[i]=juce::jlimit(0.f,1.f,value);
                }
            }
            if (!slot.face) { slot.face=std::make_unique<ClassicFace>(); addAndMakeVisible(*slot.face); }
            if (slot.saved!=values) slot.face->load(values);
            slot.saved=values;
            wanted.emplace(key,ClassicRequest{values,static_cast<std::uint64_t>(node["scopeSource"].toString().getHexValue64()),tile.band});
            const auto bounds=tile.area.withTrimmedTop(30).reduced(2).toFloat();
            const auto scale=std::max(.001f,std::min(bounds.getWidth()/825.f,bounds.getHeight()/300.f));
            slot.face->setTransform(juce::AffineTransform::scale(scale).translated(
                bounds.getCentreX()-825.f*scale*.5f,bounds.getCentreY()-300.f*scale*.5f));
        }
        std::erase_if(classicPanes,[&](const auto& entry){return !wanted.contains(entry.first);});
        paneMeterWeights=wantedMeterWeights;
        if (!bandRequests || bands!=*bandRequests) bandRequests=std::make_shared<const BandRequests>(std::move(bands));
        if (!spectrumRequests || spectra!=*spectrumRequests) spectrumRequests=std::make_shared<const SpectrumRequests>(std::move(spectra));
        if (!spectrogramRequests || spectrogramsReq!=*spectrogramRequests) spectrogramRequests=std::make_shared<const SpectrogramRequests>(std::move(spectrogramsReq));
        if (!scopeRequests || scopes!=*scopeRequests) scopeRequests=std::make_shared<const ScopeRequests>(std::move(scopes));
        if (!requests || wanted!=*requests) requests=std::make_shared<const ClassicRequests>(std::move(wanted));
    }
    void timerCallback() override
    {
        if (!isShowing() || (getPeer() && getPeer()->isMinimised()))
        {
            if (displayedWeights) { displayedWeights=0; p.referenceMonitor.requestMeterWeights(0); }
            clearMeterSolo(); endSweep(); hideReference(); worker.reset(); peakJobs.reset(); spectrumPeakHolds.clear(); references.clear(); referenceLayoutChanged = true; last.reset(); seenAlign=0; return;
        }
        if (peakJobs && peakJobs->takeUpdates())
            for (const auto& tile:tiles)
                if (tile.type=="Layer Scope" && (tile.showScopePeaks || tile.scopeFrequencyColour)) repaint(tile.area.withTrimmedTop(28));
        if (meterPane.isNotEmpty() && !p.referenceMonitor.selection().localListen()) clearMeterSolo();
        if (sweep && !sweepHeld(juce::ModifierKeys::getCurrentModifiersRealtime())) endSweep();
        if (version!=p.settingsVersion.load()) rebuild();
        syncPresetBar();
        if (exportFailed->exchange(false))
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Export viewer","Could not write this file.");
        updateReferences();
        if (!worker) { worker=std::make_unique<Worker>(p); assignedScopes.reset(); assignedBands.reset(); assignedSpectra.reset(); assignedSpectrograms.reset(); }
        std::uint32_t mask=bool(current["strip"])?adiview::Loudness|adiview::Levels:0;
        for (const auto& tile:tiles)
        {
            if (tile.held || tile.type=="Classic Scope") continue;
            if (tile.customSpectrum()) { mask|=configuredSpectrumDemand; continue; }
            if (tile.customSpectrogram()) { mask|=configuredSpectrogramDemand; continue; }
            if (tile.band.enabled()) { mask|=filteredAnalysisDemand; continue; }
            if (tile.type=="Layer Scope" && !tile.acquisition.ordinary()) mask|=configuredScopeDemand;
            else if (tile.type=="Layer Scope" && tile.scopeDisplay=="Sum") mask|=sumScopeDemand;
            else if (tile.type=="Layer Scope" && tile.scopeDisplay=="Difference") mask|=differenceScopeDemand;
            else if (tile.type=="Level Meter") mask|=adiview::meterDemand(tile.meterWeighting);
            else if (tile.type=="Loudness" && tile.sourceRows) mask|=adiview::Loudness;
            else mask|=analysisFor(tile.type);
            if (tile.type=="Spectrum" && tile.spectrum.high>adiview::spectrumDisplayUpperHz)
                mask|=adiview::ExtendedSpectrum;
        }
        for (auto& [key,slot]:classicPanes)
        {
            const auto values=slot.face->collect();
            if (values[Smexoscope::kFreeze]<=.5f) mask|=classicScopeDemand;
            if (slot.saved==values) continue;
            slot.saved=values;
            p.edit([&](auto& state)
            {
                auto node=findPane(active(state),juce::String(key));
                if (node.isValid()) for (std::size_t i=0;i<values.size();++i) node.setProperty(settingKey(i),values[i],nullptr);
            });
        }
        if (bandRequests!=assignedBands) {
            worker->setBands(bandRequests);
            assignedBands=bandRequests;
        }
        if (spectrumRequests!=assignedSpectra) {
            worker->setSpectra(spectrumRequests);
            assignedSpectra=spectrumRequests;
        }
        if (spectrogramRequests!=assignedSpectrograms) {
            worker->setSpectrograms(spectrogramRequests);
            assignedSpectrograms=spectrogramRequests;
        }
        worker->setClassic(requests);
        if (scopeRequests!=assignedScopes) {
            worker->setScopes(scopeRequests);
            assignedScopes=scopeRequests;
        }
        if (paneMeterWeights!=displayedWeights) {
            displayedWeights=paneMeterWeights;
            p.referenceMonitor.requestMeterWeights(paneMeterWeights);
        }
        worker->setDemand(mask);
        auto next=worker->frame();
        if (next!=last)
        {
            if (next && next->alignmentRequest!=seenAlign)
            {
                seenAlign=next->alignmentRequest;
                auto it=std::find_if(next->sources.begin(),next->sources.end(),[&](const auto& e){return e.liveId==next->alignedSource;});
                if (it!=next->sources.end() && next->measuredDelay && p.sampleRate()>0)
                {
                    const auto delay=1000.*double(*next->measuredDelay)/p.sampleRate();
                    change([&](auto& state){state.setProperty("delay"+idText(it->info.projectId),delay,nullptr);});
                    alignFeedback=1;
                }
                else alignFeedback=-1;
            }
            if (next) for (auto& [key,slot]:classicPanes)
            {
                const auto it=next->classic.find(key);
                if (it!=next->classic.end() && it->second->rate>0 &&
                    (!last || !last->classic.contains(key) || last->classic.at(key)!=it->second))
                    slot.face->present(*it->second);
            }
            last=std::move(next);
            for (const auto& tile:tiles) {
                if (tile.type!="Spectrum" || tile.held || !tile.spectrum.peakHold) continue;
                if (const auto* layers=layersFor(tile)) {
                    auto& hold=spectrumPeakHolds[tile.id].hold;
                    for (const auto& layer:*layers) {
                        if (!hasSpectrum(layer)) continue;
                        const auto& data=*layer.picture;
                        hold.update(layer.liveId,0,data.sampleRate,data.binHz,data.spectrumDb);
                        if (data.spectrumSecondaryDb.size()==data.spectrumDb.size() &&
                            data.spectrumChannels!=adiview::SpectrumChannelMode::Combined)
                            hold.update(layer.liveId,1,data.sampleRate,data.binHz,data.spectrumSecondaryDb);
                    }
                }
            }
            if (std::none_of(tiles.begin(),tiles.end(),[](const auto& tile){return tile.held;}))
                repaint();
            else
            {
                for (const auto& tile:tiles)
                    if (!tile.held) repaint(tile.area.withTrimmedTop(28));
                if (bool(current["strip"])) repaint(getLocalBounds().removeFromBottom(36));
            }
        }
    }
    static const adiview::AnalysisSnapshot* localPicture(const std::vector<LayerPicture>* layers)
    {
        if (layers) for (const auto& layer:*layers) if (!layer.liveId) return layer.picture.get();
        return nullptr;
    }
    void paneMenu(const Tile& tile,juce::Point<int> point)
    {
        juce::PopupMenu menu,viewers;
        for (int i=0;i<viewerTypes.size();++i) viewers.addItem(10+i,viewerTypes[i],true,viewerTypes[i]==tile.type);
        menu.addSubMenu("Viewer",viewers); menu.addItem(1,"Split left / right"); menu.addItem(2,"Split top / bottom");
        menu.addItem(3,"Close pane",tiles.size()>1);
        if (tile.type=="Loudness" || tile.type=="Level Meter")
        {
            juce::PopupMenu display;
            display.addItem(240,tile.type=="Loudness"?"History":"Stereo bars",true,!tile.sourceRows);
            display.addItem(241,"Source rows",true,tile.sourceRows);
            menu.addSubMenu("Display",display);
        }
        if (hasAnalysisBand(tile.type))
            menu.addItem(9230,"Analysis filters...",!tile.held && (tile.type!="Classic Scope" ||
                float(findPane(screen,tile.id).getProperty(settingKey(Smexoscope::kFreeze),0.f))<=.5f),tile.band.enabled());
        if (tile.type=="Spectrum")
        {
            menu.addItem(250,"Spectrum axes...");
            menu.addItem(251,"Fill",true,tile.spectrum.fill);
            menu.addItem(252,"Cursor",true,tile.spectrum.cursor);
            juce::PopupMenu channels,fftMenu,avgMenu,smoothMenu;
            const std::array<const char*,3> channelLabels{"Stereo","Left / Right","Mid / Side"};
            for (int i=0;i<3;++i)
                channels.addItem(800+i,channelLabels[static_cast<std::size_t>(i)],!tile.held,static_cast<int>(tile.spectrum.channels)==i);
            menu.addSubMenu("Channels",channels,!tile.held);
            for (std::size_t i=0;i<SpectrumDisplay::fftSizes.size();++i)
            {
                const int sz=SpectrumDisplay::fftSizes[i];
                fftMenu.addItem(810+static_cast<int>(i),sz==0 ? juce::String("Auto") : juce::String(sz),!tile.held,tile.spectrum.fftSize==sz);
            }
            menu.addSubMenu("FFT size",fftMenu,!tile.held);
            for (std::size_t i=0;i<SpectrumDisplay::averagingTimesMs.size();++i)
            {
                const int ms=SpectrumDisplay::averagingTimesMs[i];
                const auto label=ms==0 ? juce::String("Off") : (ms>=1000 ? juce::String(ms/1000)+" s" : juce::String(ms)+" ms");
                avgMenu.addItem(820+static_cast<int>(i),label,!tile.held,tile.spectrum.averagingMs==ms);
            }
            menu.addSubMenu("Averaging",avgMenu,!tile.held);
            for (std::size_t i=0;i<SpectrumDisplay::smoothingFractions.size();++i)
            {
                const int frac=SpectrumDisplay::smoothingFractions[i];
                smoothMenu.addItem(830+static_cast<int>(i),frac==0 ? juce::String("Off") : "1/"+juce::String(frac)+" octave",true,tile.spectrum.smoothingOctave==frac);
            }
            menu.addSubMenu("Smoothing",smoothMenu);
            menu.addItem(840,"Peak hold",!tile.held,tile.spectrum.peakHold);
            if (tile.spectrum.peakHold && !tile.held) menu.addItem(841,"Reset peak hold");
            const auto* layers = layersFor(tile);
            const bool available = layers && std::any_of(layers->begin(), layers->end(), hasSpectrum);
            menu.addSeparator();
            menu.addItem(253,tile.held ? "Resume live spectrum" : "Hold spectrum",available || tile.held);
            menu.addItem(254,"Export spectrum CSV...",available);
            menu.addItem(255,"Export spectrum PNG...",available);
        }
        if (tile.type=="Layer Scope")
        {
            const auto setting=findPane(screen,tile.id).getProperty("scopeDisplay","Overlay").toString();
            juce::PopupMenu modes;
            for (int i=0;i<scopeDisplays.size();++i)
                modes.addItem(230+i,scopeDisplays[i],true,setting==scopeDisplays[i]);
            menu.addSubMenu("Display",modes);
            menu.addItem(635,"Split paired channels",true,tile.splitChannels);
            juce::PopupMenu lines;
            lines.addItem(741,"Steps",true,tile.line==ScopeLine::Steps);
            lines.addItem(742,"Straight",true,tile.line==ScopeLine::Straight);
            lines.addItem(744,"Cubic",true,tile.line==ScopeLine::Cubic);
            lines.addItem(745,"Adaptive curve",true,tile.line==ScopeLine::Adaptive);
            lines.addItem(746,"Lanczos",true,tile.line==ScopeLine::Lanczos);
            lines.addItem(743,"Smooth (sinc)",true,tile.line==ScopeLine::Smooth);
            menu.addSubMenu("Line at sample zoom",lines);
            menu.addItem(747,"True-peak marks",true,tile.showScopePeaks);
            menu.addItem(748,"Colour by frequency",true,tile.scopeFrequencyColour);
            juce::PopupMenu windows,triggers,levels;
            constexpr std::array divisions {"1/16 note","One beat","One bar","Two bars","Four bars"};
            for (std::size_t i=0;i<divisions.size();++i)
                windows.addItem(630+static_cast<int>(i),divisions[i],true,static_cast<int>(tile.acquisition.duration)==static_cast<int>(i)+1);
            windows.addSeparator();
            const bool tuned=tile.acquisition.duration==ScopeDuration::frequency;
            const bool midiPitch=tile.acquisition.duration==ScopeDuration::midi;
            const bool foundPitch=detectsAudioPitch(tile.acquisition.duration);
            const auto hzLabel=juce::String(tile.acquisition.milliHz*.001,3).trimCharactersAtEnd("0").trimCharactersAtEnd(".");
            windows.addItem(636,tuned ? "Frequency ("+hzLabel+" Hz)..." : juce::String("Frequency..."),true,tuned);
            windows.addItem(637,"MIDI pitch",true,midiPitch);
            const double foundHz=last ? last->pitchHz(tile.acquisition) : 0.;
            const auto addPitchMode=[&](int item,ScopeDuration duration,juce::String label) {
                const bool selected=tile.acquisition.duration==duration;
                if (selected && foundHz>0.) label+=" ("+juce::String(foundHz,1)+" Hz)";
                windows.addItem(item,label,true,selected);
            };
            addPitchMode(638,ScopeDuration::detected,"Detected pitch (time domain)");
            addPitchMode(639,ScopeDuration::spectral,"Spectral pitch (FFT)");
            windows.addSeparator();
            for (size_t i=0;i<ScopeAcquisition::windows.size();++i) {
                const int ms=ScopeAcquisition::windows[i];
                windows.addItem(600+static_cast<int>(i),juce::String(ms)+" ms",true,tile.acquisition.duration==ScopeDuration::fixed && ms==tile.acquisition.windowMs);
            }
            if (tile.acquisition.duration!=ScopeDuration::fixed) triggers.addItem(613,(tuned || midiPitch || foundPitch) ? "Cycle" : "Grid",true,tile.acquisition.grid);
            const juce::StringArray triggerNames {"Free","Rising edge","Falling edge"};
            for (int i=0;i<triggerNames.size();++i)
                triggers.addItem(610+i,triggerNames[i],true,!tile.acquisition.grid && i==static_cast<int>(tile.acquisition.edge));
            for (size_t i=0;i<ScopeAcquisition::thresholds.size();++i) {
                const int value=ScopeAcquisition::thresholds[i];
                levels.addItem(620+static_cast<int>(i),juce::String(value)+" %",true,value==tile.acquisition.levelPercent);
            }
            if (!tile.held) {
                menu.addSubMenu("Time window",windows);
                if (tuned || midiPitch || foundPitch) {
                    juce::PopupMenu periods;
                    for (std::size_t i=0;i<ScopeAcquisition::periods.size();++i) {
                        const int count=ScopeAcquisition::periods[i];
                        periods.addItem(640+static_cast<int>(i),juce::String(count),true,tile.acquisition.cycles==count);
                    }
                    menu.addSubMenu("Cycles in view",periods);
                }
                menu.addSubMenu("Trigger",triggers);
                if (foundPitch && tile.acquisition.grid) {
                    juce::PopupMenu alignment;
                    const juce::StringArray names{"Off","Rising zero crossing","Match waveform"};
                    for (int i=0;i<names.size();++i)
                        alignment.addItem(680+i,names[i],true,i==int(tile.acquisition.alignment));
                    menu.addSubMenu("Cycle alignment",alignment);
                }
                if (tile.acquisition.edge!=adiview::ScopeTrigger::Free) menu.addSubMenu("Trigger level",levels);
            }
            const bool sum=setting=="Sum",difference=setting=="Difference";
            const auto combined=last ? (sum ? last->sumScope : last->differenceScope) : nullptr;
            const auto* layers=layersFor(tile);
            const bool available=(sum || difference) && tile.acquisition.ordinary() ? combined && !combined->scope.empty() :
                layers && std::any_of(layers->begin(),layers->end(),hasScope);
            menu.addItem(235,tile.held ? "Resume live scope" : "Freeze scope",tile.held || available);
            if (tile.held && layers) {
                const auto asset=ScopeWaveAssets::at(findPane(screen,tile.id));
                const auto frozen=frozenPlots.find(tile.id);
                if (asset && frozen!=frozenPlots.end() && asset->lanes.size()==layers->size()) {
                    juce::PopupMenu exports;
                    for (std::size_t i=0;i<layers->size();++i) {
                        const auto& layer=layers->at(i);
                        const auto& audio=asset->lanes[i].wave;
                        if (!hasScope(layer) || !audio) continue;
                        const auto crop=scopeAudioRange(layer.picture->scope,frozen->second.window);
                        const bool intersects=std::max(audio->begin(),crop.first)<std::min(audio->end(),crop.end);
                        exports.addItem(7400+static_cast<int>(i),juce::String::fromUTF8(layer.name.c_str()),intersects);
                    }
                    if (exports.getNumItems()>0) menu.addSubMenu("Export WAV...",exports);
                }
            }
        }
        if (tile.type=="Spectrogram")
        {
            const auto n=findPane(screen,tile.id);
            const auto selected=n.getProperty("palette","adi").toString();
            juce::PopupMenu colours;
            for (size_t i=0;i<adi::ui::palettes::count;++i)
            {
                auto label=juce::String(adi::ui::palettes::id(i).data());
                colours.addItem(100+static_cast<int>(i),label,true,label==selected);
            }
            menu.addSubMenu("Colour map",colours);
            menu.addItem(200,"Reverse colours",true,bool(n["reverse"]));
            menu.addItem(201,"Sweep",true,bool(n["sweep"]));
            menu.addItem(202,"Frequency ruler",true,bool(n.getProperty("ruler",true)));
            juce::PopupMenu curve;
            const double savedGamma=n.getProperty("gamma",1.);
            for (int i=0;i<5;++i) curve.addItem(210+i,juce::String(gammaValues[i]),true,gammaValues[i]==savedGamma);
            menu.addSubMenu("Gamma",curve);
            menu.addItem(850,"Spectrogram range...");
            juce::PopupMenu speedMenu;
            for (std::size_t i=0;i<SpectrogramDisplay::speeds.size();++i)
            {
                const int cps=SpectrogramDisplay::speeds[i];
                speedMenu.addItem(860+static_cast<int>(i),juce::String(cps)+" col/s",!tile.held,tile.spectrogram.speed==cps);
            }
            menu.addSubMenu("Speed",speedMenu,!tile.held);
            const auto* snap=localPicture(layersFor(tile));
            const bool available=snap && !snap->spectrogram.empty() && snap->sampleRate>0.;
            menu.addSeparator();
            menu.addItem(870,tile.held ? "Resume live spectrogram" : "Freeze spectrogram",tile.held || available);
        }
        if (tile.type=="Reference")
        {
            updateReferences();
            const auto it=references.find(tile.id);
            const auto node=findPane(screen,tile.id);
            const int slot=ReferenceBank::selected(node);
            const auto currentPath=node[ReferenceBank::pathKey(slot)].toString();
            const auto profile=it==references.end() ? nullptr : it->second.picture();
            const bool loaded=profile && profile->usable();
            juce::PopupMenu files;
            for (int i=0; i<ReferenceBank::capacity; ++i)
            {
                const auto path=node[ReferenceBank::pathKey(i)].toString();
                const auto name=juce::File::isAbsolutePath(path) ? juce::File(path).getFileName() : juce::String("Empty");
                files.addItem(260+i, juce::String(i+1)+"   "+name, true, i==slot);
            }
            menu.addSubMenu("Reference files",files);
            const bool playable=juce::File::isAbsolutePath(currentPath) && !juce::File(currentPath).hasFileExtension("adiguide");
            menu.addItem(280,"Hear A",true,p.monitorPane!=tile.id || !p.fileAudition.hearing());
            menu.addItem(281,"Hear B",playable,p.monitorPane==tile.id && p.fileAudition.hearing());
            juce::PopupMenu loops;
            const int selected=FileLoop::selected(node,slot);
            loops.addItem(282,"Play whole file",playable,selected<0);
            for(int k=0;k<4;++k)
            {
                const auto label=juce::String::charToString("ABCD"[k]);
                const bool defined=FileLoop::read(node,slot,k).valid();
                loops.addItem(283+k,"Loop "+label,playable && defined,selected==k);
                loops.addItem(287+k,"Edit range "+label+"...",playable);
            }
            menu.addSubMenu("Reference loops",loops);
            const auto options=readMonitor(node);
            juce::PopupMenu modes;
            for(int choice=0;choice<3;++choice)
            {
                const auto mode=static_cast<MonitorOptions::Mode>(choice);
                modes.addItem(300+choice,MonitorOptions::name(mode),true,options.mode==mode);
            }
            menu.addSubMenu("Monitor",modes);
            menu.addItem(303,"Band listen",true,options.band);
            menu.addItem(293,"Show live file spectrum",playable,bool(node.getProperty("referenceLive",true)));
            menu.addItem(294,"Show average file spectrum",playable,!bool(node.getProperty("referenceLive",true)));
            menu.addItem(291,"Back to A on close",true,bool(node.getProperty("backToA",true)));
            menu.addItem(292,"Keep B running",playable,bool(node.getProperty("keepB",false)));
            menu.addSeparator();
            menu.addItem(4,"Choose reference audio…");
            menu.addItem(5,"Open saved guide…");
            menu.addItem(6,"Save measured guide as…",loaded);
            menu.addItem(7,"Clear this file",currentPath.isNotEmpty());
        }
        std::vector<std::pair<juce::String,juce::String>> scopeSources;
        const bool choosePitchSource=tile.type=="Layer Scope" && detectsAudioPitch(tile.acquisition.duration);
        if (tile.type=="Classic Scope" || choosePitchSource) {
            const auto node=findPane(screen,tile.id);
            const auto selected=node[choosePitchSource?"scopePitchSource":"scopeSource"].toString();
            juce::PopupMenu inputs;
            inputs.addItem(410,"This track",true,selected.isEmpty());
            if (choosePitchSource) inputs.addItem(412,"Shown sum",true,selected=="sum");
            if (last) {
                juce::StringArray shown; shown.addTokens(current["shown"].toString(),",",""); shown.removeEmptyStrings();
                for (const auto& peer:last->sources) {
                    const auto id=idText(peer.info.projectId);
                    const auto name=juce::String::fromUTF8(peer.info.name.data());
                    const bool available=peer.info.available && peer.info.rate==p.sampleRate()
                        && (!peer.info.connectedReceiver || peer.info.connectedReceiver==p.liveId);
                    scopeSources.emplace_back(id,name);
                    inputs.addItem(5000+static_cast<int>(scopeSources.size()),name,available && (shown.contains(id) || shown.size()<16),selected==id);
                }
            }
            if (selected.isNotEmpty() && (!choosePitchSource || selected!="sum") && std::none_of(scopeSources.begin(),scopeSources.end(),[&](const auto& item){return item.first==selected;}))
                inputs.addItem(499,node.getProperty(choosePitchSource?"scopePitchSourceName":"scopeSourceName","Send").toString()+" (unavailable)",false,true);
            menu.addSubMenu(choosePitchSource?"Detect pitch from":"Scope input",inputs);
        }
        const auto opened=p.settingsVersion.load();
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({point.x,point.y,1,1}),
            [self=juce::Component::SafePointer(this),id=tile.id,anchor=juce::Rectangle<int>(point.x,point.y,1,1),
             scopeSources=std::move(scopeSources),choosePitchSource,opened](int result)
        {
            if (!self || !result) return;
            if (result==9230) {
                if (opened==self->p.settingsVersion.load()) self->editAnalysisBand(id,opened);
                return;
            }
            if (result>=7400 && result<7417) {
                if (opened==self->p.settingsVersion.load()) self->exportScope(id,static_cast<std::size_t>(result-7400));
                return;
            }
            if (result==636) {
                if (self->p.settingsVersion.load()==opened) self->editScopeFrequency(id,opened);
                return;
            }
            if (((result>=637 && result<=639) || (result>=640 && result<640+static_cast<int>(ScopeAcquisition::periods.size()))) &&
                self->p.settingsVersion.load()!=opened) return;
            if (result==410 || (choosePitchSource && result==412) || (result>5000 && result<=5000+static_cast<int>(scopeSources.size()))) {
                if (opened!=self->p.settingsVersion.load()) return;
                self->change([&](auto& state) {
                    auto target=findPane(active(state),id);
                    if (!target.isValid() || target["viewer"].toString()!=(choosePitchSource?"Layer Scope":"Classic Scope")) return;
                    if (choosePitchSource && !detectsAudioPitch(static_cast<ScopeDuration>(int(target["scopeDuration"])))) return;
                    const juce::Identifier sourceKey=choosePitchSource?"scopePitchSource":"scopeSource";
                    const juce::Identifier nameKey=choosePitchSource?"scopePitchSourceName":"scopeSourceName";
                    if (result==412) {
                        target.setProperty(sourceKey,"sum",nullptr); target.setProperty(nameKey,"Shown sum",nullptr);
                    } else if (result==410) {
                        target.removeProperty(sourceKey,nullptr);
                        target.removeProperty(nameKey,nullptr);
                    } else {
                        const auto& [source,name]=scopeSources[static_cast<size_t>(result-5001)];
                        juce::StringArray shown; shown.addTokens(state["shown"].toString(),",",""); shown.removeEmptyStrings();
                        if (!shown.contains(source)) {
                            if (shown.size()>=16) return;
                            shown.add(source); state.setProperty("shown",shown.joinIntoString(","),nullptr);
                        }
                        target.setProperty(sourceKey,source,nullptr);
                        target.setProperty(nameKey,name,nullptr);
                    }
                });
                return;
            }
            if (result==235 || (result>=253 && result<=255))
            {
                const auto tileIt=std::find_if(self->tiles.begin(),self->tiles.end(),[&](const auto& candidate) {return candidate.id==id;});
                const bool scope=result==235;
                if (tileIt==self->tiles.end() || tileIt->type!=(scope ? "Layer Scope":"Spectrum")) return;
                if (result==254 || result==255) { self->exportSpectrum(*tileIt,result==255); return; }
                const bool resume=tileIt->held;
                juce::String encoded;
                ScopeWaveAssets::Ptr assets;
                const auto capture=[&](std::span<const LayerPicture> layers) {
                    encoded=encodeScope(layers);
                    if (!encoded.isEmpty()) assets=ScopeWaveAssets::capture(layers);
                };
                if (!resume && self->last)
                {
                    if (!scope) {
                        if (const auto* pictures=self->layersFor(*tileIt)) encoded=encodeSpectrum(*pictures);
                    }
                    else if (!tileIt->acquisition.ordinary()) {
                        if (const auto* layers=self->layersFor(*tileIt)) capture(*layers);
                    }
                    else if (tileIt->scopeDisplay=="Sum" || tileIt->scopeDisplay=="Difference")
                    {
                        const auto& picture=tileIt->scopeDisplay=="Sum" ? self->last->sumScope : self->last->differenceScope;
                        const LayerPicture layer{0,ink.getARGB(),tileIt->scopeDisplay.toStdString(),picture,
                                                 self->last->combinedWave[tileIt->scopeDisplay=="Sum"?0:1]};
                        capture(std::span(&layer,1));
                    }
                    else capture(self->last->layers);
                }
                if (!resume && encoded.isEmpty()) return;
                self->change([&](auto& state)
                {
                    auto node=findPane(active(state),id);
                    if (!node.isValid() || node["viewer"].toString()!=tileIt->type) return;
                    const juce::Identifier key=scope ? "scopeFreeze" : "spectrumHold";
                    if (resume) {
                        node.removeProperty(key,nullptr);
                        if (scope) ScopeWaveAssets::attach(node,{});
                        return;
                    }
                    node.setProperty(key,encoded,nullptr);
                    if (scope) ScopeWaveAssets::attach(node,assets);
                    if (!scopeDocumentFits(state))
                    {
                        node.removeProperty(key,nullptr);
                        if (scope) ScopeWaveAssets::attach(node,{});
                        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon,"Freeze viewer",
                            "This session is full. Resume another frozen viewer to free space.");
                    }
                });
                return;
            }
            if (result==250)
            {
                const auto node=findPane(self->screen,id);
                if (!node.isValid()) return;
                auto controls=std::make_unique<SpectrumControls>(SpectrumDisplay::read(node),[self,id](const auto& options)
                {
                    if (!self) return;
                    self->change([&](auto& state)
                    {
                        auto target=findPane(active(state),id);
                        if (!target.isValid() || target["viewer"].toString()!="Spectrum") return;
                        target.setProperty("lowHz",options.low,nullptr); target.setProperty("highHz",options.high,nullptr);
                        target.setProperty("bottomDb",options.bottom,nullptr); target.setProperty("topDb",options.top,nullptr);
                        target.setProperty("tilt",options.tilt,nullptr);
                    });
                });
                auto& callout=juce::CallOutBox::launchAsynchronously(std::move(controls),self->getLocalArea(nullptr,anchor),self.getComponent());
                callout.setDismissalMouseClicksAreAlwaysConsumed(true);
                return;
            }
            if(result>=300 && result<=303)
            {
                const auto selected=findPane(self->screen,id);
                if (!selected.isValid() || selected["viewer"].toString()!="Reference")return;
                const bool hear=self->p.monitorPane==id && self->p.fileAudition.hearing();
                auto options=self->readMonitor(selected);
                if(result==303) options.band=!options.band;
                else options.mode=static_cast<MonitorOptions::Mode>(result-300);
                self->monitor(selected,hear);
                self->p.referenceMonitor.configure(options);
                self->repaint();
                return;
            }
            if(result==280 || result==281)
            {
                const auto n=findPane(self->screen,id);
                if(n.isValid() && n["viewer"].toString()=="Reference")self->monitor(n,result==281);
                self->repaint(); return;
            }
            if (result==850)
            {
                const auto node=findPane(self->screen,id);
                if (!node.isValid() || node["viewer"].toString()!="Spectrogram") return;
                auto controls=std::make_unique<SpectrogramControls>(SpectrogramDisplay::read(node),[self,id](const auto& options)
                {
                    if (!self) return;
                    self->change([&](auto& state)
                    {
                        auto target=findPane(active(state),id);
                        if (!target.isValid() || target["viewer"].toString()!="Spectrogram") return;
                        target.setProperty("spectrogramLowHz",options.lowHz,nullptr);
                        target.setProperty("spectrogramHighHz",options.highHz,nullptr);
                        target.setProperty("spectrogramFloorDb",options.floorDb,nullptr);
                        target.setProperty("spectrogramCeilingDb",options.ceilingDb,nullptr);
                    });
                });
                auto& callout=juce::CallOutBox::launchAsynchronously(std::move(controls),self->getLocalArea(nullptr,anchor),self.getComponent());
                callout.setDismissalMouseClicksAreAlwaysConsumed(true);
                return;
            }
            if (result==870)
            {
                const auto tileIt=std::find_if(self->tiles.begin(),self->tiles.end(),[&](const auto& candidate){return candidate.id==id;});
                if (tileIt==self->tiles.end() || tileIt->type!="Spectrogram") return;
                const bool resume=tileIt->held;
                juce::String encoded;
                if (!resume && self->last)
                    if (const auto* snap=localPicture(self->layersFor(*tileIt))) encoded=encodeSpectrogram(*snap);
                if (!resume && encoded.isEmpty()) return;
                self->change([&](auto& state)
                {
                    auto node=findPane(active(state),id);
                    if (!node.isValid() || node["viewer"].toString()!="Spectrogram") return;
                    if (resume) { node.removeProperty("spectrogramFreeze",nullptr); return; }
                    node.setProperty("spectrogramFreeze",encoded,nullptr);
                    if (!scopeDocumentFits(state))
                    {
                        node.removeProperty("spectrogramFreeze",nullptr);
                        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon,"Freeze viewer",
                            "This session is full. Resume another frozen viewer to free space.");
                    }
                });
                return;
            }
            if (result==841)
            {
                if (const auto it=self->spectrumPeakHolds.find(id); it!=self->spectrumPeakHolds.end())
                    it->second.hold.clear();
                if (const auto tileIt=std::find_if(self->tiles.begin(),self->tiles.end(),[&](const auto& t){return t.id==id;});
                    tileIt!=self->tiles.end()) self->repaint(tileIt->area);
                return;
            }
            if(result>=287 && result<=290){self->editLoop(id,result-287,anchor);return;}
            if (result>=4 && result<=6) { self->chooseReference(id,result); return; }
            self->change([&](auto& s)
            {
                auto n=findPane(active(s),id); if (!n.isValid()) return;
                if (result==1 || result==2) replace(n,split(result==1,.5,n.createCopy(),pane("Spectrum")));
                else if (result==3)
                {
                    auto parent=n.getParent();
                    if (parent.hasType("Split")) replace(parent,parent.getChild(parent.indexOf(n)==0?1:0).createCopy());
                }
                else if (result>=630 && result<=634) n.setProperty("scopeDuration",result-629,nullptr);
                else if (result==748 && n["viewer"].toString()=="Layer Scope") n.setProperty("scopeFrequencyColour",!bool(n.getProperty("scopeFrequencyColour",false)),nullptr);
                else if (result==747 && n["viewer"].toString()=="Layer Scope") n.setProperty("scopePeakMarks",!bool(n.getProperty("scopePeakMarks",true)),nullptr);
                else if (result>=741 && result<=746 && n["viewer"].toString()=="Layer Scope") n.setProperty("scopeLine",result-741,nullptr);
                else if (result==635) n.setProperty("splitScopeChannels",!bool(n["splitScopeChannels"]),nullptr);
                else if (result>=637 && result<=639 && n["viewer"].toString()=="Layer Scope") {
                    n.setProperty("scopeDuration",result-630,nullptr);
                    n.setProperty("scopeTrigger",3,nullptr);
                }
                else if (result>=640 && result<640+static_cast<int>(ScopeAcquisition::periods.size()) &&
                        n["viewer"].toString()=="Layer Scope" && (int(n["scopeDuration"])==int(ScopeDuration::frequency) ||
                        int(n["scopeDuration"])==int(ScopeDuration::midi) ||
                        detectsAudioPitch(static_cast<ScopeDuration>(int(n["scopeDuration"])))))
                    n.setProperty("scopeCycles",ScopeAcquisition::periods[static_cast<std::size_t>(result-640)],nullptr);
                else if (result>=600 && result<600+static_cast<int>(ScopeAcquisition::windows.size())) {
                    n.setProperty("scopeWindowMs",ScopeAcquisition::windows[static_cast<size_t>(result-600)],nullptr);
                    n.setProperty("scopeDuration",0,nullptr);
                    if (int(n.getProperty("scopeTrigger",0))==3) n.setProperty("scopeTrigger",0,nullptr);
                }
                else if (result>=610 && result<=613) n.setProperty("scopeTrigger",result-610,nullptr);
                else if (result>=620 && result<620+static_cast<int>(ScopeAcquisition::thresholds.size()))
                    n.setProperty("scopeLevel",ScopeAcquisition::thresholds[static_cast<size_t>(result-620)],nullptr);
                else if (result==240 || result==241) n.setProperty("sourceRows",result==241,nullptr);
                else if (result>=230 && result<230+scopeDisplays.size())
                {
                    const auto before=n.getProperty("scopeDisplay","Overlay").toString();
                    const auto mode=scopeDisplays[result-230];
                    if (before!=mode && (before=="Sum" || before=="Difference" || mode=="Sum" || mode=="Difference"))
                    {
                        n.removeProperty("scopeFreeze",nullptr);
                        ScopeWaveAssets::attach(n,{});
                    }
                    n.setProperty("scopeDisplay",mode,nullptr);
                }
                else if (result==251) n.setProperty("fill",!SpectrumDisplay::read(n).fill,nullptr);
                else if (result==252) n.setProperty("cursor",!SpectrumDisplay::read(n).cursor,nullptr);
                else if (result>=800 && result<=802 && n["viewer"].toString()=="Spectrum" && !n.hasProperty("spectrumHold"))
                    n.setProperty("spectrumChannels",result-800,nullptr);
                else if (result>=810 && result<810+static_cast<int>(SpectrumDisplay::fftSizes.size()) && n["viewer"].toString()=="Spectrum" && !n.hasProperty("spectrumHold"))
                    n.setProperty("spectrumFftSize",SpectrumDisplay::fftSizes[static_cast<std::size_t>(result-810)],nullptr);
                else if (result>=820 && result<820+static_cast<int>(SpectrumDisplay::averagingTimesMs.size()) && n["viewer"].toString()=="Spectrum" && !n.hasProperty("spectrumHold"))
                    n.setProperty("spectrumAvgMs",SpectrumDisplay::averagingTimesMs[static_cast<std::size_t>(result-820)],nullptr);
                else if (result>=830 && result<830+static_cast<int>(SpectrumDisplay::smoothingFractions.size()) && n["viewer"].toString()=="Spectrum")
                    n.setProperty("spectrumSmoothing",SpectrumDisplay::smoothingFractions[static_cast<std::size_t>(result-830)],nullptr);
                else if (result==840 && n["viewer"].toString()=="Spectrum" && !n.hasProperty("spectrumHold"))
                    n.setProperty("spectrumPeakHold",!SpectrumDisplay::read(n).peakHold,nullptr);
                else if (result>=860 && result<860+static_cast<int>(SpectrogramDisplay::speeds.size()) && n["viewer"].toString()=="Spectrogram" && !n.hasProperty("spectrogramFreeze"))
                    n.setProperty("spectrogramSpeed",SpectrogramDisplay::speeds[static_cast<std::size_t>(result-860)],nullptr);
                else if (result==200) n.setProperty("reverse",!bool(n["reverse"]),nullptr);
                else if (result>=680 && result<=682 && n["viewer"].toString()=="Layer Scope" &&
                         int(n["scopeTrigger"])==3 && detectsAudioPitch(ScopeAcquisition::read(n).duration))
                    n.setProperty("scopePitchAlignment",result-680,nullptr);
                else if (result==201) n.setProperty("sweep",!bool(n["sweep"]),nullptr);
                else if (result==202) n.setProperty("ruler",!bool(n.getProperty("ruler",true)),nullptr);
                else if (result>=210 && result<215) n.setProperty("gamma",gammaValues[static_cast<size_t>(result-210)],nullptr);
                else if (result>=100 && result<100+static_cast<int>(adi::ui::palettes::count))
                    n.setProperty("palette",adi::ui::palettes::id(static_cast<size_t>(result-100)).data(),nullptr);
                else if (result>=260 && result<260+ReferenceBank::capacity && n["viewer"].toString()=="Reference")
                    n.setProperty("referenceSlot",result-260,nullptr);
                else if (result==7 && n["viewer"].toString()=="Reference")
                {
                    const auto slot=ReferenceBank::selected(n);
                    n.removeProperty(ReferenceBank::pathKey(slot),nullptr);
                    FileLoop::clearSlot(n,slot);
                }
                else if(result>=282 && result<=286)FileLoop::select(n,ReferenceBank::selected(n),result-283);
                else if(result==293 || result==294)n.setProperty("referenceLive",result==293,nullptr);
                else if(result==291)n.setProperty("backToA",!bool(n.getProperty("backToA",true)),nullptr);
                else if(result==292)n.setProperty("keepB",!bool(n.getProperty("keepB",false)),nullptr);
                else if (result>=10 && result<10+viewerTypes.size())
                {
                    const auto viewer=viewerTypes[result-10];
                    if (viewer=="Spectrum" && n["viewer"].toString()!=viewer) n.setProperty("spectrumDisplay",true,nullptr);
                    if (viewer=="Level Meter" && n["viewer"].toString()!=viewer && !n.hasProperty("widthPixels"))
                        n.setProperty("widthPixels",216,nullptr);
                    n.setProperty("viewer",viewer,nullptr);
                }
            });
        });
    }
    void showSources()
    {
        juce::PopupMenu menu;
        auto peers=last?last->sources:std::vector<FoundEndpoint>{};
        juce::StringArray selected; selected.addTokens(current["shown"].toString(),",",""); selected.removeEmptyStrings();
        if (peers.empty()) menu.addItem(1,"No ADI-View Sends found",false);
        for (std::size_t i=0;i<peers.size();++i)
        {
            auto& info=peers[i].info;
            const bool shown=selected.contains(idText(info.projectId));
            juce::String title=juce::String::fromUTF8(info.name.data());
            if (info.rate!=p.sampleRate()) title+=" (different sample rate)";
            else if (info.connectedReceiver && info.connectedReceiver!=p.liveId) title+=" (another ADI-View)";
            menu.addColouredItem(static_cast<int>(i+1),title,juce::Colour(info.colour),shown || (selected.size()<16 && info.rate==p.sampleRate() &&
                                 (!info.connectedReceiver || info.connectedReceiver==p.liveId)),shown);
        }
        juce::PopupMenu alignMenu;
        for (std::size_t i=0;i<peers.size();++i)
        {
            const auto& peer=peers[i];
            if (!selected.contains(idText(peer.info.projectId))) continue;
            const auto key="delay"+idText(peer.info.projectId);
            const double ms=current.getProperty(key,0.);
            juce::PopupMenu actions;
            actions.addItem(1000+static_cast<int>(i),"Measure from audio");
            actions.addItem(2000+static_cast<int>(i),"Earlier by one sample");
            actions.addItem(3000+static_cast<int>(i),"Later by one sample");
            actions.addItem(4000+static_cast<int>(i),"Reset to zero");
            alignMenu.addSubMenu(juce::String::fromUTF8(peer.info.name.data())+" ("+juce::String(ms,3)+" ms)",actions);
        }
        juce::PopupMenu layerOrder;
        for (std::size_t i=0;i<peers.size();++i) {
            const auto index=selected.indexOf(idText(peers[i].info.projectId));
            if (index<0) continue;
            juce::PopupMenu move;
            move.addItem(5000+static_cast<int>(i),"Move earlier",index>0);
            move.addItem(6000+static_cast<int>(i),"Move later",index+1<selected.size());
            layerOrder.addSubMenu(juce::String(index+1)+". "+juce::String::fromUTF8(peers[i].info.name.data()),move);
        }
        if (layerOrder.getNumItems()) menu.addSubMenu("Layer order",layerOrder);
        juce::PopupMenu channels;
        std::vector<std::uint64_t> channelSources;
        const auto addChannelMenu=[&](std::uint64_t projectId,const juce::String& name) {
            const auto selectedChannel=readScopeChannel(current,projectId);
            const int base=7000+static_cast<int>(channelSources.size())*scopeChannelCount;
            channelSources.push_back(projectId);
            juce::PopupMenu choices;
            for (int ch=0;ch<scopeChannelCount;++ch) choices.addItem(base+ch,scopeChannelNames[static_cast<size_t>(ch)],true,ch==static_cast<int>(selectedChannel));
            channels.addSubMenu(name,choices);
        };
        addChannelMenu(0,"This track");
        for (const auto& peer:peers) if (selected.contains(idText(peer.info.projectId)))
            addChannelMenu(peer.info.projectId,juce::String::fromUTF8(peer.info.name.data()));
        menu.addSubMenu("Layer Scope channels",channels);
        if (alignMenu.getNumItems())
        {
            menu.addSeparator(); menu.addSubMenu("Time alignment",alignMenu);
            if (alignFeedback<0) menu.addItem(990,"No distinct match in recent audio",false);
        }
        const auto opened=p.settingsVersion.load();
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(sources),
            [self=juce::Component::SafePointer(this),peers=std::move(peers),channelSources=std::move(channelSources),opened](int result)
        {
            if (!self || result<1) return;
            if (result>=7000) {
                if (self->p.settingsVersion.load()!=opened) return;
                const auto index=static_cast<size_t>((result-7000)/scopeChannelCount);
                if (index<channelSources.size()) self->change([&](auto& state){
                    const int choice=(result-7000)%scopeChannelCount;
                    if (choice!=static_cast<int>(readScopeChannel(state,channelSources[index])))
                        state.setProperty(scopeChannelKey(channelSources[index]),choice,nullptr);
                });
                return;
            }
            if (result>=1000)
            {
                const auto which=static_cast<std::size_t>(result%1000);
                if (which>=peers.size()) return;
                const auto& peer=peers[which];
                if(result/1000==5 || result/1000==6) {
                    self->change([&](auto& state) {
                        juce::StringArray list; list.addTokens(state["shown"].toString(),",",""); list.removeEmptyStrings();
                        const auto from=list.indexOf(idText(peer.info.projectId));
                        const auto to=from+(result/1000==5 ? -1 : 1);
                        if (from<0 || to<0 || to>=list.size()) return;
                        list.move(from,to);
                        state.setProperty("shown",list.joinIntoString(","),nullptr);
                    });
                    return;
                }
                if (!self->worker || self->p.sampleRate()<=0) return;
                if (result/1000==1) self->worker->align(peer.liveId);
                else self->change([&](auto& state)
                {
                    auto key="delay"+idText(peer.info.projectId);
                    const double ms=state.getProperty(key,0.);
                    const double step=1000./self->p.sampleRate();
                    state.setProperty(key,result/1000==4?0.:juce::jlimit(-100.,100.,ms+(result/1000==3?step:-step)),nullptr);
                });
                return;
            }
            if (result>static_cast<int>(peers.size())) return;
            const auto id=idText(peers[static_cast<std::size_t>(result-1)].info.projectId);
            self->change([&](auto& s)
            {
                juce::StringArray list; list.addTokens(s["shown"].toString(),",",""); list.removeEmptyStrings();
                if (list.contains(id)) list.removeString(id); else if (list.size()<16) list.add(id);
                s.setProperty("shown",list.joinIntoString(","),nullptr);
            });
        });
    }
    juce::String meterPane;
    unsigned displayedWeights{};
    std::map<juce::String,std::unique_ptr<juce::TextButton>> meterButtons;
    static constexpr std::array<const char*,5> soloNames{"Stereo","Solo Left","Solo Right","Solo Mid","Solo Side"};

    static constexpr std::array<const char*,4> weightNames{"Flat","A","C","K"};
    void updateMeterLabels()
    {
        const auto selection = p.referenceMonitor.selection();
        for (auto& [id, button] : meterButtons)
        {
            const bool active = id == meterPane && selection.localListen();
            juce::String title="Listen";
            if (active) {
                if (selection.meterSolo()!=MeterSolo::stereo) title=soloNames[static_cast<size_t>(selection.meterSolo())];
                else title="Filter";
                if (selection.filterListen()>=0) title+=" "+juce::String(weightNames[static_cast<size_t>(selection.filterListen())]);
            }
            button->setButtonText(title);
            button->setColour(juce::TextButton::buttonColourId,active ? juce::Colour(0xffa34350) : panel);
        }
    }
    void clearMeterSolo()
    {
        if (meterPane.isEmpty()) return;
        meterPane.clear();
        p.referenceMonitor.setMeterSolo(MeterSolo::stereo);
        updateMeterLabels();
    }
    void chooseMeterSolo(const juce::String& id)
    {
        const auto node=findPane(screen,id);
        const int weight=std::clamp(int(node.getProperty("meterWeighting",0)),0,3);
        const auto selected=id==meterPane ? p.referenceMonitor.selection() : ReferenceMonitor::Selection{};
        juce::PopupMenu menu,weighting;
        for (size_t i=0; i<weightNames.size(); ++i)
            weighting.addItem(20+static_cast<int>(i),weightNames[i],true,static_cast<int>(i)==weight);
        menu.addSubMenu("Meter weighting",weighting);
        menu.addSeparator();
        for (size_t i=0; i<soloNames.size(); ++i)
            menu.addItem(static_cast<int>(i+1),soloNames[i],true,static_cast<size_t>(selected.meterSolo())==i);
        menu.addItem(10,"Filter listen",true,selected.filterListen()>=0);
        const auto opened = p.settingsVersion.load();
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(meterButtons.at(id).get()),
            [self=juce::Component::SafePointer(this),id,opened,weight,selected](int result)
        {
            if (!self || result==0 || !self->isShowing() || self->p.settingsVersion.load()!=opened ||
                !self->meterButtons.contains(id)) return;
            if (result>=20 && result<24) {
                self->change([&](auto& state) {
                    auto target=findPane(active(state),id);
                    if (target.isValid() && target["viewer"].toString()=="Level Meter")
                        target.setProperty("meterWeighting",result-20,nullptr);
                });
                return;
            }
            const auto wanted=result==10 ? selected.meterSolo() : static_cast<MeterSolo>(result-1);
            const int filter=result==10 ? (selected.filterListen()>=0 ? -1 : weight) : selected.filterListen();
            if (wanted==MeterSolo::stereo && filter<0) {self->clearMeterSolo();return;}
            if (self->p.isNonRealtime()) return;
            self->cancelSync();
            self->cancelMatch();
            self->p.referenceMonitor.configure({});
            self->p.fileAudition.close();
            self->p.monitorPane.clear();
            self->meterPane = id;
            self->p.referenceMonitor.setMeterListen(wanted,filter);
            self->updateMeterLabels();
            self->placeReferenceBars();
            self->repaint();
        });
    }
    void placeMeterButtons()
    {
        std::erase_if(meterButtons,[this](const auto& entry) {
            return std::none_of(tiles.begin(),tiles.end(),[&](const auto& tile) {
                return tile.type=="Level Meter" && tile.id==entry.first;
            });
        });
        if (meterPane.isNotEmpty() && !meterButtons.contains(meterPane)) clearMeterSolo();
        for (const auto& tile : tiles)
        {
            if (tile.type != "Level Meter") continue;
            if (tile.id==meterPane) {
                const auto selection=p.referenceMonitor.selection();
                if (selection.filterListen()>=0 && selection.filterListen()!=tile.meterWeighting)
                    p.referenceMonitor.setMeterListen(selection.meterSolo(),tile.meterWeighting);
            }
            auto& button = meterButtons[tile.id];
            if (!button)
            {
                button = std::make_unique<juce::TextButton>();
                button->setTitle("Level Meter listening channel");
                button->setTooltip("Choose the RMS weighting, or listen to a channel or weighting filter on this track.");
                button->onClick = [this,id=tile.id]{ chooseMeterSolo(id); };
                addAndMakeVisible(*button);
            }
            auto header = tile.area.withHeight(28).reduced(3,2);
            if (editMode.getToggleState()) header.removeFromRight(28);
            button->setBounds(header.removeFromRight(std::min(78,header.getWidth()/2)));
        }
        updateMeterLabels();
    }
    std::map<juce::String,ReferenceBank> references;
    std::map<juce::String,std::unique_ptr<ReferenceBar>> referenceBars;
    void placeReferenceBars()
    {
        std::erase_if(referenceBars,[this](const auto& entry)
        {
            return std::none_of(tiles.begin(),tiles.end(),[&](const auto& t){return t.id==entry.first && t.type=="Reference";});
        });
        for(const auto& tile:tiles)
        {
            if(tile.type!="Reference")continue;
            const auto id=tile.id;
            auto& bar=referenceBars[id];
            if(!bar)
            {
                bar=std::make_unique<ReferenceBar>();addAndMakeVisible(*bar);
                bar->onSlot=[this,id](int slot)
                {
                    change([&](auto& tree){findPane(active(tree),id).setProperty("referenceSlot",slot,nullptr);});
                };
                bar->onHear=[this,id](bool hear)
                {
                    monitor(findPane(screen,id),hear);placeReferenceBars();repaint();
                };
                bar->onSync=[this,id]
                {
                    if(syncPane==id){cancelSync();placeReferenceBars();return;}
                    cancelSync();cancelMatch();
                    const auto node=findPane(screen,id);
                    syncSlot=ReferenceBank::selected(node);
                    syncFile=node[ReferenceBank::pathKey(syncSlot)].toString();
                    syncLoop=FileLoop::selected(node,syncSlot);
                    priorOffset=FileAudition::slotOffset(node,syncSlot);
                    syncPane=id;
                    p.fileAudition.sync.start(syncFile,p.sampleRate());
                    messagePane=id;messageSlot=syncSlot;messageFile=syncFile;
                    matchMessage="Listening for ten seconds";
                    placeReferenceBars();repaint();
                };
                bar->onClearSync=[this,id]
                {
                    change([&](auto& tree){auto node=findPane(active(tree),id);
                        FileAudition::setSlotOffset(node,ReferenceBank::selected(node),{});});
                };
                bar->onMatch=[this,id]
                {
                    if(matchPane==id) { cancelMatch(); placeReferenceBars(); repaint(); return; }
                    cancelSync();cancelMatch();
                    const auto node=findPane(screen,id);
                    matchPane=id;matchSlot=ReferenceBank::selected(node);
                    originalMatchGain=FileAudition::slotGain(node,matchSlot);
                    matchFile=node[ReferenceBank::pathKey(matchSlot)].toString();
                    matchLoop=FileLoop::read(node,matchSlot,FileLoop::selected(node,matchSlot));
                    const bool hear=p.monitorPane==id && p.fileAudition.hearing();
                    p.monitorPane=id;
                    p.fileAudition.setGain(FileAudition::slotGain(node,matchSlot));
                    p.fileAudition.startMatch(matchFile,p.sampleRate(),matchLoop,hear,bool(node.getProperty("keepB",false)),FileAudition::slotOffset(node,matchSlot));
                    p.fileAudition.showLiveCurve(bool(node.getProperty("referenceLive",true)));
                    matchMessage.clear(); messagePane=id;
                    placeReferenceBars(); repaint();
                };
                bar->onPreviewGain=[this,id](double db)
                {
                    if (p.monitorPane==id)p.fileAudition.setGain(db);
                };
                bar->onGain=[this,id](double db)
                {
                    const auto node=findPane(screen,id);
                    const int slot=ReferenceBank::selected(node);
                    if(std::abs(FileAudition::slotGain(node,slot)-db)<.049)return;
                    change([&](auto& tree){auto target=findPane(active(tree),id);FileAudition::setSlotGain(target,slot,db);});
                };
                bar->onLoop=[this,id](int letter)
                {
                    const auto node=findPane(screen,id);
                    const int slot=ReferenceBank::selected(node);
                    if(!FileLoop::read(node,slot,letter).valid())
                    {
                        editLoop(id,letter,referenceBars.at(id)->getScreenBounds());return;
                    }
                    change([&](auto& tree)
                    {
                        auto target=findPane(active(tree),id);
                        FileLoop::select(target,slot,FileLoop::selected(target,slot)==letter?-1:letter);
                    });
                };
            }
            const auto node=findPane(screen,id);
            const int slot=ReferenceBank::selected(node);
            const auto path=node[ReferenceBank::pathKey(slot)].toString();
            auto barSpace=tile.area.reduced(6,4);
            bar->setBounds(barSpace.removeFromBottom(ReferenceBar::preferredHeight(barSpace.getWidth())));
            bar->show(node,juce::File::isAbsolutePath(path) && !juce::File(path).hasFileExtension("adiguide"),
                      p.monitorPane==id && p.fileAudition.hearing(),FileLoop::selected(node,slot),matchPane==id,syncPane==id);
        }
    }
    juce::String syncPane,syncFile;
    int syncSlot{},syncLoop{};
    std::optional<double> priorOffset;
    void cancelSync()
    {
        p.fileAudition.sync.cancel();
        if(syncPane.isNotEmpty()){messagePane.clear();matchMessage.clear();}
        syncPane.clear();
    }
    void pollSync()
    {
        if(syncPane.isEmpty())return;
        auto node=findPane(screen,syncPane);
        if(!references.contains(syncPane) || !node.isValid() || node["viewer"].toString()!="Reference" ||
            ReferenceBank::selected(node)!=syncSlot || FileLoop::selected(node,syncSlot)!=syncLoop ||
            FileAudition::slotOffset(node,syncSlot)!=priorOffset || node[ReferenceBank::pathKey(syncSlot)].toString()!=syncFile)
        {cancelSync();placeReferenceBars();return;}
        auto result=p.fileAudition.sync.poll();
        using State=ReferenceSync::State;
        if(result.state==State::listening)return;
        if(result.state==State::searching)
        {
            if(matchMessage!="Searching the reference"){matchMessage="Searching the reference";repaint();}
            return;
        }
        const auto id=syncPane;
        cancelSync();
        messagePane=id;messageSlot=syncSlot;messageFile=syncFile;
        if(result.state==State::matched)
        {
            change([&](auto& tree){auto target=findPane(active(tree),id);
                FileAudition::setSlotOffset(target,syncSlot,result.offsetSeconds);});
            matchMessage="Reference aligned";
        }
        else if(result.state==State::noMatch)matchMessage="No distinct match";
        else if(result.state==State::unreadable)matchMessage="Cannot read this reference";
        else matchMessage="Sync needs ten seconds of continuous playback";
        placeReferenceBars();repaint();
    }
    juce::String matchPane,matchFile,messagePane,matchMessage;
    int matchSlot{}, messageSlot{-1};
    float originalMatchGain{};
    juce::String messageFile;
    FileLoop matchLoop;
    void cancelMatch()
    {
        p.fileAudition.cancelMatch();
        matchPane.clear();matchFile.clear();matchMessage.clear();messagePane.clear();
    }
    void pollMatch()
    {
        if(matchPane.isEmpty())return;
        const auto id=matchPane;
        const auto node=findPane(screen,id);
        const int slot=ReferenceBank::selected(node);
        if (!node.isValid() || node["viewer"].toString()!="Reference" || p.monitorPane!=id || slot!=matchSlot ||
            FileAudition::slotGain(node,slot)!=originalMatchGain || node[ReferenceBank::pathKey(slot)].toString()!=matchFile ||
            FileLoop::read(node,slot,FileLoop::selected(node,slot))!=matchLoop || !references.contains(id))
        {
            cancelMatch();placeReferenceBars();return;
        }
        const auto result=p.fileAudition.matchResult();
        using State=FileAudition::MatchState;
        if(result.state==State::measuring)return;
        cancelMatch();
        messagePane=id;messageSlot=slot;messageFile=node[ReferenceBank::pathKey(slot)].toString();
        if(result.state==State::matched)
        {
            matchMessage="Matched "+juce::String(result.gainDb,1)+" dB";
            if(std::abs(FileAudition::slotGain(node,slot)-result.gainDb)>=.049)
                change([&](auto& tree){auto target=findPane(active(tree),id);FileAudition::setSlotGain(target,slot,result.gainDb);});
        }
        else if(result.state==State::belowGate)matchMessage="Too quiet to match";
        else if(result.state==State::tooShort)matchMessage="Five seconds of reference audio needed";
        else matchMessage="Measurement interrupted";
        placeReferenceBars();repaint();
    }
    bool referenceLayoutChanged = true;
    bool lastHearFile {};
    std::shared_ptr<const FileAudition::Curve> lastFileCurve;
    inline static const juce::StringArray scopeDisplays {"Overlay","Stacked","Grid","Sum","Difference"};
    static constexpr std::array<double,5> gammaValues{.5,.75,1.,1.5,2.};
    std::map<std::string,SpectrogramImage> spectrograms;
    void updateReferences()
    {
        if (referenceLayoutChanged)
        {
            std::erase_if(references,[this](const auto& entry)
            {
                return std::none_of(tiles.begin(),tiles.end(),[&](const auto& tile)
                    { return tile.type=="Reference" && tile.id==entry.first; });
            });
            for (const auto& tile:tiles)
            {
                if (tile.type!="Reference") continue;
                const auto node=findPane(screen,tile.id);
                const int slot=ReferenceBank::selected(node);
                references[tile.id].select(slot,node[ReferenceBank::pathKey(slot)].toString());
            }
            if (p.monitorPane.isNotEmpty())
            {
                auto node=findPane(screen,p.monitorPane);
                if (node.isValid() && node["viewer"].toString()=="Reference")
                    monitor(node,p.fileAudition.hearing());
                else {p.referenceMonitor.configure({}); p.fileAudition.close(); p.monitorPane.clear();}
            }
            referenceLayoutChanged=false;
        }
        pollMatch();
        pollSync();
        const bool hearing=p.fileAudition.hearing();
        const auto curve=p.monitorPane.isNotEmpty()?p.fileAudition.liveCurve():nullptr;
        if(hearing!=lastHearFile || curve!=lastFileCurve)
        {
            if(hearing!=lastHearFile) placeReferenceBars();
            lastHearFile=hearing;
            lastFileCurve=curve;
            for(const auto& tile:tiles)
                if(tile.id==p.monitorPane) {repaint(tile.area);break;}
        }
        for (auto& [id,bank]:references)
            if (bank.poll())
                for (const auto& tile:tiles)
                    if (tile.id==id) { repaint(tile.area); break; }
    }
    void monitor(const juce::ValueTree&,bool hear);
    void hideReference();
    void editAnalysisBand(const juce::String& id,unsigned opened);
    void editScopeFrequency(const juce::String& id,unsigned opened);
    void editLoop(const juce::String&,int letter,Box anchor);
    void chooseReference(const juce::String& id,int choice);
    void setReferenceFile(const juce::String& id,int slot,const juce::File&,bool select=false);
    void drawReference(juce::Graphics&,const juce::String&,Box,Box);
    void showLayoutMenu();
    void drawPlot(juce::Graphics&,const juce::String&,Box,const juce::String& scopeDisplay={},const SpectrumDisplay& spectrum={},const SpectrumLayers* fixed=nullptr,bool cursor=true,const ScopeWindow* scopeWindow=nullptr,int meterWeighting=0,bool splitChannels=false,ScopeLine line=ScopeLine::Smooth,const ScopeWaveAssets* frozenAudio=nullptr,bool showScopePeaks=true,const juce::String& scopePane={},bool frequencyColour=false,const SpectrumPeakHold* spectrumHold=nullptr);
    Box cursorArea;
    std::map<std::string,int> rowOffsets;
    Processor& p;
    std::unique_ptr<Worker> worker;
    unsigned seenAlign {};
    int alignFeedback=0;
    std::shared_ptr<const DisplayFrame> last;
    juce::ValueTree current,screen;
    unsigned version {};
    juce::TextButton editMode{"Edit layout"},sources{"Sources"},layoutMenu{"Layouts"},strip{"Readouts"},undo{"Undo"},redo{"Redo"};
    adi::PresetBar presetBar;
    std::unique_ptr<juce::FileChooser> chooser;
    std::vector<std::unique_ptr<ScreenTab>> tabs;
    void screenMenu(int index);
    void confirmScreenChange(int index,bool reset);
    void openLayoutFile(const juce::File& file)
    {
        auto next=p.settings();
        if (applyScreenLayout(next,readScreenLayout(file))) change([&](auto& state){state=next;});
        else juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Open layout","This layout could not be read.");
    }
    History undoStack,redoStack;
    std::vector<Tile> tiles;
    std::vector<Divider> dividers;
    juce::String dragged;
    std::uint64_t dragVersion{};
    Box dockOutline;
    std::vector<SplitLimits> splitLimits;
    int minScreenWidth=960,minScreenHeight=560;
    void setDockOutline(Box next) {
        if (next==dockOutline) return;
        if (!dockOutline.isEmpty()) repaint(dockOutline);
        dockOutline=next;
        if (!next.isEmpty()) repaint(next);
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (dockOutline.isEmpty()) return;
        g.setColour(accent.withAlpha(.13f));
        g.fillRect(dockOutline);
        g.setColour(accent);
        g.drawRect(dockOutline,2);
    }
    std::optional<Divider> resizing;
};
void ViewEditor::dragScopeFiles()
{
    const auto captured=frozenPlots.find(fileDragId);
    const auto asset=ScopeWaveAssets::at(findPane(screen,fileDragId));
    if (captured==frozenPlots.end() || !asset || !captured->second.layers ||
        captured->second.layers->size()!=asset->lanes.size()) {cancelFileDrag();return;}
    std::vector<ScopeDragLane> tracks;
    for (std::size_t i=0;i<asset->lanes.size();++i) {
        const auto& layer=captured->second.layers->at(i);
        const auto& audio=asset->lanes[i];
        if (!audio.wave || !hasScope(layer)) continue;
        const auto bounds=scopeAudioRange(layer.picture->scope,captured->second.window);
        if (std::max(audio.wave->begin(),bounds.first)<std::min(audio.wave->end(),bounds.end))
            tracks.push_back({juce::String::fromUTF8(layer.name.c_str()),audio,layer.picture->sampleRate,bounds});
    }
    if (tracks.empty()) {cancelFileDrag();return;}
    fileDragCanceled=std::make_shared<std::atomic<bool>>(false);
    if (!exportPool) exportPool=std::make_unique<juce::ThreadPool>(1);
    exportPool->addJob(std::function<void()>([self=juce::Component::SafePointer(this),tracks=std::move(tracks),
                                              cancel=fileDragCanceled,failed=exportFailed] {
        auto files=std::make_shared<ScopeDragFiles>();
        const auto root=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("ADI/ADI-View/Exports");
        if (!files->prepare(root,tracks,*cancel)) {if (!cancel->load()) failed->store(true);return;}
        juce::MessageManager::callAsync([self,cancel,files,failed] {
            if (!self || cancel->load() || !juce::ModifierKeys::getCurrentModifiersRealtime().isLeftButtonDown()) return;
            const bool ok=files->handOff([&](const juce::StringArray& names) {
                return juce::DragAndDropContainer::performExternalDragDropOfFiles(names,false,self.getComponent());
            });
            if (!ok) failed->store(true);
        });
    }));
}
void ViewEditor::exportScope(const juce::String& id,std::size_t lane)
{
    const auto frozen=frozenPlots.find(id);
    const auto asset=ScopeWaveAssets::at(findPane(screen,id));
    if (!asset || lane>=asset->lanes.size() || frozen==frozenPlots.end() || !frozen->second.layers ||
        lane>=frozen->second.layers->size()) return;
    const auto stored=asset->lanes[lane];
    const auto& layer=frozen->second.layers->at(lane);
    if (!stored.wave || !hasScope(layer)) return;
    const auto range=scopeAudioRange(layer.picture->scope,frozen->second.window);
    if (range.empty() || range.end<=stored.wave->begin() || range.first>=stored.wave->end()) return;
    const auto name=juce::File::createLegalFileName(juce::String::fromUTF8(layer.name.c_str()));
    const double rate=layer.picture->sampleRate;
    chooser=std::make_unique<juce::FileChooser>("Export frozen waveform",juce::File::getSpecialLocation(
        juce::File::userDocumentsDirectory).getChildFile((name.isEmpty()?juce::String("Scope"):name)+".wav"),"*.wav");
    chooser->launchAsync(juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::saveMode|
        juce::FileBrowserComponent::warnAboutOverwriting,
        [self=juce::Component::SafePointer(this),stored,range,rate](const auto& dialog) {
            const auto chosen=dialog.getResult();
            if (!self || chosen==juce::File{}) return;
            const auto target=chosen.withFileExtension(".wav");
            if (!self->exportPool) self->exportPool=std::make_unique<juce::ThreadPool>(1);
            auto failed=self->exportFailed;
            self->exportPool->addJob(std::function<void()>([target,stored,range,rate,failed]() {
                if (!writeScopeWave(target,rate,stored.channel,*stored.wave,range)) failed->store(true);
            }));
        });
}
void ViewEditor::exportSpectrum(const Tile& tile,bool png)
{
    const auto* source=layersFor(tile);
    if (!source) return;
    // Acquire immutable spectra at the click. A file dialog can stay open across a seek or rate change.
    auto layers=std::make_shared<SpectrumLayers>();
    for (const auto& layer:*source)
        if (hasSpectrum(layer)) layers->push_back(layer);
    if (layers->empty()) return;
    juce::Image image;
    if (png)
    {
        const auto holdIt=!tile.held && tile.spectrum.peakHold ? spectrumPeakHolds.find(tile.id) : spectrumPeakHolds.end();
        const auto* holdPtr=holdIt!=spectrumPeakHolds.end() ? &holdIt->second.hold : nullptr;
        const auto width=juce::jlimit(320,2400,tile.area.getWidth());
        const auto height=juce::jlimit(180,1400,tile.area.getHeight());
        image=juce::Image(juce::Image::RGB,width,height,true);
        juce::Graphics graphics(image);
        graphics.fillAll(well);
        drawPlot(graphics,"Spectrum",image.getBounds().reduced(8),{},tile.spectrum,layers.get(),false,
                 nullptr,0,false,ScopeLine::Smooth,nullptr,true,{},false,holdPtr);
    }
    const juce::String extension=png ? ".png" : ".csv";
    chooser=std::make_unique<juce::FileChooser>("Export spectrum",juce::File::getSpecialLocation(
        juce::File::userDocumentsDirectory).getChildFile("Spectrum"+extension),"*"+extension);
    chooser->launchAsync(juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::saveMode|
        juce::FileBrowserComponent::warnAboutOverwriting,
        [self=juce::Component::SafePointer(this),layers,image,extension,png](const auto& dialog)
        {
            const auto selected=dialog.getResult();
            if (!self || selected==juce::File{}) return;
            const auto target=selected.withFileExtension(extension);
            if (!self->exportPool) self->exportPool=std::make_unique<juce::ThreadPool>(1);
            auto failed=self->exportFailed;
            self->exportPool->addJob(std::function<void()>([target,layers,image,png,failed]()
            {
                juce::TemporaryFile temporary(target);
                bool ok=false;
                if (auto stream=temporary.getFile().createOutputStream())
                {
                    ok=png ? juce::PNGImageFormat().writeImageToStream(image,*stream) : writeSpectrumCsv(*stream,*layers);
                    stream->flush();
                    ok=ok && stream->getStatus().wasOk();
                }
                if (!ok || !temporary.overwriteTargetFileWithTemporary()) failed->store(true);
            }));
        });
}
void ViewEditor::monitor(const juce::ValueTree& node,bool hear)
{
    if(!node.isValid() || node["viewer"].toString()!="Reference")return;
    clearMeterSolo();
    const int slot=ReferenceBank::selected(node);
    const auto path=node[ReferenceBank::pathKey(slot)].toString();
    const auto id=node["id"].toString();
    if(!matchPane.isEmpty() && matchPane!=id)cancelMatch();
    const auto options=readMonitor(node);
    p.monitorPane=id;
    p.referenceMonitor.configure(options);
    p.fileAudition.setGain(FileAudition::slotGain(node,slot));
    p.fileAudition.configure(path,p.sampleRate(),FileLoop::read(node,slot,FileLoop::selected(node,slot)),
                             hear,bool(node.getProperty("keepB",false)),FileAudition::slotOffset(node,slot));
    p.fileAudition.showLiveCurve(bool(node.getProperty("referenceLive",true)));
}
void ViewEditor::hideReference()
{
    bandDrag.reset();
    p.referenceMonitor.configure({});
    cancelSync();
    cancelMatch();
    p.fileAudition.showLiveCurve(false);
    if(p.monitorPane.isEmpty())return;
    const auto n=findPane(screen,p.monitorPane);
    if(!n.isValid() || bool(n.getProperty("backToA",true)) || !p.fileAudition.hearing())
    {
        p.fileAudition.close();p.monitorPane.clear();
    }
}
void ViewEditor::editLoop(const juce::String& id,int letter,Box anchor)
{
    const auto node=findPane(screen,id);
    const auto entry=references.find(id);
    if(!node.isValid() || entry==references.end())return;
    const auto [length,rate]=entry->second.metadata();
    if(length<=0 || rate<=0.)return;
    const int slot=ReferenceBank::selected(node);
    const auto path=node[ReferenceBank::pathKey(slot)].toString();
    auto form=std::make_unique<ReferenceRangeEditor>(letter,FileLoop::read(node,slot,letter),length,rate,
        [self=juce::Component::SafePointer(this),id,slot,letter,path](FileLoop range){
            if(!self)return;
            self->change([&](auto& tree)
            {
                auto target=findPane(active(tree),id);
                if(!target.isValid() || target["viewer"].toString()!="Reference" ||
                    ReferenceBank::selected(target)!=slot || target[ReferenceBank::pathKey(slot)].toString()!=path)return;
                FileLoop::write(target,slot,letter,range);
                if(range.valid())FileLoop::select(target,slot,letter);
            });
        });
    juce::CallOutBox::launchAsynchronously(std::move(form),getLocalArea(nullptr,anchor),this).setDismissalMouseClicksAreAlwaysConsumed(true);
}
void ViewEditor::chooseReference(const juce::String& id,int choice)
{
    auto folder=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("ADI/ADI-View/Guides");
    const bool saving=choice==6;
    const bool audio=choice==4;
    std::shared_ptr<const FileProfile> source;
    const auto node=findPane(screen,id);
    if (!node.isValid() || node["viewer"].toString()!="Reference") return;
    const auto slot=ReferenceBank::selected(node);
    if (saving)
    {
        const auto it=references.find(id);
        if (it==references.end() || !(source=it->second.picture()) || folder.createDirectory().failed()) return;
    }
    const auto title=audio?"Choose reference audio":saving?"Save measured guide":"Open measured guide";
    chooser=std::make_unique<juce::FileChooser>(title,audio?juce::File{}:folder,
        audio?"*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3":"*.adiguide");
    chooser->launchAsync(juce::FileBrowserComponent::canSelectFiles|(saving?
        juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::warnAboutOverwriting:juce::FileBrowserComponent::openMode),
        [self=juce::Component::SafePointer(this),id,slot,saving,source](const auto& dialog)
    {
        auto file=dialog.getResult();
        if (!self || file==juce::File{}) return;
        if (saving)
        {
            if (!source->saveGuide(file.withFileExtension(".adiguide")))
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Save guide","Could not write this file.");
            return;
        }
        self->setReferenceFile(id,slot,file);
    });
}
void ViewEditor::setReferenceFile(const juce::String& id,int slot,const juce::File& file,bool select)
{
    const auto path=file.getFullPathName();
    change([&](auto& state)
    {
        for(auto screenState:state)
        {
            auto target=findPane(screenState,id);
            if(!target.isValid() || target["viewer"].toString()!="Reference") continue;
            const auto key=ReferenceBank::pathKey(slot);
            if(select)target.setProperty("referenceSlot",slot,nullptr);
            if(target[key].toString()!=path)
            {
                FileLoop::clearSlot(target,slot);
                target.setProperty(key,path,nullptr);
            }
            return;
        }
    });
}
void ViewEditor::drawReference(juce::Graphics& g,const juce::String& id,Box plot,Box title)
{
    const auto it=references.find(id);
    const auto sample=it==references.end() ? nullptr : it->second.picture();
    const auto node=findPane(screen,id);
    const auto live=(p.monitorPane==id && bool(node.getProperty("referenceLive",true)))?p.fileAudition.liveCurve():nullptr;
    const auto options=bandDrag && bandDrag->id==id ? bandDrag->options : readMonitor(node);
    if (options.band && !plot.isEmpty())
    {
        const auto x=[&](int hz){return plot.getX()+juce::roundToInt(plot.getWidth()*std::log(hz/20.)/referenceSpan());};
        const int lo=x(options.low),hi=x(options.high);
        g.setColour(accent.withAlpha(.10f));
        g.fillRect(Box(lo,plot.getY(),hi-lo,plot.getHeight()));
        g.setColour(accent);
        for (const int boundary:{lo,hi})
        {
            g.drawVerticalLine(boundary,static_cast<float>(plot.getY()),static_cast<float>(plot.getBottom()));
            g.fillRoundedRectangle(static_cast<float>(boundary)-3.f,static_cast<float>(plot.getY()+2),6.f,12.f,2.f);
        }
        if (bandDrag && bandDrag->id==id)
            text(g,juce::String(options.low)+" – "+juce::String(options.high)+" Hz",plot.withHeight(18).reduced(5,0),12,accent,juce::Justification::centredRight);
    }
    if (!sample && !live)
    {
        const bool loading=it!=references.end() && it->second.loading();
        text(g,loading ? "Reading reference…" : "Choose reference audio or a saved guide from the pane menu",title,13,muted);
        return;
    }
    if (!live && !sample->usable()) {text(g,sample->error,title,13,ink); return;}
    const juce::Colour tint(0xffd7a6f5);
    const auto error=p.monitorPane==id?p.fileAudition.error():juce::String{};
    auto name=sample?sample->name:juce::File(node[ReferenceBank::pathKey(ReferenceBank::selected(node))].toString()).getFileName();
    if(matchPane==id) name+="  Measuring 5 s";
    else if(messagePane==id && messageSlot==ReferenceBank::selected(node) &&
            messageFile==node[ReferenceBank::pathKey(messageSlot)].toString() && matchMessage.isNotEmpty())
        name+="  "+matchMessage;
    text(g,error.isNotEmpty()?error:name+(live?"  Live":"  Avg"),title,13,tint);
    const auto area=plot.toFloat();
    const double maximum=std::min(24000.,p.sampleRate()*.5);
    if (maximum<=20 || area.isEmpty()) return;
    const double logSpan=std::log(maximum/20.);
    const auto fileSlot=ReferenceBank::selected(node);
    const bool guide=juce::File(node[ReferenceBank::pathKey(fileSlot)].toString()).hasFileExtension("adiguide");
    const float gainDb=guide?0.f:FileAudition::slotGain(node,fileSlot);
    const auto y=[&](float db){return area.getBottom()-area.getHeight()*juce::jlimit(0.f,1.f,(db+gainDb+96.f)/96.f);};
    juce::Path trace,range;
    size_t drawn=0;
    const auto spacing=area.getWidth()*static_cast<float>(std::log(1000.)/(logSpan*(FileProfile::points-1)));
    const auto x=[&](size_t i){return area.getX()+float(i)*spacing;};
    for (;drawn<FileProfile::points && x(drawn)<=area.getRight();++drawn)
    {
        auto px=x(drawn);
        const auto value=live?live->db[drawn]:sample->average[drawn];
        if (!drawn) {trace.startNewSubPath(px,y(value));if(!live)range.startNewSubPath(px,y(sample->high[drawn]));}
        else {trace.lineTo(px,y(value));if(!live)range.lineTo(px,y(sample->high[drawn]));}
    }
    if(!live)
    {
        for (auto i=drawn;i>0;--i)range.lineTo(x(i-1),y(sample->low[i-1]));
        range.closeSubPath();g.setColour(tint.withAlpha(.12f));g.fillPath(range);
    }
    g.setColour(tint);g.strokePath(trace,juce::PathStrokeType(1.4f));
}
void ViewEditor::screenMenu(int index)
{
    const auto captured=p.settingsVersion.load();
    const auto source=current.getChild(index);
    if (!source.isValid() || captured!=version) return;
    juce::PopupMenu menu;
    menu.addItem(1,"Rename...");
    menu.addItem(2,"Duplicate",tabs.size()<32);
    menu.addItem(3,"Move left",index>0);
    menu.addItem(4,"Move right",index+1<static_cast<int>(tabs.size()));
    menu.addSeparator();
    menu.addItem(5,"Delete...",tabs.size()>1);
    menu.addItem(6,"Reset to its ready-made layout...",factoryLayout(source).isNotEmpty());
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(tabs[static_cast<size_t>(index)].get()),
        [self=juce::Component::SafePointer(this),index,captured](int action)
    {
        if (!self || !action || self->p.settingsVersion.load()!=captured) return;
        if (action==1)
        {
            auto window=std::make_unique<juce::AlertWindow>("Rename screen","",juce::MessageBoxIconType::NoIcon,self.getComponent());
            window->addTextEditor("name",self->current.getChild(index)["name"].toString(),"Name");
            window->addButton("Rename",1,juce::KeyPress(juce::KeyPress::returnKey));
            window->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
            auto* dialog=window.release();
            dialog->enterModalState(true,juce::ModalCallbackFunction::create([self,index,captured,dialog=juce::Component::SafePointer(dialog)](int answer)
            {
                if (!self || !dialog || !answer || self->p.settingsVersion.load()!=captured) return;
                const auto name=dialog->getTextEditorContents("name").trim().substring(0,96);
                if (name.isEmpty()) return;
                self->change([&](auto& state)
                {
                    auto screenNode=state.getChild(index);
                    const auto ready=factoryLayout(screenNode);
                    screenNode.setProperty("factoryLayout",ready.isEmpty() ? juce::String("custom") : ready,nullptr);
                    screenNode.setProperty("name",name,nullptr);
                });
            }),true);
            return;
        }
        if (action==2 || action==3 || action==4)
        {
            self->change([&](auto& state)
            {
                if (action==2) duplicateScreen(state,index);
                else moveScreen(state,index,index+(action==3?-1:1));
            });
            return;
        }
        self->confirmScreenChange(index,action==6);
    });
}

void ViewEditor::confirmScreenChange(int index,bool reset)
{
    const auto captured=p.settingsVersion.load();
    const auto source=current.getChild(index);
    if (captured!=version || !source.isValid()) return;
    const auto name=source["name"].toString();
    juce::AlertWindow::showAsync(juce::MessageBoxOptions{}.withIconType(juce::MessageBoxIconType::QuestionIcon)
        .withTitle(reset?"Reset screen":"Delete screen")
        .withMessage(reset ? "Restore the original layout of "+name+"?" : "Delete "+name+"?")
        .withButton(reset?"Restore":"Delete",1).withButton("Cancel",0).withAssociatedComponent(this),
        [self=juce::Component::SafePointer(this),index,captured,reset](int answer)
    {
        if (!self || !answer || self->p.settingsVersion.load()!=captured) return;
        self->change([&](auto& state)
        {
            if (reset) resetScreen(state.getChild(index));
            else removeScreen(state,index);
        });
    });
}

void ViewEditor::showLayoutMenu()
{
    juce::PopupMenu menu;
    menu.addItem(1,"Add screen",current.getNumChildren()<32);
    menu.addItem(2,"Close screen...",current.getNumChildren()>1);
    menu.addSeparator(); menu.addItem(3,"Save layout…"); menu.addItem(4,"Open layout…");
    menu.addItem(6,"Start new ADI-Views with these screens");
    auto files=layoutDirectory().findChildFiles(juce::File::findFiles,false,"*.adiview");
    files.removeIf([](const juce::File& file){return file.getFileName().equalsIgnoreCase("Startup.adiview");});
    std::sort(files.begin(),files.end(),[](const auto& a,const auto& b)
    {
        return a.getFileNameWithoutExtension().compareNatural(b.getFileNameWithoutExtension())<0;
    });
    if (!files.isEmpty())
    {
        menu.addSectionHeader("User layouts");
        for (int i=0;i<files.size();++i) menu.addItem(100+i,files.getReference(i).getFileNameWithoutExtension());
    }
    menu.addSeparator(); menu.addItem(5,"Restore ready-made screens…");
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(layoutMenu),
        [self=juce::Component::SafePointer(this),files=std::move(files)](int choice)
    {
        if (!self || !choice) return;
        if (choice>=100)
        {
            const int index=choice-100;
            if (index<files.size()) self->openLayoutFile(files.getReference(index));
            return;
        }
        if (choice==2) {self->confirmScreenChange(int(self->current["active"]),false);return;}
        if (choice==1) self->change([&](auto& s)
        {
            juce::ValueTree added("Screen",{{"name","Screen "+juce::String(s.getNumChildren()+1)},{"factoryLayout","custom"}});
            added.appendChild(pane("Spectrum"),nullptr); s.appendChild(added,nullptr);
            s.setProperty("active",s.getNumChildren()-1,nullptr);
        });
        else if (choice==5)
        {
            juce::AlertWindow::showAsync(juce::MessageBoxOptions{}.withIconType(juce::MessageBoxIconType::QuestionIcon)
                .withTitle("Restore screens").withMessage("Replace this layout with the five ready-made screens?")
                .withButton("Restore",1).withButton("Cancel",0).withAssociatedComponent(self.getComponent()),
                [self](int result)
            {
                if (self && result) self->change([](auto& s)
                {
                    auto fresh=initialState(false,1);
                    s.removeAllChildren(nullptr); for (auto child:fresh) s.appendChild(child.createCopy(),nullptr);
                    s.setProperty("active",0,nullptr);
                });
            });
        }
        else if (choice==6)
        {
            if (!saveScreenLayout(layoutDirectory().getChildFile("Startup.adiview"),self->p.settings()))
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Startup layout","Could not save the startup layout.");
        }
        else
        {
            bool saving=choice==3;
            auto folder=layoutDirectory();
            if (saving && folder.createDirectory().failed()) return;
            self->chooser=std::make_unique<juce::FileChooser>(saving?"Save screen layout":"Open screen layout",folder,"*.adiview");
            self->chooser->launchAsync((saving?juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::warnAboutOverwriting:
                juce::FileBrowserComponent::openMode)|juce::FileBrowserComponent::canSelectFiles,[self,saving](const auto& chooser)
            {
                if (!self) return;
                auto f=chooser.getResult(); if (f==juce::File{}) return;
                if (saving)
                {
                    if (!saveScreenLayout(f.withFileExtension(".adiview"),self->p.settings()))
                        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Save layout","Could not save the layout.");
                }
                else
                    self->openLayoutFile(f);
            });
        }
    });
}
static void drawScopeChannels(juce::Graphics& g,juce::Rectangle<float> area,const adiview::AnalysisSnapshot& data,
                              juce::Colour colour,ScopeWindow view,bool splitChannels,bool labelPair,bool combined,
                              ScopeSampleTrace& scratch,const ScopeWaveLayer& audio,ScopeLine line,bool showPeaks,
                              const std::array<ScopePeakOverviewJobs::Result,2>& overview,
                              const std::array<ScopePeakOverviewJobs::Colours,2>& bands)
{
    auto secondArea=area;
    if (splitChannels && !data.scopeRight.empty()) {
        area=secondArea.removeFromTop(secondArea.getHeight()*.5f);
        g.setColour(edge);
        g.drawHorizontalLine(juce::roundToInt(secondArea.getCentreY()),secondArea.getX(),secondArea.getRight());
        if (labelPair && area.getHeight()>=25.f) {
            const auto firstTag=data.scopeMidSide ? "M" : combined ? "1" : "L";
            const auto secondTag=data.scopeMidSide ? "S" : combined ? "2" : "R";
            text(g,firstTag,area.toNearestInt().removeFromTop(13).reduced(3,0),10,colour);
            text(g,secondTag,secondArea.toNearestInt().removeFromTop(13).reduced(3,0),10,colour);
        }
    }
    g.setColour(edge);
    g.drawHorizontalLine(juce::roundToInt(area.getCentreY()),area.getX(),area.getRight());
    if (!data.scopeRight.empty()) drawScopeTrace(g,secondArea,data.scopeRight,colour.interpolatedWith(ink,.55f).withAlpha(.65f),view,scratch,audio,line,true,showPeaks,overview[1].get(),bands[1].get());
    drawScopeTrace(g,area,data.scope,colour,view,scratch,audio,line,false,showPeaks,overview[0].get(),bands[0].get());
}
void ViewEditor::editAnalysisBand(const juce::String& id,unsigned opened)
{
    const auto node=findPane(screen,id);
    const auto type=node["viewer"].toString();
    if (!hasAnalysisBand(type) || node.hasProperty("spectrumHold") || node.hasProperty("spectrogramFreeze") ||
        (type=="Classic Scope" && float(node.getProperty(settingKey(Smexoscope::kFreeze),0.f))>.5f)) return;
    const auto band=readAnalysisBand(node);
    auto window=std::make_unique<juce::AlertWindow>("Analysis filters","Enter a frequency in Hz, or Off.",juce::MessageBoxIconType::NoIcon,this);
    const auto label=[](double v){ return v>0. ? juce::String(v) : juce::String("Off"); };
    window->addTextEditor("low",label(band.lowCut),"Low cut (20 to 2000 Hz)");
    window->addTextEditor("high",label(band.highCut),"High cut (200 to 20000 Hz)");
    window->addButton("Apply",1,juce::KeyPress(juce::KeyPress::returnKey));
    window->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    auto* dialog=window.release();
    dialog->enterModalState(true,juce::ModalCallbackFunction::create(
        [self=juce::Component::SafePointer(this),dialog=juce::Component::SafePointer(dialog),id,opened,type](int answer) {
            if (!self || !dialog || !answer || opened!=self->p.settingsVersion.load()) return;
            const auto parse=[](juce::String input,double lower,double upper)->std::optional<double> {
                input=input.trim();
                if (input.equalsIgnoreCase("Off") || input.isEmpty()) return 0.;
                const auto hz=input.getDoubleValue();
                if (!input.containsOnly("0123456789.") || input.indexOfChar('.')!=input.lastIndexOfChar('.') ||
                    !std::isfinite(hz) || hz<lower || hz>upper) return {};
                return hz;
            };
            const auto low=parse(dialog->getTextEditorContents("low"),20.,2000.);
            const auto high=parse(dialog->getTextEditorContents("high"),200.,20000.);
            if (!low || !high || (*low>0. && *high>0. && *high-*low<1.)) {
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Analysis filters",
                    "Use the ranges shown and leave at least 1 Hz between active filters.");
                return;
            }
            self->change([&](auto& state) {
                auto target=findPane(active(state),id);
                if (!target.isValid() || target["viewer"].toString()!=type || target.hasProperty("spectrumHold") || target.hasProperty("spectrogramFreeze") ||
                    (type=="Classic Scope" && float(target.getProperty(settingKey(Smexoscope::kFreeze),0.f))>.5f)) return;
                if (*low>0.) target.setProperty("analysisLowCut",*low,nullptr); else target.removeProperty("analysisLowCut",nullptr);
                if (*high>0.) target.setProperty("analysisHighCut",*high,nullptr); else target.removeProperty("analysisHighCut",nullptr);
            });
        }),true);
}
void ViewEditor::editScopeFrequency(const juce::String& id,unsigned opened)
{
    const auto selected=findPane(screen,id);
    if (!selected.isValid() || selected["viewer"].toString()!="Layer Scope") return;
    auto window=std::make_unique<juce::AlertWindow>("Scope frequency","",juce::MessageBoxIconType::NoIcon,this);
    const int tune=selected.getProperty("scopeMilliHz",440000);
    window->addTextEditor("Hz",juce::String(tune*.001,3).trimCharactersAtEnd("0").trimCharactersAtEnd("."),"Frequency (1 to 20000 Hz)");
    window->addButton("Apply",1,juce::KeyPress(juce::KeyPress::returnKey));
    window->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    auto* dialog=window.release();
    dialog->enterModalState(true,juce::ModalCallbackFunction::create(
        [self=juce::Component::SafePointer(this),id,opened,dialog=juce::Component::SafePointer(dialog)](int answer) {
            if (!self || !dialog || !answer || self->p.settingsVersion.load()!=opened) return;
            const auto value=dialog->getTextEditorContents("Hz").trim();
            const double hz=value.getDoubleValue();
            if (!value.containsOnly("0123456789.") || value.indexOfChar('.')!=value.lastIndexOfChar('.') ||
                !std::isfinite(hz) || hz<1. || hz>20000.) {
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Scope frequency",
                    "Enter a frequency from 1 to 20000 Hz.");
                return;
            }
            self->change([&](auto& state) {
                auto pane=findPane(active(state),id);
                if (!pane.isValid() || pane["viewer"].toString()!="Layer Scope") return;
                if (int(pane["scopeDuration"])!=static_cast<int>(ScopeDuration::frequency))
                    pane.setProperty("scopeTrigger",3,nullptr);
                pane.setProperty("scopeDuration",static_cast<int>(ScopeDuration::frequency),nullptr);
                pane.setProperty("scopeMilliHz",juce::roundToInt(hz*1000.),nullptr);
            });
        }),true);
}
void ViewEditor::drawPlot(juce::Graphics& g,const juce::String& type,Box box,const juce::String& scopeDisplay,const SpectrumDisplay& spectrum,const SpectrumLayers* fixed,bool cursor,const ScopeWindow* scopeWindow,int meterWeighting,bool splitChannels,ScopeLine line,const ScopeWaveAssets* frozenAudio,bool showScopePeaks,const juce::String& scopePane,bool frequencyColour,const SpectrumPeakHold* spectrumHold)
{
    if (box.isEmpty()) return;
    if (!fixed && last && type=="Layer Scope" && (scopeDisplay=="Sum" || scopeDisplay=="Difference"))
    {
        const auto& picture=scopeDisplay=="Sum"?last->sumScope:last->differenceScope;
        if (peakJobs) peakJobs->endPane(scopePane,picture && !picture->scope.empty() ? 1 : 0);
        if (picture && !picture->scope.empty()) {
            const auto& audio=last->combinedWave[scopeDisplay=="Sum"?0:1];
            const auto overview=broadPeaks(scopePane,0,audio,*picture,{},box.getWidth(),showScopePeaks);
            const auto bands=scopeColours(scopePane,0,audio,*picture,frequencyColour);
            drawScopeChannels(g,box.toFloat(),*picture,ink,{},splitChannels,true,true,scopeTrace,audio,line,showScopePeaks,overview,bands);
        }
        else text(g,"Waiting for an aligned Send",box,13,muted,juce::Justification::centred);
        return;
    }
    const std::span<const LayerPicture> layers=fixed ? std::span<const LayerPicture>(*fixed) :
        (last ? std::span<const LayerPicture>(last->layers) : std::span<const LayerPicture>{});
    if (type=="Layer Scope" && peakJobs) peakJobs->endPane(scopePane,static_cast<int>(layers.size()));
    if (layers.empty()) { text(g,"Waiting for audio",box,13,muted,juce::Justification::centred); return; }
    const auto area=box.toFloat();
    const auto y=[&](float fraction){return area.getBottom()-juce::jlimit(0.f,1.f,fraction)*area.getHeight();};
    if (type=="Phase")
    {
        const auto middle=area.getCentre(); g.setColour(edge);
        const auto radius=std::min(area.getWidth(),area.getHeight())*.46f;
        g.drawEllipse(middle.x-radius,middle.y-radius,2*radius,2*radius,1.f);
        g.drawLine(middle.x-radius,middle.y,middle.x+radius,middle.y);
        g.drawLine(middle.x,middle.y-radius,middle.x,middle.y+radius);
    }
    if (type=="Spectrum")
    {
        const int stride=spectrum.top-spectrum.bottom>76.?24:12;
        for (int db=static_cast<int>(std::floor(spectrum.top/stride))*stride;db>=spectrum.bottom;db-=stride)
        {
            auto py=y(static_cast<float>((db-spectrum.bottom)/(spectrum.top-spectrum.bottom)));
            g.setColour(edge); g.drawHorizontalLine(juce::roundToInt(py),area.getX(),area.getRight());
            text(g,juce::String(db),{box.getX()+2,juce::roundToInt(py),28,14},10,muted);
        }
    }
    const bool overlay=type=="Spectrum" || type=="Phase" || (type=="Layer Scope" && scopeDisplay=="Overlay");
    for (std::size_t draw=0; draw<layers.size(); ++draw)
    {
        const auto index=overlay ? layers.size()-1-draw : draw;
        const int row=static_cast<int>(index);
        const auto& layer=layers[index];
        if (type=="Layer Scope" && (!layer.picture || layer.picture->scope.empty())) {
            if (peakJobs) peakJobs->clearSource(scopePane,row);
            continue;
        }
        if (!layer.picture) continue;
        const auto& data=*layer.picture;
        const auto colour=juce::Colour(layer.colour).withAlpha(.93f);
        if (type=="Spectrum" && data.spectrumDb.size()>1 && data.binHz>0)
        {
            const double maximum=std::min(spectrum.high,.5*data.sampleRate);
            if (!(maximum>spectrum.low)) continue;
            auto& column=spectrumColumns[{box.getWidth(),spectrum.low,maximum}];
            const bool hasSplit=data.spectrumSecondaryDb.size()==data.spectrumDb.size()
                && data.spectrumChannels!=adiview::SpectrumChannelMode::Combined;
            const auto secondaryColour=colour.interpolatedWith(ink,.55f).withAlpha(.65f);
            if (spectrumHold)
            {
                const auto heldPrimary=spectrumHold->held(layer.liveId,0);
                if (heldPrimary.size()==data.spectrumDb.size())
                {
                    const auto smoothed=smoothSpectrumOctave(heldPrimary,spectrum.smoothingOctave,spectrumSmoothScratch);
                    paintSpectrumLayer(g,box,spectrum,column,smoothed,data.binHz,maximum,colour.withAlpha(.55f),false,1.f);
                }
                if (hasSplit)
                {
                    const auto heldSecondary=spectrumHold->held(layer.liveId,1);
                    if (heldSecondary.size()==data.spectrumSecondaryDb.size())
                    {
                        const auto smoothed=smoothSpectrumOctave(heldSecondary,spectrum.smoothingOctave,spectrumSmoothScratch);
                        paintSpectrumLayer(g,box,spectrum,column,smoothed,data.binHz,maximum,secondaryColour.withAlpha(.45f),false,1.f);
                    }
                }
            }
            if (hasSplit)
            {
                const auto secondary=smoothSpectrumOctave(data.spectrumSecondaryDb,spectrum.smoothingOctave,spectrumSmoothScratch);
                paintSpectrumLayer(g,box,spectrum,column,secondary,data.binHz,maximum,secondaryColour,false,1.25f);
            }
            const auto primary=smoothSpectrumOctave(data.spectrumDb,spectrum.smoothingOctave,spectrumSmoothScratch);
            paintSpectrumLayer(g,box,spectrum,column,primary,data.binHz,maximum,colour);
            if (!row)
            {
                if (hasSplit)
                {
                    const bool ms=data.spectrumChannels==adiview::SpectrumChannelMode::MidSide;
                    text(g,ms?"M":"L",{box.getX()+34,box.getY()+2,14,13},10,colour);
                    text(g,ms?"S":"R",{box.getX()+49,box.getY()+2,14,13},10,secondaryColour);
                }
                for (int freq:{100,1000,10000})
                {
                    if (freq<spectrum.low || freq>maximum) continue;
                    const auto px=box.getX()+juce::roundToInt(spectrum.position(freq,maximum)*box.getWidth());
                    text(g,freq<1000?"100 Hz":juce::String(freq/1000)+"k",{px+2,box.getBottom()-15,43,15},11,muted);
                }
            }
        }
        else if (type=="Waveform" && !data.waveform.empty())
        {
            const float step=area.getWidth()/512.f;
            float x=area.getRight()-step*static_cast<float>(data.waveform.size());
            for (const auto& col:data.waveform)
            {
                const auto rgb=waveformBandColour(col.bands);
                const float height=.46f*area.getHeight()*juce::jlimit(0.f,1.f,col.envelope);
                g.setColour(rgb); g.fillRect(x,area.getCentreY()-height,step+.25f,2.f*height); x+=step;
            }
        }
        else if (type=="Third-Octave Bars")
        {
            auto bounds=box;
            if (bounds.getWidth()>375 && bounds.getHeight()>120)
            {
                auto meter=bounds.removeFromRight(std::min(86,bounds.getWidth()/5)).reduced(3,0);
                auto names=meter.removeFromBottom(16);
                const int channelWidth=std::max(1,meter.getWidth()/4);
                constexpr std::array<const char*,4> labels{"R L","P L","P R","R R"};
                for (int c=0;c<4;++c)
                {
                    auto name=names.removeFromLeft(channelWidth);
                    text(g,labels[c],name,9,muted,juce::Justification::centred);
                    auto column=meter.removeFromLeft(channelWidth).reduced(2,0);
                    const auto lamp=column.removeFromTop(4);
                    g.setColour(data.bars.meterOver[c]?juce::Colour(0xffee8274):edge); g.fillRect(lamp);
                    column.removeFromTop(2);
                    g.setColour(edge); g.fillRect(column);
                    g.setColour(c==1 || c==2?accent:colour.withMultipliedBrightness(.8f));
                    const float level=juce::jlimit(0.f,1.f,(data.bars.meterDb[c]+40.f)/40.f);
                    g.fillRect(column.removeFromBottom(juce::roundToInt(column.getHeight()*level)));
                }
                auto cycle=bounds.removeFromBottom(std::min(63,bounds.getHeight()/4));
                auto readout=cycle.removeFromRight(90);
                text(g,data.bars.pitchHz>0?juce::String(data.bars.pitchHz,1)+" Hz":"No pitch",readout,12,muted,juce::Justification::centred);
                const auto& samples=data.bars.cycle;
                if (samples.size()>1)
                {
                    juce::Path wave;
                    for (std::size_t i=0;i<samples.size();++i)
                    {
                        const auto x=float(cycle.getX())+float(cycle.getWidth()-1)*float(i)/float(samples.size()-1);
                        const auto py=float(cycle.getCentreY())-float(cycle.getHeight())*.47f*juce::jlimit(-1.f,1.f,samples[i]);
                        if (i) wave.lineTo(x,py); else wave.startNewSubPath(x,py);
                    }
                    g.setColour(accent); g.strokePath(wave,juce::PathStrokeType(1.f));
                }
            }
            auto names=bounds.removeFromBottom(27);
            auto levels=bounds.removeFromLeft(bounds.getWidth()>230?30:0);
            const auto b=bounds.toFloat();
            const float step=b.getWidth()/static_cast<float>(adiview::thirdOctaveHz.size());
            const auto py=[&](float db){return b.getBottom()-b.getHeight()*juce::jlimit(0.f,1.f,(db+60.f)/60.f);};
            for (int db=-60;db<=0;db+=10)
                text(g,juce::String(db),{levels.getX(),juce::roundToInt(py(float(db)))-6,levels.getWidth(),12},10,muted);
            const juce::Colour lit(0xff8adace),dark(0xff254532),hold(0xffe9e63e);
            for (std::size_t i=0;i<adiview::thirdOctaveHz.size();++i)
            {
                const float x=b.getX()+step*static_cast<float>(i);
                const auto width=std::max(.5f,step-2.f);
                const float top=py(data.bars.db[i]);
                g.setColour(dark); g.fillRect(x+1,b.getY(),width,b.getHeight());
                const auto litTop=b.getBottom()-4.f*std::floor((b.getBottom()-top)/4.f);
                g.setColour(row?colour:lit); g.fillRect(x+1,litTop,width,b.getBottom()-litTop);
                if (step>18 || i%3==0)
                {
                    float hz=adiview::thirdOctaveHz[i];
                    auto str=hz>=1000.f?juce::String(hz/1000.f,hz==float(int(hz/1000.f)*1000)?0:1)+"k":juce::String(hz,hz==std::floor(hz)?0:1);
                    text(g,str,{juce::roundToInt(x)-2,names.getY()+int(i%2)*12,40,14},10,muted);
                }
            }
            g.setColour(well);
            for (int seg=bounds.getBottom()-4;seg>=bounds.getY();seg-=4)
                g.fillRect(bounds.getX(),seg,bounds.getWidth(),1);
            g.setColour(hold);
            for (std::size_t i=0;i<adiview::thirdOctaveHz.size();++i)
                if (data.bars.heldDb[i]>-60.f)
                    g.fillRect(b.getX()+step*float(i)+1,py(data.bars.heldDb[i]),std::max(.5f,step-2.f),2.f);
        }
        else if (type=="Layer Scope" && !data.scope.empty())
        {
            auto lane=area;
            if (scopeDisplay=="Stacked" || scopeDisplay=="Grid")
            {
                const int sources=static_cast<int>(layers.size());
                const int across=scopeDisplay=="Grid" ? std::min(2,sources) : 1;
                const int down=(sources+across-1)/across;
                const float width=area.getWidth()/across, height=area.getHeight()/down;
                lane={area.getX()+width*(row%across),area.getY()+height*(row/across),width,height};
                if (lane.getHeight()>28.f)
                {
                    text(g,juce::String::fromUTF8(layer.name.c_str()),lane.removeFromTop(15.f).toNearestInt(),11,colour);
                }
            }
            const auto& signedAudio=frozenAudio && index<frozenAudio->lanes.size() ? frozenAudio->lanes[index] : layer.wave;
            const auto window=scopeWindow ? *scopeWindow : ScopeWindow{};
            const auto overview=broadPeaks(scopePane,static_cast<int>(index),signedAudio,data,window,
                                           juce::roundToInt(lane.getWidth()),showScopePeaks);
            const auto bands=scopeColours(scopePane,static_cast<int>(index),signedAudio,data,frequencyColour);
            drawScopeChannels(g,lane,data,colour,window,splitChannels,
                              scopeDisplay!="Overlay" || layers.size()==1,scopeDisplay=="Sum" || scopeDisplay=="Difference",
                              scopeTrace,signedAudio,line,showScopePeaks,overview,bands);
            if (scopeWindow && data.frozenPhrase) {
                const auto& phrase=*data.frozenPhrase;
                juce::String summary;
                if (phrase.burstCount==0) summary="No measured burst";
                else {
                    summary="50 ms  "+juce::String(phrase.loudest50Db,1)+" dBFS";
                    if (phrase.gapCount>0) {
                        summary+="   Gap  "+juce::String(phrase.shortestGapMs,0);
                        if (phrase.gapCount>1 && std::round(phrase.longestGapMs)!=std::round(phrase.shortestGapMs))
                            summary+=" to "+juce::String(phrase.longestGapMs,0);
                        summary+=" ms";
                    } else summary+="   No gap";
                }
                auto readout=lane.toNearestInt().reduced(3,0);
                if (scopeDisplay!="Stacked" && scopeDisplay!="Grid") readout.removeFromTop(row*16);
                text(g,summary,readout.removeFromTop(16),11,colour);
            }
            if (scopeWindow && (row==0 || scopeDisplay=="Grid" || scopeDisplay=="Stacked") &&
                isMouseOver() && data.sampleRate>0.)
            {
                const auto pointer=getMouseXYRelative().toFloat();
                const auto column=static_cast<std::size_t>(scopeWindow->at((pointer.x-lane.getX())/lane.getWidth()));
                if (lane.contains(pointer) && column<data.scope.size())
                {
                    auto sample=data.scope[column].firstSample;
                    const auto peak=[](const auto& col) {return std::max(std::abs(col.minimum),std::abs(col.maximum));};
                    float first=peak(data.scope[column]),second=0.f;
                    const bool paired=column<data.scopeRight.size();
                    if (paired) second=peak(data.scopeRight[column]);
                    const auto visible=scopeAudioRange(data.scope,*scopeWindow);
                    if (signedAudio.wave && !visible.empty() && visible.first>=signedAudio.wave->begin() &&
                        visible.end<=signedAudio.wave->end() && visible.fitsPixels(juce::roundToInt(lane.getWidth()))) {
                        const auto fraction=std::clamp(double((pointer.x-lane.getX())/lane.getWidth()),0.,1.);
                        sample=visible.first+static_cast<std::int64_t>(std::llround(fraction*double(visible.end-visible.first-1)));
                        signedAudio.wave->visit(sample,sample+1,[&](auto l,auto r) {
                            std::array<float,1> converted{};
                            first=std::abs(adiview::scopeProjection(l,r,signedAudio.channel,false,converted)[0]);
                            if (paired) second=std::abs(adiview::scopeProjection(l,r,signedAudio.channel,true,converted)[0]);
                            return true;
                        });
                    }
                    const auto level=[](float v) {return v>0.f ? juce::String(20.f*std::log10(v),1) : juce::String("-inf");};
                    const double ms=1000.*(double(sample)-double(data.scope.front().firstSample))/data.sampleRate;
                    auto label=juce::String(ms,2)+" ms   "+juce::String(sample)+" smp   ";
                    if (paired) {
                        if (data.scopeMidSide) label+="M "+level(first)+"   S "+level(second);
                        else if (scopeDisplay=="Sum" || scopeDisplay=="Difference") label+="1 "+level(first)+"   2 "+level(second);
                        else label+="L "+level(first)+"   R "+level(second);
                    } else label+=level(first);
                    label+=" dBFS";
                    if (showScopePeaks && signedAudio.wave && !visible.empty() &&
                        visible.fitsPixels(juce::roundToInt(lane.getWidth()))) {
                        const auto fraction=double(pointer.x-lane.getX())/lane.getWidth();
                        const auto tolerance=3.5/double(lane.getWidth());
                        const bool lowerLane=splitChannels && paired && pointer.y>=lane.getCentreY();
                        const auto height=splitChannels && paired ? .5f*lane.getHeight() : lane.getHeight();
                        const auto threshold=.5/double(.49f*height);
                        auto marked=scopeTrace.peakNear(signedAudio,lowerLane,visible,fraction,tolerance,threshold);
                        if (paired && !splitChannels) {
                            const auto other=scopeTrace.peakNear(signedAudio,true,visible,fraction,tolerance,threshold);
                            if (other && (!marked || std::abs(*other)>std::abs(*marked))) marked=other;
                        }
                        if (marked) label+="   "+level(std::abs(*marked))+" dBTP";
                    } else if (showScopePeaks) {
                        std::optional<float> marked;
                        const auto hit=[&](float x,float value) {
                            if (std::abs(x-pointer.x)<=3.5f && (!marked || std::abs(value)>std::abs(*marked)))
                                marked=value;
                        };
                        const bool divided=splitChannels && paired;
                        const auto hitLane=divided ? lane.withHeight(.5f*lane.getHeight()) : lane;
                        if (overview[0] && (!divided || pointer.y<lane.getCentreY()))
                            visitOverviewMarks(hitLane,data.scope,*scopeWindow,*overview[0],hit);
                        if (overview[1] && (!divided || pointer.y>=lane.getCentreY()))
                            visitOverviewMarks(hitLane,data.scopeRight,*scopeWindow,*overview[1],hit);
                        if (marked) label+="   "+level(std::abs(*marked))+" dBTP";
                    }
                    auto areaLabel=lane.toNearestInt().removeFromBottom(17);
                    g.setColour(well.withAlpha(.92f)); g.fillRect(areaLabel);
                    text(g,label,areaLabel.reduced(3,0),11,ink);
                    g.setColour(ink.withAlpha(.45f)); g.drawVerticalLine(juce::roundToInt(pointer.x),lane.getY(),float(areaLabel.getY()));
                }
            }
        }
        else if (type=="Phase")
        {
            const auto c=area.getCentre(); const auto radius=.46f*std::min(area.getWidth(),area.getHeight());
            g.setColour(colour.withAlpha(.6f));
            for (const auto point:data.phase)
                g.fillRect(c.x+(point.left-point.right)*radius*.5f,c.y-(point.left+point.right)*radius*.5f,1.5f,1.5f);
        }
        else if (type=="Level Meter")
        {
            const auto width=std::max(6.f,(area.getWidth()-12.f)/(2.f*static_cast<float>(last->layers.size())));
            for (int ch=0;ch<2;++ch)
            {
                float px=area.getX()+6.f+(2*row+ch)*width;
                const float peak=y((data.peakDb[ch]+48)/48),rms=y((data.meterRms(meterWeighting)[ch]+48)/48);
                g.setColour(colour.withAlpha(.38f)); g.fillRect(px,peak,width-2.f,area.getBottom()-peak);
                g.setColour(colour); g.fillRect(px,rms,width-2.f,area.getBottom()-rms);
            }
        }
        else if (type=="Loudness")
        {
            auto b=box.withTrimmedTop(std::min(box.getHeight(),row*45));
            text(g,juce::String::fromUTF8(layer.name.c_str()),b.removeFromTop(15),12,colour);
            text(g,reading(data.integratedLufs,"LUFS")+"  I     "+reading(data.shortTermLufs,"LUFS")+"  S",b.removeFromTop(27),16,ink);
            const auto& history=data.loudnessHistory;
            if (history.size()>1 && data.sampleRate>0)
            {
                auto chart=b.toFloat(); juce::Path line;
                const auto end=history.back().endSample;
                for (std::size_t i=0;i<history.size();++i)
                {
                    const auto& v=history[i];
                    const float px=chart.getRight()-chart.getWidth()*static_cast<float>((end-v.endSample)/(60.*data.sampleRate));
                    const float py=chart.getBottom()-chart.getHeight()*juce::jlimit(0.f,1.f,(v.momentaryLufs+60.f)/60.f);
                    if (i==0) line.startNewSubPath(px,py); else line.lineTo(px,py);
                }
                g.setColour(colour); g.strokePath(line,juce::PathStrokeType(1.5f));
            }
        }
    }
    const auto pointer=getMouseXYRelative();
    if (type=="Spectrum" && cursor && spectrum.cursor && isMouseOver() && box.contains(pointer))
    {
        const auto first=std::find_if(layers.begin(),layers.end(),hasSpectrum);
        if (first==layers.end()) return;
        const double upper=std::min(spectrum.high,.5*first->picture->sampleRate);
        if (upper<=spectrum.low) return;
        const double hz=spectrum.at((pointer.x-box.getX())/static_cast<double>(box.getWidth()),upper);
        const double level=spectrum.bottom+(spectrum.top-spectrum.bottom)*(box.getBottom()-pointer.y)/box.getHeight()
                           -spectrum.tilt*std::log2(hz/1000.);
        g.setColour(ink.withAlpha(.4f));
        g.drawHorizontalLine(pointer.y,area.getX(),area.getRight());
        g.drawVerticalLine(pointer.x,area.getY(),area.getBottom());
        auto label=Box(pointer.x+6,pointer.y-19,std::min(214,box.getWidth()),18).constrainedWithin(box);
        g.setColour(well.withAlpha(.9f)); g.fillRect(label);
        text(g,formatSpectrumCursor(hz,level),label.reduced(3,0),11,ink);
    }
}
}
void paintSourceRows(juce::Graphics& g,Box plot,std::span<const LayerPicture> layers,bool loudness,int offset,int weighting)
{
    if (plot.isEmpty()) return;
    if (layers.empty())
    {
        text(g,"Waiting for audio",plot,13,muted,juce::Justification::centred);
        return;
    }
    const bool compact=plot.getWidth()<390;
    const auto height=sourceRowHeight(loudness,plot.getWidth());
    const int total=static_cast<int>(layers.size());
    const int shown=std::max(1,(plot.getHeight()-19)/height);
    const int first=std::clamp(offset,0,std::max(0,total-shown));
    auto header=plot.removeFromTop(19);
    const auto local=std::find_if(layers.begin(),layers.end(),[](const auto& l){return l.liveId==0;});
    const auto* master=local==layers.end()?nullptr:local->picture.get();
    const juce::String dash=juce::String::fromUTF8("\xe2\x80\x94");
    const auto value=[&](float v){return std::isfinite(v) && v>-199.f ? juce::String(v,1) : dash;};
    const std::array<const char*,6> headings{"M","S","I","LRA","TP","I - this"};
    const int nameWidth=std::clamp(plot.getWidth()/4,66,150);
    auto labelCells=[&](Box line,const auto& labels,juce::Colour colour,float font)
    {
        const auto width=line.getWidth();
        const auto count=static_cast<int>(labels.size());
        for (int i=0;i<count;++i)
            text(g,labels[static_cast<size_t>(i)],{line.getX()+i*width/count,line.getY(),
                (i+1)*width/count-i*width/count,line.getHeight()},font,colour,juce::Justification::centred);
    };
    if (loudness && !compact)
    {
        text(g,"Source",header.removeFromLeft(nameWidth),11,muted);
        labelCells(header,headings,muted,11.f);
    }
    else
    {
        const auto title=loudness ? "LUFS / LU / dBTP" : "Stereo peak / RMS";
        text(g,title,header,11,muted);
        if (total>shown)
            text(g,juce::String(first+1)+"-"+juce::String(std::min(total,first+shown))+" / "+juce::String(total),
                 header,11,muted,juce::Justification::centredRight);
    }
    for (int i=first;i<total && plot.getHeight()>0;++i)
    {
        Box row=plot.removeFromTop(height);
        const auto& layer=layers[static_cast<size_t>(i)];
        g.setColour(edge); g.drawHorizontalLine(row.getY(),float(row.getX()),float(row.getRight()));
        row=row.reduced(2,1);
        auto name=loudness && !compact ? row.removeFromLeft(nameWidth-2) : row.removeFromTop(14);
        const juce::Colour colour(layer.colour);
        text(g,juce::String::fromUTF8(layer.name.c_str()),name,12,colour);
        if (!layer.picture) continue;
        const auto& d=*layer.picture;
        if (loudness)
        {
            const bool hasDifference=layer.liveId && master && master->integratedLufs>-199.f && d.integratedLufs>-199.f;
            const float relative=hasDifference ? d.integratedLufs-master->integratedLufs : 0.f;
            const std::array<juce::String,6> values{value(d.momentaryLufs),value(d.shortTermLufs),
                value(d.integratedLufs),d.loudnessRange>=0 ? value(d.loudnessRange) : dash,value(d.truePeakDb),
                hasDifference ? (relative>0 ? "+" : "")+value(relative) : dash};
            if (compact) labelCells(row.removeFromTop(13),headings,muted,10.f);
            labelCells(row,values,ink,12.f);
        }
        else
        {
            for (size_t ch=0;ch<2;++ch)
            {
                auto lane=row.removeFromTop(13);
                text(g,ch==0?"L":"R",lane.removeFromLeft(11),10,muted);
                auto numbers=lane.removeFromRight(std::min(93,lane.getWidth()/2));
                text(g,value(d.peakDb[ch])+" / "+value(d.meterRms(weighting)[ch]),numbers,10,ink,juce::Justification::centredRight);
                auto bar=lane.reduced(1,3);
                g.setColour(base);g.fillRect(bar);
                auto extent=[&](float db){return juce::roundToInt(bar.getWidth()*std::clamp((db+48.f)/48.f,0.f,1.f));};
                g.setColour(colour.withAlpha(.4f));g.fillRect(bar.withWidth(extent(d.peakDb[ch])));
                g.setColour(colour);g.fillRect(bar.withWidth(extent(d.meterRms(weighting)[ch])));
            }
        }
    }
}
juce::AudioProcessorEditor* Processor::createEditor()
{
    if (isSend) return new SendEditor(*this);
    return new ViewEditor(*this);
}
}
