#pragma once
#include "Layout.h"
#include <optional>
#include <vector>
#include <juce_graphics/juce_graphics.h>

namespace adi::view
{
enum class DockPosition { Centre, Left, Right, Top, Bottom };

inline DockPosition dockAt(juce::Rectangle<int> area,juce::Point<int> position)
{
    const auto x=double(position.x-area.getX())/std::max(1,area.getWidth());
    const auto y=double(position.y-area.getY())/std::max(1,area.getHeight());
    const auto horizontal=std::min(x,1.-x),vertical=std::min(y,1.-y);
    if (std::min(horizontal,vertical)>=.25) return DockPosition::Centre;
    if (horizontal<vertical) return x<.5 ? DockPosition::Left : DockPosition::Right;
    return y<.5 ? DockPosition::Top : DockPosition::Bottom;
}

inline juce::Rectangle<int> dockPreview(juce::Rectangle<int> area,DockPosition target)
{
    switch (target) {
        case DockPosition::Left: return area.removeFromLeft(area.getWidth()/2);
        case DockPosition::Right: return area.removeFromRight(area.getWidth()/2);
        case DockPosition::Top: return area.removeFromTop(area.getHeight()/2);
        case DockPosition::Bottom: return area.removeFromBottom(area.getHeight()/2);
        default: return area;
    }
}

inline constexpr int paneGap=8;
struct PaneMinimum {int width,height;};
struct SplitLimits {int first,second,fixedChild;};

// A meter's fixed width follows it when it moves. Sessions without a saved
// width keep their proportions.
inline bool fixedMeter(const juce::ValueTree& paneState)
{
    return paneState.hasType("Pane") && paneState["viewer"].toString()=="Level Meter" && paneState.hasProperty("widthPixels");
}
inline SplitLimits splitLimitsFor(const juce::ValueTree& node,PaneMinimum a,PaneMinimum b)
{
    if (!bool(node["horizontal"])) return {a.height,b.height,-1};
    const bool first=fixedMeter(node.getChild(0)), second=fixedMeter(node.getChild(1));
    return {a.width,b.width,first==second?-1:(first?0:1)};
}
inline PaneMinimum minimumPaneSize(const juce::ValueTree& node,std::vector<SplitLimits>* splits=nullptr)
{
    if (node.hasType("Pane"))
        return node["viewer"].toString()=="Classic Scope" ? PaneMinimum{330,120} : PaneMinimum{160,110};
    if (!node.hasType("Split") || node.getNumChildren()!=2) return {0,0};
    const auto index=splits?splits->size():0;
    if (splits) splits->push_back({});
    const auto a=minimumPaneSize(node.getChild(0),splits), b=minimumPaneSize(node.getChild(1),splits);
    if (splits) (*splits)[index]=splitLimitsFor(node,a,b);
    if (bool(node["horizontal"])) return {a.width+paneGap+b.width,std::max(a.height,b.height)};
    return {std::max(a.width,b.width),a.height+paneGap+b.height};
}
inline int splitPosition(const juce::ValueTree& node,int length,SplitLimits limits,std::optional<int> pointer={})
{
    const int available=std::max(0,length-paneGap);
    if (available<limits.first+limits.second)
        return juce::roundToInt(double(available)*limits.first/(limits.first+limits.second));
    int wanted;
    if (pointer) wanted=*pointer;
    else if (limits.fixedChild>=0) {
        const int width=std::clamp(int(node.getChild(limits.fixedChild)["widthPixels"]),0,available);
        wanted=limits.fixedChild==0?width:available-width;
    } else wanted=juce::roundToInt(available*double(node["ratio"]));
    return std::clamp(wanted,limits.first,available-limits.second);
}
inline int splitPosition(const juce::ValueTree& node,int length,std::optional<int> pointer={})
{
    const auto a=minimumPaneSize(node.getChild(0)),b=minimumPaneSize(node.getChild(1));
    return splitPosition(node,length,splitLimitsFor(node,a,b),pointer);
}
inline void setSplitPosition(juce::ValueTree node,int length,int pointer)
{
    if (!node.hasType("Split") || length<=paneGap) return;
    const auto first=node.getChild(0), second=node.getChild(1);
    const auto position=splitPosition(node,length,pointer);
    const int available=length-paneGap;
    if (bool(node["horizontal"]) && fixedMeter(first)!=fixedMeter(second)) {
        auto meter=fixedMeter(first)?first:second;
        meter.setProperty("widthPixels",fixedMeter(first)?position:available-position,nullptr);
    } else {
        node.setProperty("ratio",std::clamp(double(position)/available,.001,.999),nullptr);
    }
}
inline juce::ValueTree findPane(juce::ValueTree node,const juce::String& id)
{
    if (node.hasType("Pane")) return node["id"].toString()==id ? node : juce::ValueTree{};
    for (auto child:node) {
        auto found=findPane(child,id);
        if (found.isValid()) return found;
    }
    return {};
}

inline void replace(juce::ValueTree node,juce::ValueTree with)
{
    auto parent=node.getParent();
    const int index=parent.indexOf(node);
    parent.removeChild(index,nullptr);
    parent.addChild(with,index,nullptr);
}

inline bool dockPane(juce::ValueTree screen,const juce::String& sourceId,const juce::String& targetId,DockPosition where)
{
    if (sourceId==targetId || !screen.hasType("Screen") || screen.getNumChildren()!=1) return false;
    // Check the rearrangement on a copy. A refused drop leaves every leaf in place.
    auto result=screen.createCopy();
    auto source=findPane(result,sourceId),target=findPane(result,targetId);
    if (!source.isValid() || !target.isValid()) return false;
    auto parent=source.getParent();
    if (!parent.hasType("Split")) return false;
    if (where==DockPosition::Centre) {
        const auto moved=source.createCopy();
        replace(source,target.createCopy());
        replace(target,moved);
    } else {
        const bool horizontal=where==DockPosition::Left || where==DockPosition::Right;
        const bool before=where==DockPosition::Left || where==DockPosition::Top;
        const bool first=parent.indexOf(source)==0;
        if (parent==target.getParent() && bool(parent["horizontal"])==horizontal && first==before) return false;
        auto moved=source.createCopy();
        auto sibling=parent.getChild(first?1:0).createCopy();
        replace(parent,sibling);
        target=findPane(result,targetId);
        auto neighbour=target.createCopy();
        replace(target,split(horizontal,.5,before?moved:neighbour,before?neighbour:moved));
    }
    juce::StringArray ids;
    auto root=result.getChild(0);
    if (!validLayout(root,0,ids)) return false;
    result.removeChild(root,nullptr);
    replace(screen.getChild(0),root);
    return true;
}
}
