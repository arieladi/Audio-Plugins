#pragma once
#include "../Source/PaneDock.h"
#include "../Source/Processor.h"

namespace adi::view::tests {
inline bool processorDockTransaction()
{
    Processor receiver(false,juce::File::createTempFile("adioffline-layout"));
    const auto state=receiver.settings();
    const auto upper=state.getChild(0).getChild(0).getChild(0);
    const auto spectrum=upper.getChild(0)["id"].toString(),meter=upper.getChild(1)["id"].toString();
    const auto version=receiver.settingsVersion.load();
    juce::MemoryBlock before,after,roundtrip;
    receiver.getStateInformation(before);
    const auto apply=[&](auto& current){dockPane(current.getChild(0),meter,spectrum,DockPosition::Bottom);};
    receiver.edit(apply);
    if (receiver.settingsVersion.load()!=version+1) return false;
    receiver.getStateInformation(after);
    if (before==after) return false;
    receiver.edit(apply);
    if (receiver.settingsVersion.load()!=version+1) return false;
    for (const auto* saved:{&before,&after}) {
        if (!receiver.restoreState(saved->getData(),static_cast<int>(saved->getSize()))) return false;
        receiver.getStateInformation(roundtrip);
        if (roundtrip!=*saved) return false;
    }
    return true;
}
inline bool paneDocking()
{
    const juce::Rectangle<int> area(20,14,400,150);
    const juce::Point<int> drops[]{{24,88},{415,88},{219,16},{219,160},{224,78}};
    const DockPosition zones[]{DockPosition::Left,DockPosition::Right,DockPosition::Top,DockPosition::Bottom,DockPosition::Centre};
    auto a=pane("Classic Scope"),b=pane("Spectrum"),c=pane("Level Meter");
    const auto id=[](juce::ValueTree v){return v["id"].toString();};
    a.setProperty("scopeSource","7fff",nullptr);
    const auto templateScreen=[&]{
        juce::ValueTree s("Screen");
        s.appendChild(split(false,.4,split(true,.6,a.createCopy(),b.createCopy()),c.createCopy()),nullptr);
        return s;
    };
    for (int i=0;i<5;++i) {
        if (dockAt(area,drops[i])!=zones[i] || !dockPreview(area,zones[i]).contains(drops[i])) return false;
        auto screen=templateScreen();
        if (!dockPane(screen,id(a),id(c),zones[i])) return false;
        if (i==4) {
            const auto root=screen.getChild(0);
            if (id(root.getChild(0).getChild(0))!=id(c) || id(root.getChild(1))!=id(a)) return false;
        } else {
            const auto root=screen.getChild(0), pair=root.getChild(1);
            const bool horizontal=i<2, before=i==0 || i==2;
            if (id(root.getChild(0))!=id(b) || !pair.hasType("Split") || bool(pair["horizontal"])!=horizontal ||
                double(pair["ratio"])!=.5 || id(pair.getChild(before?0:1))!=id(a) || id(pair.getChild(before?1:0))!=id(c)) return false;
        }
        juce::StringArray ids;
        if (!validLayout(screen.getChild(0),0,ids) || ids.size()!=3 || findPane(screen,id(a))["scopeSource"].toString()!="7fff" ||
            !juce::ValueTree::fromXml(*screen.createXml()).isEquivalentTo(screen)) return false;
    }
    auto screen=templateScreen();
    const auto initial=screen.createCopy();
    if (dockPane(screen,id(a),id(a),DockPosition::Top) || dockPane(screen,"missing",id(c),DockPosition::Right) ||
        dockPane(screen,id(a),id(b),DockPosition::Left) || !screen.isEquivalentTo(initial)) return false;
    auto deep=c.createCopy();
    for (int i=0;i<7;++i) deep=split(false,.5,pane("Phase"),deep);
    juce::ValueTree crowded("Screen");
    crowded.appendChild(split(true,.5,split(true,.5,a.createCopy(),b.createCopy()),deep),nullptr);
    const auto saved=crowded.createCopy();
    if (dockPane(crowded,id(a),id(c),DockPosition::Bottom) || !crowded.isEquivalentTo(saved)) return false;
    auto row=split(true,.4,a.createCopy(),c.createCopy());
    if (minimumPaneSize(row).width!=330+paneGap+160 || minimumPaneSize(row).height!=120 ||
        splitPosition(row,1200)!=1200-paneGap-216 || splitPosition(row,800)!=800-paneGap-216) return false;
    setSplitPosition(row,1200,1030);
    if (int(row.getChild(1)["widthPixels"])!=162 || splitPosition(row,900)!=730) return false;
    setSplitPosition(row,900,899);
    if (int(row.getChild(1)["widthPixels"])!=160) return false;
    row.getChild(1).removeProperty("widthPixels",nullptr);
    if (splitPosition(row,1200)!=juce::roundToInt((1200-paneGap)*.4) || splitPosition(row,440)>330) return false;
    setSplitPosition(row,3000,2980);
    return splitPosition(row,3000)==3000-paneGap-160 && processorDockTransaction();
}
}
