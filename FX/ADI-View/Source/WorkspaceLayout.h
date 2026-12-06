#pragma once
#include "Layout.h"
#include "ScopeWaveAssets.h"

namespace adi::view
{
inline juce::File layoutDirectory()
{
    static const auto folder=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("ADI/ADI-View/Layouts");
    return folder;
}

inline juce::ValueTree screenLayout(const juce::ValueTree& document)
{
    juce::ValueTree result("ViewLayout",{{"version",1},{"active",document["active"]},{"strip",document["strip"]}});
    for (auto child:document) result.appendChild(child.createCopy(),nullptr);
    return result;
}

inline bool applyScreenLayout(juce::ValueTree& document,const juce::ValueTree& layout)
{
    if (!layout.hasType("ViewLayout") || int(layout["version"])!=1 ||
        layout.getNumChildren()<1 || layout.getNumChildren()>32) return false;
    juce::ValueTree validated(document.getType());
    validated.copyPropertiesFrom(document,nullptr);
    for (auto child:layout) validated.appendChild(child.createCopy(),nullptr);
    validated.setProperty("active",layout["active"],nullptr);
    validated.setProperty("strip",layout.getProperty("strip",true),nullptr);
    if (!validDocument(validated,false)) return false;
    if (!scopeDocumentFits(validated)) return false;
    document=std::move(validated);
    return true;
}

inline juce::ValueTree readScreenLayout(const juce::File& file)
{
    auto input=file.createInputStream();
    if (!input) return {};
    const auto size=input->getTotalLength();
    if (size<1 || size>std::numeric_limits<int>::max()) return {};
    constexpr int xmlBlobSignature=0x21324356;
    const bool binary=size>=9 && input->readInt()==xmlBlobSignature;
    if (!binary && size>=scopeMetadataLimit) return {};
    if (!input->setPosition(0)) return {};
    juce::MemoryBlock bytes;
    if (input->readIntoMemoryBlock(bytes,static_cast<int>(size))!=static_cast<std::size_t>(size)) return {};
    if (binary) return readWaveDocument(bytes.getData(),static_cast<int>(size));
    const auto xml=juce::XmlDocument::parse(juce::String::fromUTF8(static_cast<const char*>(bytes.getData()),static_cast<int>(size)));
    return xml ? juce::ValueTree::fromXml(*xml) : juce::ValueTree{};
}

inline bool saveScreenLayout(const juce::File& file,const juce::ValueTree& document)
{
    if (!validDocument(document,false) || file.getParentDirectory().createDirectory().failed()) return false;
    auto layout=screenLayout(document);
    if (!scopeDocumentFits(layout)) return false;
    juce::TemporaryFile temporary(file);
    if (hasScopeAudio(layout)) {
        juce::MemoryBlock bytes;
        return saveWaveDocument(layout,bytes) && temporary.getFile().replaceWithData(bytes.getData(),bytes.getSize())
            && temporary.overwriteTargetFileWithTemporary();
    }
    const auto xml=layout.createXml();
    if (!xml) return false;
    return xml->writeTo(temporary.getFile()) && temporary.overwriteTargetFileWithTemporary();
}

inline juce::ValueTree startupDocument(std::uint64_t projectId,const juce::File& startup)
{
    const auto saved=readScreenLayout(startup);
    if (saved.isValid())
    {
        juce::ValueTree state("View",{{"version",1},{"id",juce::String::toHexString(static_cast<juce::int64>(projectId))},{"stereoScopes",true}});
        if (applyScreenLayout(state,saved)) return state;
    }
    return initialState(false,projectId);
}

inline juce::String factoryLayout(const juce::ValueTree& screen)
{
    const auto name=screen.getProperty("factoryLayout",screen["name"]).toString();
    for (const auto* ready:{"Main","Compare","Bars","Waves","Scopes"})
        if (name==ready) return name;
    return {};
}

inline bool resetScreen(juce::ValueTree screen)
{
    const auto name=factoryLayout(screen);
    if (name.isEmpty()) return false;
    for (const auto model:initialState(false,1))
        if (model["name"].toString()==name)
        {
            screen.removeAllChildren(nullptr);
            screen.appendChild(model.getChild(0).createCopy(),nullptr);
            return true;
        }
    return false;
}

inline void renewPaneIds(juce::ValueTree node)
{
    if (node.hasType("Pane")) node.setProperty("id",juce::Uuid().toString(),nullptr);
    else for (auto child:node) renewPaneIds(child);
}

inline bool duplicateScreen(juce::ValueTree& state,int index)
{
    if (state.getNumChildren()>=32 || index<0 || index>=state.getNumChildren()) return false;
    auto copy=state.getChild(index).createCopy();
    renewPaneIds(copy);
    copy.setProperty("name",copy["name"].toString()+" copy",nullptr);
    copy.setProperty("factoryLayout","custom",nullptr);
    state.addChild(copy,index+1,nullptr);
    state.setProperty("active",index+1,nullptr);
    return true;
}

inline void moveScreen(juce::ValueTree& state,int from,int to)
{
    if (from==to || from<0 || to<0 || from>=state.getNumChildren() || to>=state.getNumChildren()) return;
    auto selected=state.getChild(static_cast<int>(state["active"]));
    state.moveChild(from,to,nullptr);
    state.setProperty("active",state.indexOf(selected),nullptr);
}

inline void removeScreen(juce::ValueTree& state,int index)
{
    if (state.getNumChildren()<=1 || index<0 || index>=state.getNumChildren()) return;
    const auto selected=state.getChild(static_cast<int>(state["active"]));
    state.removeChild(index,nullptr);
    const int retained=state.indexOf(selected);
    state.setProperty("active",retained>=0 ? retained : std::min(index,state.getNumChildren()-1),nullptr);
}
}
