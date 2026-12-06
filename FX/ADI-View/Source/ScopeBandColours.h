// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopeWaveHistory.h"
#include "ScopeWaveFile.h"
#include "adi/dsp/biquad.hpp"
#include <juce_graphics/juce_graphics.h>
#include <optional>

namespace adi::view {
inline double scopeSampleDistance(std::int64_t sample,std::int64_t origin) noexcept {
    const auto a=static_cast<std::uint64_t>(sample),b=static_cast<std::uint64_t>(origin);
    return sample>=origin ? static_cast<double>(a-b) : -static_cast<double>(b-a);
}
inline juce::Colour waveformBandColour(const std::array<float,3>& bands) noexcept {
    const auto sum=std::max(.00001f,bands[0]+bands[1]+bands[2]);
    return juce::Colour::fromFloatRGBA(.23f+.73f*bands[0]/sum,.28f+.64f*bands[1]/sum,.33f+.64f*bands[2]/sum,.86f);
}

struct ScopeColourColumn {
    std::int64_t first{},last{};
    std::array<float,3> bands{};
};
using ScopeBandColours=std::vector<ScopeColourColumn>;

struct ScopeBandPaint {
    explicit ScopeBandPaint(const ScopeBandColours& columns) {
        if (columns.empty()) return;
        first=columns.front().first;
        end=columns.back().last+1;
        const auto firstColour=waveformBandColour(columns.front().bands);
        const auto lastColour=waveformBandColour(columns.back().bands);
        gradient=juce::ColourGradient(firstColour,0.f,0.f,lastColour,1.f,0.f,false);
        uniform=firstColour;
        constexpr auto epsilon=.0000001;
        double lastPosition=0.,lastStop=0.;
        auto previous=firstColour;
        for (std::size_t i=0;i<columns.size();++i) {
            const auto& column=columns[i];
            const auto offset=scopeSampleDistance(column.first,first)+.5*scopeSampleDistance(column.last,column.first);
            const auto position=std::clamp(offset/std::max(1.,scopeSampleDistance(end-1,first)),0.,1.);
            const auto colour=waveformBandColour(column.bands);
            if (colour!=previous) {
                uniform.reset();
                if (lastPosition-lastStop>epsilon && position-lastPosition>epsilon) gradient.addColour(lastPosition,previous);
                if (position>epsilon && position<1.-epsilon) {gradient.addColour(position,colour);lastStop=position;}
            }
            lastPosition=position;
            previous=colour;
        }
    }
    void set(juce::Graphics& g,juce::Rectangle<float> lane,ScopeAudioRange visible,float opacity=1.f) const {
        const auto solid=[&](juce::Colour colour) {g.setColour(colour.withMultipliedAlpha(opacity));};
        const auto fill=[&](juce::FillType brush) {brush.setOpacity(opacity);g.setFillType(brush);};
        if (uniform) {solid(*uniform);return;}
        if (scopeSampleDistance(visible.end,visible.first)<2. || scopeSampleDistance(end,first)<2.) {
            solid(gradient.getColourAtPosition(.5));
            return;
        }
        const auto span=scopeSampleDistance(end-1,first);
        const auto viewSpan=scopeSampleDistance(visible.end-1,visible.first);
        if (viewSpan<span*.125) {
            // A deep sample zoom can span a tiny fraction of a long phrase.
            // Crop the gradient in double precision before setting pixel coordinates.
            const auto start=scopeSampleDistance(visible.first,first)/span;
            const auto finish=scopeSampleDistance(visible.end-1,first)/span;
            const auto left=gradient.getColourAtPosition(std::clamp(start,0.,1.));
            const auto right=gradient.getColourAtPosition(std::clamp(finish,0.,1.));
            int lower=0,upper=gradient.getNumColours();
            while (lower<upper) {
                const int mid=lower+(upper-lower)/2;
                if (gradient.getColourPosition(mid)<=start) lower=mid+1;
                else upper=mid;
            }
            if (left==right && (lower==gradient.getNumColours() || gradient.getColourPosition(lower)>=finish)) {
                solid(left);return;
            }
            juce::ColourGradient zoom(left,lane.getX(),0.f,right,lane.getRight(),0.f,false);
            for (int i=lower;i<gradient.getNumColours() && gradient.getColourPosition(i)<finish;++i)
                zoom.addColour((gradient.getColourPosition(i)-start)/(finish-start),gradient.getColour(i));
            fill(juce::FillType(zoom));return;
        }
        const double scale=double(lane.getWidth())/viewSpan;
        const auto left=lane.getX()+static_cast<float>(scopeSampleDistance(first,visible.first)*scale);
        const auto right=lane.getX()+static_cast<float>(scopeSampleDistance(end-1,visible.first)*scale);
        // Graphics copies the prepared gradient before applying the transform.
        fill(juce::FillType(gradient).transformed(juce::AffineTransform::scale(right-left,1.f).translated(left,0.f)));
    }
    std::int64_t first{},end{};
    juce::ColourGradient gradient;
    std::optional<juce::Colour> uniform;
};

// Match the Waveform viewer's two filters and residual mid band, accumulating
// their peaks over the selected scope's own physical sample intervals.
template<class Cancel>
std::shared_ptr<const ScopeBandColours> scopeBandColours(const ScopeWaveLayer& layer,bool partner,double rate,
        std::span<const adiview::ScopeColumn> columns,Cancel cancelled) {
    if (!layer.wave || columns.empty() || columns.size()>512 || !std::isfinite(rate) || rate<=8000.) return {};
    auto output=std::make_shared<ScopeBandColours>();
    output->reserve(columns.size());
    const auto first=std::max(layer.wave->begin(),columns.front().firstSample);
    if (columns.back().lastSample==std::numeric_limits<std::int64_t>::max()) return {};
    const auto end=std::min(layer.wave->end(),columns.back().lastSample+1);
    if (first>=end) return {};
    auto previousFirst=columns.front().firstSample;
    auto previousEnd=columns.front().lastSample;
    for (const auto& item:columns) {
        if (item.firstSample<previousFirst || item.lastSample<previousEnd || item.firstSample>item.lastSample ||
            item.lastSample==std::numeric_limits<std::int64_t>::max()) return {};
        const auto left=std::max(first,item.firstSample),right=std::min(end-1,item.lastSample);
        if (left<=right) output->push_back({left,right,{}});
        previousFirst=item.firstSample;
        previousEnd=item.lastSample;
    }
    if (output->empty()) return {};
    struct Filter {
        adi::dsp::Biquad c;
        double z1{},z2{};
        double step(double x) noexcept {
            const auto y=c.b0*x+z1;
            z1=c.b1*x-c.a1*y+z2;
            z2=c.b2*x-c.a2*y;
            if (x==0. && std::abs(z1)<1.e-24 && std::abs(z2)<1.e-24) z1=z2=0.;
            return y;
        }
    };
    Filter low{adi::dsp::lowPass(rate,200.,.5)},high{adi::dsp::highPass(rate,4000.,.5)};
    std::array<float,4096> scratch;
    std::size_t column=0;
    auto position=layer.wave->begin();
    // The provided prefix seeds the filters, including when a crop starts
    // inside an existing phrase. No sample following the crop enters a bin.
    const bool complete=layer.wave->visit(position,end,[&](auto left,auto right) {
        if (cancelled()) return false;
        const auto samples=adiview::scopeProjection(left,right,layer.channel,partner,std::span(scratch).first(left.size()));
        for (float value:samples) {
            while (column<output->size() && position>(*output)[column].last) ++column;
            const auto x=std::clamp(adiview::finiteScopeValue(value),-1.e12,1.e12);
            const auto bass=low.step(x),treble=high.step(x);
            // A short capture can have more picture columns than samples.
            for (auto i=column;i<output->size() && (*output)[i].first<=position;++i) {
                if ((*output)[i].last<position) continue;
                auto& bands=(*output)[i].bands;
                bands[0]=std::max(bands[0],static_cast<float>(std::abs(bass)));
                bands[1]=std::max(bands[1],static_cast<float>(std::abs(x-bass-treble)));
                bands[2]=std::max(bands[2],static_cast<float>(std::abs(treble)));
            }
            ++position;
        }
        return true;
    });
    return complete ? output : nullptr;
}
}
