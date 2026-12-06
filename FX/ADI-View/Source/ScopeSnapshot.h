#pragma once
#include "SourceRows.h"
#include <cmath>

namespace adi::view
{
inline bool hasScope(const LayerPicture& layer)
{
    return layer.picture && !layer.picture->scope.empty();
}

// A scope picture keeps only what was drawn. The live spectrum and other
// subscriptions can release their buffers independently.
inline juce::String encodeScope(std::span<const LayerPicture> layers)
{
    const auto count=std::count_if(layers.begin(),layers.end(),hasScope);
    if (count<1 || count>17) return {};
    juce::MemoryOutputStream out;
    const bool stereo=std::any_of(layers.begin(),layers.end(),[](const auto& item){return hasScope(item) && !item.picture->scopeRight.empty();});
    const bool hasMidSide=std::any_of(layers.begin(),layers.end(),[](const auto& item){return hasScope(item) && item.picture->scopeMidSide;});
    const bool hasPhrase=std::any_of(layers.begin(),layers.end(),[](const auto& item) {
        return hasScope(item) && (item.picture->phraseFrame || item.picture->frozenPhrase);
    });
    out.writeInt(hasPhrase?4:hasMidSide?3:stereo?2:1);
    out.writeInt(static_cast<int>(count));
    for (const auto& layer:layers)
    {
        if (!hasScope(layer)) continue;
        const auto& data=*layer.picture;
        if (layer.name.size()>512 || data.scope.size()>512 || (data.scopeMidSide && data.scopeRight.empty()) || !(data.sampleRate>0) ||
            !std::isfinite(data.sampleRate)) return {};
        out.writeInt(static_cast<int>(layer.name.size()));
        out.write(layer.name.data(),layer.name.size());
        out.writeInt(static_cast<int>(layer.colour));
        out.writeDouble(data.sampleRate);
        if (hasMidSide || hasPhrase) out.writeBool(data.scopeMidSide);
        const auto writeColumns=[&](const auto& columns) {
            if (columns.size()>512) return false;
            out.writeInt(static_cast<int>(columns.size()));
            for (const auto& column:columns) {
                if (!std::isfinite(column.minimum) || !std::isfinite(column.maximum) ||
                    column.maximum<column.minimum || column.lastSample<column.firstSample) return false;
                out.writeFloat(column.minimum); out.writeFloat(column.maximum);
                out.writeInt64(column.firstSample); out.writeInt64(column.lastSample);
            }
            return true;
        };
        if (!writeColumns(data.scope) || ((stereo || hasPhrase) && !writeColumns(data.scopeRight))) return {};
        if (hasPhrase) {
            auto summary=data.frozenPhrase;
            if (!summary && data.phraseFrame)
                summary=adiview::summarizePhrase(adiview::measureFrozenPhrase(*data.phraseFrame));
            out.writeBool(summary.has_value());
            if (summary) {
                out.writeInt(summary->burstCount);out.writeInt(summary->gapCount);
                out.writeFloat(summary->loudest50Db);
                out.writeDouble(summary->shortestGapMs);out.writeDouble(summary->longestGapMs);
            }
        }
    }
    return juce::Base64::toBase64(out.getData(),out.getDataSize());
}

inline std::shared_ptr<const std::vector<LayerPicture>> decodeScope(const juce::String& encoded)
{
    if (encoded.isEmpty() || encoded.length()>600000) return {};
    juce::MemoryOutputStream buffer;
    if (!juce::Base64::convertFromBase64(buffer,encoded)) return {};
    juce::MemoryInputStream in(buffer.getData(),buffer.getDataSize(),false);
    if (in.getNumBytesRemaining()<8) return {};
    const int version=in.readInt();
    if (version<1 || version>4) return {};
    const int count=in.readInt();
    if (count<1 || count>17) return {};
    auto layers=std::make_shared<std::vector<LayerPicture>>();
    layers->reserve(static_cast<std::size_t>(count));
    for (int lane=0;lane<count;++lane)
    {
        if (in.getNumBytesRemaining()<4) return {};
        const int length=in.readInt();
        if (length<0 || length>512 || in.getNumBytesRemaining()<length+16) return {};
        std::string name(static_cast<std::size_t>(length),'\0');
        if (in.read(name.data(),length)!=length) return {};
        const auto colour=static_cast<std::uint32_t>(in.readInt());
        auto data=std::make_shared<adiview::AnalysisSnapshot>();
        data->sampleRate=in.readDouble();
        if (!(data->sampleRate>0) || !std::isfinite(data->sampleRate)) return {};
        if (version>=3) {
            if (in.getNumBytesRemaining()<1) return {};
            data->scopeMidSide=in.readBool();
        }
        const auto readColumns=[&](auto& target,int minimum) {
            if (in.getNumBytesRemaining()<4) return false;
            const int columns=in.readInt();
            if (columns<minimum || columns>512 || in.getNumBytesRemaining()<columns*24) return false;
            target.resize(static_cast<std::size_t>(columns));
            for (auto& column:target) {
                column.minimum=in.readFloat(); column.maximum=in.readFloat();
                column.firstSample=in.readInt64(); column.lastSample=in.readInt64();
                if (!std::isfinite(column.minimum) || !std::isfinite(column.maximum) ||
                    column.maximum<column.minimum || column.lastSample<column.firstSample) return false;
            }
            return true;
        };
        if (!readColumns(data->scope,1) || (version>=2 && !readColumns(data->scopeRight,0))) return {};
        if (data->scopeMidSide && data->scopeRight.empty()) return {};
        if (version==4) {
            if (in.getNumBytesRemaining()<1) return {};
            if (in.readBool()) {
                if (in.getNumBytesRemaining()<28) return {};
                adiview::PhraseSummary summary;
                summary.burstCount=in.readInt();summary.gapCount=in.readInt();
                summary.loudest50Db=in.readFloat();
                summary.shortestGapMs=in.readDouble();summary.longestGapMs=in.readDouble();
                if (summary.burstCount<0 || summary.burstCount>adiview::PhraseFrame::count ||
                    summary.gapCount<0 || summary.gapCount>std::max(0,summary.burstCount-1) ||
                    !std::isfinite(summary.loudest50Db) || !std::isfinite(summary.shortestGapMs) ||
                    !std::isfinite(summary.longestGapMs) || summary.shortestGapMs<0. ||
                    summary.longestGapMs<summary.shortestGapMs) return {};
                data->frozenPhrase=summary;
            }
        }
        layers->push_back({0,colour,std::move(name),std::move(data)});
    }
    return in.getNumBytesRemaining()==0 ? layers : nullptr;
}
}
