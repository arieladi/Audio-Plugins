#pragma once
#include "../Analysis/ViewAnalysis.h"
#include "ScopeWaveHistory.h"
#include <juce_graphics/juce_graphics.h>
#include <string>

namespace adi::view
{
struct LayerPicture
{
    std::uint64_t liveId {};
    std::uint32_t colour {};
    std::string name;
    std::shared_ptr<const adiview::AnalysisSnapshot> picture;
    ScopeWaveLayer wave{};
};

inline int sourceRowHeight(bool loudness,int width) noexcept
{
    return loudness ? (width<390 ? 49 : 24) : 43;
}
void paintSourceRows(juce::Graphics&,juce::Rectangle<int>,std::span<const LayerPicture>,
                     bool loudness,int offset,int weighting=0);
}
