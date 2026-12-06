#pragma once
#include "SourceRows.h"
#include <juce_core/juce_core.h>
#include <charconv>
#include <cmath>
#include <limits>

namespace adi::view
{
using SpectrumLayers = std::vector<LayerPicture>;

inline bool hasSpectrum(const LayerPicture& layer)
{
    return layer.picture && layer.picture->spectrumDb.size() >= 2 && layer.picture->binHz > 0;
}

// Keep only calibrated bins. A freeze must release the live worker's history frames.
inline juce::String encodeSpectrum(std::span<const LayerPicture> layers)
{
    juce::MemoryOutputStream data;
    const int count = static_cast<int>(std::count_if(layers.begin(), layers.end(), hasSpectrum));
    if (count < 1 || count > 17) return {};
    data.writeInt(1);
    data.writeInt(count);
    for (const auto& layer : layers)
    {
        if (!hasSpectrum(layer)) continue;
        const auto& spectrum = *layer.picture;
        if (layer.name.size() > 512 || spectrum.spectrumDb.size() > 32769) return {};
        data.writeInt(static_cast<int>(layer.name.size()));
        data.write(layer.name.data(), layer.name.size());
        data.writeInt(static_cast<int>(layer.colour));
        data.writeDouble(spectrum.sampleRate);
        data.writeDouble(spectrum.binHz);
        data.writeInt(static_cast<int>(spectrum.spectrumDb.size()));
        for (float db : spectrum.spectrumDb) data.writeFloat(db);
    }
    return juce::Base64::toBase64(data.getData(), data.getDataSize());
}

inline std::shared_ptr<const SpectrumLayers> decodeSpectrum(const juce::String& encoded)
{
    if (encoded.isEmpty() || encoded.length() > 1024 * 1024) return {};
    juce::MemoryOutputStream decoded;
    if (!juce::Base64::convertFromBase64(decoded, encoded)) return {};
    juce::MemoryInputStream stream(decoded.getData(), decoded.getDataSize(), false);
    if (stream.getNumBytesRemaining() < 8 || stream.readInt() != 1) return {};
    const int count = stream.readInt();
    if (count < 1 || count > 17) return {};
    auto layers = std::make_shared<SpectrumLayers>();
    for (int i = 0; i < count; ++i)
    {
        if (stream.getNumBytesRemaining() < 4) return {};
        const int length = stream.readInt();
        if (length < 0 || length > 512 || stream.getNumBytesRemaining() < length + 24) return {};
        std::string name(static_cast<size_t>(length), '\0');
        if (stream.read(name.data(), length) != length) return {};
        const auto colour = static_cast<std::uint32_t>(stream.readInt());
        auto spectrum = std::make_shared<adiview::AnalysisSnapshot>();
        spectrum->sampleRate = stream.readDouble();
        spectrum->binHz = stream.readDouble();
        const int bins = stream.readInt();
        if (!std::isfinite(spectrum->sampleRate) || spectrum->sampleRate <= 0 ||
            !std::isfinite(spectrum->binHz) || spectrum->binHz <= 0 ||
            bins < 2 || bins > 32769 || stream.getNumBytesRemaining() < 4 * bins) return {};
        spectrum->spectrumDb.resize(static_cast<size_t>(bins));
        for (float& db : spectrum->spectrumDb)
        {
            db = stream.readFloat();
            if (!std::isfinite(db)) return {};
        }
        layers->push_back({0, colour, std::move(name), std::move(spectrum)});
    }
    if (stream.getNumBytesRemaining() != 0) return {};
    return layers;
}

inline bool writeSpectrumCsv(juce::OutputStream& out, std::span<const LayerPicture> layers)
{
    auto write = [&](std::string_view text) { return out.write(text.data(), text.size()); };
    auto number = [&](auto value) {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
            std::chars_format::general, std::numeric_limits<decltype(value)>::max_digits10);
        return result.ec == std::errc() && write({buffer, static_cast<size_t>(result.ptr - buffer)});
    };
    if (!write("Source,SampleRateHz,FrequencyHz,LevelDbFS\r\n")) return false;
    for (const auto& layer : layers)
    {
        if (!hasSpectrum(layer)) continue;
        std::string label = "\"";
        for (char c : layer.name) { if (c == '"') label += '"'; label += c; }
        label += "\",";
        const auto& spectrum = *layer.picture;
        for (size_t i = 0; i < spectrum.spectrumDb.size(); ++i)
        {
            if (!write(label) || !number(spectrum.sampleRate) || !write(",") ||
                !number(static_cast<double>(i) * spectrum.binHz) || !write(",") ||
                !number(spectrum.spectrumDb[i]) || !write("\r\n")) return false;
        }
    }
    return true;
}
}
