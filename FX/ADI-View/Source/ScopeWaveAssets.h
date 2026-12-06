// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopeSnapshot.h"
#include "Layout.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <bit>
#include <cstring>

namespace adi::view {
class ScopeWaveAssets final : public juce::ReferenceCountedObject {
public:
    using Ptr=juce::ReferenceCountedObjectPtr<ScopeWaveAssets>;
    std::vector<ScopeWaveLayer> lanes;
    static Ptr capture(std::span<const LayerPicture> pictures) {
        Ptr result=new ScopeWaveAssets;
        for (const auto& layer:pictures) if (hasScope(layer)) result->lanes.push_back(layer.wave);
        return std::ranges::any_of(result->lanes,[](const auto& lane){return bool(lane.wave);}) ? result : nullptr;
    }
    static Ptr at(const juce::ValueTree& pane) {
        return dynamic_cast<ScopeWaveAssets*>(pane["scopeAudio"].getObject());
    }
    static void attach(juce::ValueTree pane,const Ptr& data) {
        if (data) pane.setProperty("scopeAudio",juce::var(data.get()),nullptr);
        else pane.removeProperty("scopeAudio",nullptr);
    }
    std::size_t bytes() const {
        std::size_t size=4;
        for (const auto& lane:lanes) {
            size+=4;
            if (lane.wave) size+=10+static_cast<std::size_t>(lane.wave->end()-lane.wave->begin())*(lane.wave->hasStereo()?8:4);
        }
        return size;
    }
    bool write(juce::OutputStream& out) const {
        if (!out.writeInt(static_cast<int>(lanes.size()))) return false;
        for (const auto& lane:lanes) {
            const auto& audio=lane.wave;
            const auto count=audio ? static_cast<int>(audio->end()-audio->begin()) : 0;
            if (!out.writeInt(count)) return false;
            if (!count) continue;
            if (!out.writeInt64(audio->begin()) || !out.writeByte(static_cast<char>(lane.channel)) || !out.writeBool(audio->hasStereo())) return false;
            for (int ch=0;ch<(audio->hasStereo()?2:1);++ch) {
                const bool ok=audio->visit(audio->begin(),audio->end(),[&](auto left,auto right) {
                    const auto samples=ch ? right : left;
                    if constexpr (std::endian::native==std::endian::little)
                        return out.write(samples.data(),samples.size_bytes());
                    for (const auto x:samples) if (!out.writeFloat(x)) return false;
                    return true;
                });
                if (!ok) return false;
            }
        }
        return true;
    }
    static Ptr read(juce::MemoryInputStream& in,std::span<const LayerPicture> pictures) {
        if (in.getNumBytesRemaining()<4 || in.readInt()!=static_cast<int>(pictures.size())) return {};
        Ptr result=new ScopeWaveAssets;
        for (const auto& layer:pictures) {
            if (in.getNumBytesRemaining()<4) return {};
            const int frames=in.readInt();
            if (frames<0 || frames>adiview::ScopeAudioWindow::maximumFrames) return {};
            if (!frames) {result->lanes.emplace_back();continue;}
            if (in.getNumBytesRemaining()<10 || !hasScope(layer)) return {};
            const auto first=in.readInt64();
            const int channel=static_cast<unsigned char>(in.readByte()),pair=static_cast<unsigned char>(in.readByte());
            if (channel>static_cast<int>(adiview::ScopeChannel::MidSide) || pair>1 ||
                first!=layer.picture->scope.front().firstSample || first>std::numeric_limits<std::int64_t>::max()-frames ||
                first+frames-1>layer.picture->scope.back().lastSample) return {};
            const auto planeBytes=static_cast<std::size_t>(frames)*sizeof(float);
            const auto size=planeBytes*(pair+1);
            if (in.getNumBytesRemaining()<static_cast<juce::int64>(size)) return {};
            const auto* pcm=static_cast<const char*>(in.getData())+in.getPosition();
            adiview::ScopeAudioHistory history(frames);
            std::array<float,4096> left,right;
            for (int at=0;at<frames;) {
                const auto n=std::min(frames-at,static_cast<int>(left.size()));
                const auto readPlane=[&](const char* source,float* dest) {
                    if constexpr (std::endian::native==std::endian::little) std::memcpy(dest,source,n*sizeof(float));
                    else for (int i=0;i<n;++i) dest[i]=std::bit_cast<float>(juce::ByteOrder::littleEndianInt(source+sizeof(float)*i));
                };
                const auto* block=pcm+static_cast<std::size_t>(at)*sizeof(float);
                readPlane(block,left.data());
                if (pair) readPlane(block+planeBytes,right.data());
                history.append(first+at,0,std::span(left).first(n),pair ? std::span(right).first(n) : std::span<float>{});
                at+=n;
            }
            if (!in.setPosition(in.getPosition()+static_cast<juce::int64>(size))) return {};
            result->lanes.push_back({history.window(first,first+frames),static_cast<adiview::ScopeChannel>(channel)});
        }
        return result;
    }
};

// Keep immutable PCM out of the XML and out of copies made by editor Undo.
// The versioned trailer follows JUCE's existing XML blob in scope-bearing sessions.
inline constexpr int scopeWaveMagic=0x31575653; // SWV1 in little endian.
inline constexpr int scopeMetadataLimit=1024*1024;
template<class Visitor>
void visitFrozenPanes(juce::ValueTree tree,Visitor&& visitor) {
    if (tree.hasProperty("scopeFreeze")) visitor(tree);
    for (auto child:tree) visitFrozenPanes(child,visitor);
}
inline bool scopeDocumentFits(const juce::ValueTree& document) {
    std::size_t total=0;
    visitFrozenPanes(document,[&](auto pane) {
        if (auto asset=ScopeWaveAssets::at(pane)) total+=asset->bytes()+4;
    });
    auto stripped=document.createCopy();
    visitFrozenPanes(stripped,[](auto pane){ScopeWaveAssets::attach(pane,{});});
    const auto xml=stripped.createXml();
    if (!xml) return false;
    const auto metadata=xml->toString().getNumBytesAsUTF8()+16u;
    return metadata<scopeMetadataLimit && total+metadata+8<=static_cast<std::size_t>(std::numeric_limits<int>::max());
}
inline bool hasScopeAudio(const juce::ValueTree& document) {
    bool found=false;
    visitFrozenPanes(document,[&](auto pane){found|=ScopeWaveAssets::at(pane)!=nullptr;});
    return found;
}
inline bool saveWaveDocument(const juce::ValueTree& original,juce::MemoryBlock& bytes) {
    if (!hasScopeAudio(original)) {
        auto xml=original.createXml();
        if (!xml) return false;
        juce::AudioProcessor::copyXmlToBinary(*xml,bytes);
        return true;
    }
    auto document=original.createCopy();
    std::vector<ScopeWaveAssets::Ptr> assets;
    visitFrozenPanes(document,[&](auto pane) {
        assets.push_back(ScopeWaveAssets::at(pane));ScopeWaveAssets::attach(pane,{});
    });
    auto xml=document.createXml();
    if (!xml) return false;
    juce::AudioProcessor::copyXmlToBinary(*xml,bytes);
    if (std::ranges::none_of(assets,[](const auto& a){return a!=nullptr;})) return true;
    std::size_t total=bytes.getSize()+8+assets.size();
    for (const auto& asset:assets) if (asset) total+=asset->bytes();
    if (total>=static_cast<std::size_t>(std::numeric_limits<int>::max())) return false;
    juce::MemoryOutputStream out(bytes,true);
    out.preallocate(total);
    if (!out.writeInt(scopeWaveMagic) || !out.writeInt(static_cast<int>(assets.size()))) return false;
    for (const auto& asset:assets) {
        if (!out.writeBool(asset!=nullptr) || (asset && !asset->write(out))) return false;
    }
    return true;
}
inline juce::ValueTree readWaveDocument(const void* data,int size) {
    if (!data || size<9) return {};
    const auto* bytes=static_cast<const char*>(data);
    const auto length=juce::ByteOrder::littleEndianInt(bytes+4);
    if (!length || length>=scopeMetadataLimit || length>static_cast<unsigned>(size-9) || bytes[length+8]!=0) return {};
    const auto metadata=static_cast<int>(length)+9;
    const auto xml=juce::AudioProcessor::getXmlFromBinary(data,metadata);
    if (!xml) return {};
    auto document=juce::ValueTree::fromXml(*xml);
    if (metadata==size) return document;
    if (document.hasType("ViewLayout")) {
        if (int(document["version"])!=1 || document.getNumChildren()<1 || document.getNumChildren()>32) return {};
        juce::StringArray ids;
        for (auto screen:document)
            if (!screen.hasType("Screen") || screen.getNumChildren()!=1 || !validLayout(screen.getChild(0),0,ids)) return {};
    } else if (!validDocument(document,false)) return {};
    juce::MemoryInputStream in(bytes+metadata,static_cast<std::size_t>(size-metadata),false);
    if (in.getNumBytesRemaining()<8 || in.readInt()!=scopeWaveMagic) return {};
    const int count=in.readInt();
    int index=0;
    bool valid=count>0;
    visitFrozenPanes(document,[&](auto pane) {
        if (!valid || ++index>count || in.getNumBytesRemaining()<1) {valid=false;return;}
        const int present=static_cast<unsigned char>(in.readByte());
        ScopeWaveAssets::attach(pane,{});
        if (!present) return;
        if (present!=1) {valid=false;return;}
        const auto picture=decodeScope(pane["scopeFreeze"].toString());
        auto asset=picture ? ScopeWaveAssets::read(in,*picture) : ScopeWaveAssets::Ptr{};
        if (!asset) {valid=false;return;}
        ScopeWaveAssets::attach(pane,asset);
    });
    return valid && index==count && in.getNumBytesRemaining()==0 ? document : juce::ValueTree{};
}
}
