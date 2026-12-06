// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Source/ScopePeakOverviewJobs.h"
#include "adi/dsp/colour_waveform.hpp"
#include <numbers>

namespace adi::view::tests {
inline bool scopeBandColourCases(double rate) {
    constexpr int count=20;
    constexpr std::int64_t origin=1024001;
    const auto frames=static_cast<int>(std::ceil(count*rate/256.));
    std::vector<float> left(frames),right(frames),fold(frames);
    for (int i=0;i<frames;++i) {
        const auto t=2.*std::numbers::pi*i/rate;
        left[static_cast<std::size_t>(i)]=static_cast<float>(.71*std::sin(71.*t)+.17*std::sin(977.*t));
        right[static_cast<std::size_t>(i)]=static_cast<float>(.42*std::sin(8900.*t)-.17*std::sin(977.*t));
    }
    adiview::ScopeAudioHistory history(frames);
    history.append(origin,1,left,right);
    const auto window=history.window(origin,origin+frames);
    std::vector<adiview::ScopeColumn> columns;
    for (int i=0;i<count;++i) {
        const auto start=static_cast<std::int64_t>(std::ceil(i*rate/256.));
        const auto finish=static_cast<std::int64_t>(std::ceil((i+1)*rate/256.));
        columns.push_back({-1.f,1.f,origin+start,origin+finish-1});
    }
    const auto no=[] {return false;};
    for (auto channel:{adiview::ScopeChannel::Stereo,adiview::ScopeChannel::MidSide}) {
        for (bool partner:{false,true}) {
            const auto projected=adiview::scopeProjection(left,right,channel,partner,fold);
            adi::dsp::ColourWaveformCapture waveform;
            if (!waveform.prepare(rate) || !waveform.feed(projected,projected,origin)) return false;
            const auto reading=waveform.reading();
            const auto bands=scopeBandColours({window,channel},partner,rate,columns,no);
            if (!bands || bands->size()!=count || reading.size!=count) return false;
            for (std::size_t i=0;i<bands->size();++i) {
                if ((*bands)[i].first!=columns[i].firstSample || (*bands)[i].last!=columns[i].lastSample ||
                    (*bands)[i].bands!=reading.columns[i].bands) return false;
            }
            const auto cropped=scopeBandColours({window,channel},partner,rate,std::span(columns).subspan(3),no);
            if (!cropped || cropped->front().bands!=(*bands)[3].bands || cropped->back().bands!=bands->back().bands) return false;
            if (scopeBandColours({window,channel},partner,rate,columns,[]{return true;})) return false;
        }
    }
    auto limited=columns;
    limited.front().firstSample-=100;
    limited.back().lastSample+=100;
    const auto clipped=scopeBandColours({window,adiview::ScopeChannel::Left},false,rate,limited,no);
    if (!clipped || clipped->front().first!=origin || clipped->back().last!=origin+frames-1) return false;
    std::array<adiview::ScopeColumn,2> repeated{columns[2],columns[2]};
    const auto matching=scopeBandColours({window,adiview::ScopeChannel::Left},false,rate,repeated,no);
    if (!matching || matching->size()!=2 || (*matching)[0].bands!=(*matching)[1].bands ||
        scopeSampleDistance(INT64_C(1152921504606846977),INT64_C(1152921504606846976))!=1.) return false;
    if (rate==48000.) {
        constexpr std::int64_t late=INT64_C(1152921504606846976);
        ScopeBandPaint palette({{late,late+127,{1.f,0.f,0.f}},{late+128,late+255,{0.f,0.f,1.f}}});
        const juce::Rectangle<float> strip(0,0,256,2);
        const auto paint=[&](ScopeAudioRange visible,float opacity) {
            juce::Image image(juce::Image::ARGB,256,2,true,juce::SoftwareImageType{});
            {juce::Graphics surface(image);palette.set(surface,strip,visible,opacity);surface.fillRect(strip);}
            return image;
        };
        const auto whole=paint({late,late+256},1.f),detail=paint({late+128,late+132},1.f);
        if (whole.getPixelAt(2,0).getRed()<=whole.getPixelAt(2,0).getBlue() ||
            whole.getPixelAt(245,0).getRed()>=whole.getPixelAt(245,0).getBlue()) return false;
        const auto atCentre=whole.getPixelAt(130,0),zoomed=detail.getPixelAt(128,0);
        if (std::abs(atCentre.getRed()-zoomed.getRed())>4 || std::abs(atCentre.getBlue()-zoomed.getBlue())>4 ||
            paint({late,late+256},.5f).getPixelAt(120,0).getAlpha()>=atCentre.getAlpha()) return false;
        ScopePeakOverviewJobs jobs;
        const ScopeWaveLayer source{window,adiview::ScopeChannel::Left};
        std::array<ScopePeakOverviewJobs::Colours,2> shared;
        auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while ((!shared[0] || !shared[1]) && std::chrono::steady_clock::now()<until) {
            shared[0]=jobs.requestColours("first",0,false,source,columns,rate);
            shared[1]=jobs.requestColours("second",0,false,source,columns,rate);
            if (!shared[0] || !shared[1]) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!shared[0] || shared[0]!=shared[1] || !jobs.takeUpdates()) return false;
        jobs.endPane("first",0);
        if (jobs.requestColours("second",0,false,source,columns,rate)!=shared[1] || jobs.takeUpdates()) return false;
        if (jobs.requestColours("second",0,false,source,columns,0.)) return false;
    }
    const auto colour=waveformBandColour({0.f,0.f,1.f});
    return colour.getBlue()>colour.getRed() && colour.getBlue()>colour.getGreen();
}
}
