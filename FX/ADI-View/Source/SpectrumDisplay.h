#pragma once
#include <juce_data_structures/juce_data_structures.h>
#include <juce_graphics/juce_graphics.h>
#include <span>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace adi::view
{
struct SpectrumDisplay
{
    double low=20., high=24000., bottom=-96., top=0., tilt=0.;
    bool fill=false, cursor=false;

    static SpectrumDisplay read(const juce::ValueTree& node)
    {
        SpectrumDisplay result;
        if (bool(node["spectrumDisplay"]))
            result={10.,20000.,-80.,-13.,4.5,true,true};
        const auto bounded=[&](const char* key,double initial,double lower,double upper)
        {
            const double value=node.getProperty(key,initial);
            return std::isfinite(value)?std::clamp(value,lower,upper):initial;
        };
        result.low=bounded("lowHz",result.low,5.,500.);
        result.high=bounded("highHz",result.high,1000.,48000.);
        result.top=bounded("topDb",result.top,-60.,12.);
        result.bottom=bounded("bottomDb",result.bottom,-140.,std::min(-20.,result.top-1.));
        result.tilt=bounded("tilt",result.tilt,0.,12.);
        result.fill=node.getProperty("fill",result.fill);
        result.cursor=node.getProperty("cursor",result.cursor);
        return result;
    }
    double at(double fraction,double upper) const {return low*std::pow(upper/low,fraction);}
    double position(double hz,double upper) const {return std::log(hz/low)/std::log(upper/low);}
};

struct SpectrumColumns
{
    double lower{},upper{},step{};
    std::size_t count{};
    std::vector<int> bins;
    std::vector<float> octaves;
    void update(const SpectrumDisplay& settings,double maximum,double binHz,std::size_t binCount,int width)
    {
        if (step==binHz && upper==maximum && lower==settings.low && count==binCount
            && bins.size()==static_cast<std::size_t>(width)+1) return;
        step=binHz; upper=maximum; count=binCount; lower=settings.low;
        bins.resize(static_cast<std::size_t>(width)+1);
        octaves.resize(bins.size());
        const double start=std::log2(lower/1000.);
        const double span=std::log2(upper/lower);
        for(std::size_t i=0;i<bins.size();++i)
        {
            const double octave=start+span*static_cast<double>(i)/width;
            octaves[i]=static_cast<float>(octave);
            bins[i]=std::clamp(juce::roundToInt(1000.*std::exp2(octave)/step),0,static_cast<int>(count)-1);
        }
    }
};

inline void paintSpectrumLayer(juce::Graphics& g, juce::Rectangle<int> box, const SpectrumDisplay& display,
                               SpectrumColumns& columns, std::span<const float> levels, double binHz,
                               double upperHz, juce::Colour colour)
{
    if (box.isEmpty() || levels.size() < 2 || binHz <= 0. || upperHz <= display.low) return;
    const auto lastHz = static_cast<double>(levels.size() - 1) * binHz;
    if (lastHz < display.low) return;
    const int width = box.getWidth();
    columns.update(display, upperHz, binHz, levels.size(), width);
    const int traceWidth = lastHz >= upperHz ? width : juce::jlimit(1, width,
        1 + static_cast<int>(std::floor(display.position(lastHz, upperHz) * width)));
    juce::Path trace;
    for (int x = 0; x < traceWidth; ++x)
    {
        const auto first = columns.bins[static_cast<size_t>(x)];
        const auto last = columns.bins[static_cast<size_t>(x + 1)];
        const double peak = *std::max_element(levels.begin() + first, levels.begin() + last + 1);
        const auto db = peak + display.tilt * columns.octaves[static_cast<size_t>(x)];
        const auto fraction = static_cast<float>(std::clamp((db - display.bottom) / (display.top - display.bottom), 0., 1.));
        const float px = static_cast<float>(box.getX() + x);
        const float py = static_cast<float>(box.getBottom()) - fraction * static_cast<float>(box.getHeight());
        if (x == 0) trace.startNewSubPath(px, py);
        else trace.lineTo(px, py);
    }
    g.setColour(colour);
    g.strokePath(trace, juce::PathStrokeType(1.5f));
    if (display.fill)
    {
        trace.lineTo(static_cast<float>(box.getX() + traceWidth - 1), static_cast<float>(box.getBottom()));
        trace.lineTo(static_cast<float>(box.getX()), static_cast<float>(box.getBottom()));
        trace.closeSubPath();
        g.setColour(colour.withAlpha(.14f));
        g.fillPath(trace);
    }
}

}
