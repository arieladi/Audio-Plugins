#pragma once
#include <array>
#include <juce_data_structures/juce_data_structures.h>
#include "../Analysis/ScopeChannel.h"

namespace adi::view
{
inline const juce::StringArray viewerTypes {"Spectrum", "Spectrogram", "Third-Octave Bars", "Level Meter", "Classic Scope", "Layer Scope", "Phase", "Loudness", "Waveform", "Reference"};
inline constexpr std::array scopeChannelNames {"Stereo","Left","Right","Mid","Side","Mid + Side"};
inline constexpr int scopeChannelCount=static_cast<int>(scopeChannelNames.size());
inline juce::Identifier scopeChannelKey(std::uint64_t projectId) { return "scopeChannels"+juce::String::toHexString(static_cast<juce::int64>(projectId)); }
inline adiview::ScopeChannel readScopeChannel(const juce::ValueTree& state,std::uint64_t id) {
    // Older sessions showed the left input. Retain that choice until it is edited.
    const int fallback=bool(state["stereoScopes"]) ? 0 : 1;
    const int choice=state.getProperty(scopeChannelKey(id),fallback);
    return static_cast<adiview::ScopeChannel>(choice>=0 && choice<scopeChannelCount ? choice : fallback);
}

inline juce::ValueTree pane(const juce::String& viewer)
{
    juce::ValueTree result {"Pane", {{"viewer", viewer}, {"id", juce::Uuid().toString()}}};
    if (viewer=="Level Meter") result.setProperty("widthPixels",216,nullptr);
    if (viewer=="Spectrum") result.setProperty("spectrumDisplay",true,nullptr);
    if (viewer=="Layer Scope") {
        result.setProperty("scopeDuration",3,nullptr);
        result.setProperty("scopeTrigger",3,nullptr);
    }
    return result;
}
inline juce::ValueTree split(bool horizontal, double ratio, juce::ValueTree a, juce::ValueTree b)
{
    juce::ValueTree node("Split", {{"horizontal",horizontal},{"ratio",ratio}});
    node.appendChild(a,nullptr);
    node.appendChild(b,nullptr);
    return node;
}
inline juce::ValueTree initialState(bool send, std::uint64_t projectId)
{
    juce::ValueTree tree(send ? "ViewSend" : "View", {{"version",1},{"id",juce::String::toHexString((juce::int64)projectId)}});
    if (send) { tree.setProperty("enabled",true,nullptr); return tree; }
    tree.setProperty("stereoScopes",true,nullptr);
    auto add = [&](const char* name, const juce::ValueTree& node)
    {
        juce::ValueTree s("Screen",{{"name",name}});
        s.appendChild(node,nullptr);
        tree.appendChild(s,nullptr);
    };
    add("Main", split(false,.55,split(true,.80,pane("Spectrum"),pane("Level Meter")),
                                 split(true,.47,pane("Classic Scope"),split(true,.50,pane("Phase"),pane("Loudness")))));
    auto grid=pane("Layer Scope"), loudRows=pane("Loudness"), meterRows=pane("Level Meter");
    grid.setProperty("scopeDisplay","Grid",nullptr);
    loudRows.setProperty("sourceRows",true,nullptr);
    meterRows.setProperty("sourceRows",true,nullptr);
    add("Compare",split(false,.5,split(true,.56,pane("Spectrum"),pane("Reference")),
                        split(true,.34,pane("Layer Scope"),split(true,.50,grid,split(false,.5,loudRows,meterRows)))));
    add("Bars",pane("Third-Octave Bars"));
    add("Waves",split(false,.55,pane("Waveform"),pane("Loudness")));
    add("Scopes",split(true,.64,pane("Classic Scope"),pane("Phase")));
    tree.setProperty("active",0,nullptr);
    tree.setProperty("strip",true,nullptr);
    return tree;
}
inline bool validLayout(const juce::ValueTree& t, int depth, juce::StringArray& ids)
{
    if (depth>8) return false;
    if (t.hasType("Pane"))
    {
        auto id=t["id"].toString();
        if (t.getNumChildren()!=0 || id.isEmpty() || ids.contains(id) || !viewerTypes.contains(t["viewer"].toString())) return false;
        ids.add(id);
        return true;
    }
    const double ratio=t["ratio"];
    return t.hasType("Split") && t.getNumChildren()==2 && ratio>0. && ratio<1.
        && validLayout(t.getChild(0),depth+1,ids) && validLayout(t.getChild(1),depth+1,ids);
}
inline bool validDocument(const juce::ValueTree& tree, bool send)
{
    const auto id=tree["id"].toString();
    if (!tree.hasType(send?"ViewSend":"View") || int(tree["version"])!=1 || id.length()>16 ||
        id.getHexValue64()==0 || !id.containsOnly("0123456789abcdefABCDEF")) return false;
    if (send) return tree.getNumChildren()==0;
    int n=tree.getNumChildren();
    if (n<1 || n>32 || int(tree["active"])<0 || int(tree["active"])>=n) return false;
    juce::StringArray ids;
    for (auto screen:tree)
        if (!screen.hasType("Screen") || screen["name"].toString().isEmpty() || screen.getNumChildren()!=1
            || !validLayout(screen.getChild(0),0,ids)) return false;
    return true;
}
}
