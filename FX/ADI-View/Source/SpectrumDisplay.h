#pragma once
#include "../Analysis/ViewAnalysis.h"
#include <juce_data_structures/juce_data_structures.h>
#include <juce_graphics/juce_graphics.h>
#include <span>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <vector>

namespace adi::view
{
struct SpectrumDisplay
{
    double low=20., high=24000., bottom=-96., top=0., tilt=0.;
    bool fill=false, cursor=false;
    int fftSize=0;
    int averagingMs=0;
    int smoothingOctave=0;
    bool peakHold=false;
    adiview::SpectrumChannelMode channels=adiview::SpectrumChannelMode::Combined;

    static constexpr std::array<int,8> fftSizes {0,1024,2048,4096,8192,16384,32768,65536};
    static constexpr std::array<int,8> averagingTimesMs {0,50,100,250,500,1000,2000,5000};
    static constexpr std::array<int,4> smoothingFractions {0,12,6,3};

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
        const int fft=int(node.getProperty("spectrumFftSize",0));
        if (fft>=1024 && fft<=65536 && std::has_single_bit(static_cast<unsigned>(fft)))
            result.fftSize=fft;
        const int avg=int(node.getProperty("spectrumAvgMs",0));
        if (avg>=0 && avg<=10000) result.averagingMs=avg;
        const int smooth=int(node.getProperty("spectrumSmoothing",0));
        if (smooth==3 || smooth==6 || smooth==12) result.smoothingOctave=smooth;
        result.peakHold=bool(node.getProperty("spectrumPeakHold",false));
        const int mode=int(node.getProperty("spectrumChannels",0));
        if (mode>=0 && mode<=static_cast<int>(adiview::SpectrumChannelMode::MidSide))
            result.channels=static_cast<adiview::SpectrumChannelMode>(mode);
        return result;
    }
    adiview::SpectrumSettings acquisition() const noexcept
    {
        return {fftSize, static_cast<double>(averagingMs) * .001, channels};
    }
    double at(double fraction,double upper) const {return low*std::pow(upper/low,fraction);}
    double position(double hz,double upper) const {return std::log(hz/low)/std::log(upper/low);}
};

inline juce::String formatNoteAndCents(double hz)
{
    if (!std::isfinite(hz) || hz <= 0.) return {};
    static constexpr std::array<const char*,12> names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    const double midi = 69. + 12. * std::log2(hz / 440.);
    if (!std::isfinite(midi)) return {};
    const int nearest = static_cast<int>(std::llround(midi));
    const int cents = static_cast<int>(std::llround((midi - static_cast<double>(nearest)) * 100.));
    const int pc = ((nearest % 12) + 12) % 12;
    const int octave = (nearest - pc) / 12 - 1;
    juce::String text(names[static_cast<std::size_t>(pc)]);
    text += juce::String(octave);
    text += cents > 0 ? " +" : " ";
    text += juce::String(cents);
    text += "c";
    return text;
}

inline juce::String formatSpectrumCursor(double hz, double db)
{
    const auto note = formatNoteAndCents(hz);
    juce::String text = juce::String(hz, hz < 100. ? 1 : 0) + " Hz";
    if (note.isNotEmpty()) text += "   " + note;
    text += "   " + juce::String(db, 1) + " dB";
    return text;
}

inline std::span<const float> smoothSpectrumOctave(std::span<const float> levels, int fraction, std::vector<float>& output)
{
    if ((fraction != 3 && fraction != 6 && fraction != 12) || levels.size() < 2)
        return levels;
    const std::size_t count = levels.size();
    std::vector<double> prefix(count + 1, 0.);
    for (std::size_t i = 0; i < count; ++i)
    {
        const float db = levels[i];
        const double p = (std::isfinite(db) && db > -199.9f) ? std::pow(10., static_cast<double>(db) * 0.1) : 0.;
        prefix[i + 1] = prefix[i] + p;
    }
    const auto integral = [&](double x) noexcept -> double {
        x = std::clamp(x, 0., static_cast<double>(count));
        const auto idx = static_cast<std::size_t>(x);
        if (idx >= count) return prefix[count];
        return prefix[idx] + (x - static_cast<double>(idx)) * (prefix[idx + 1] - prefix[idx]);
    };
    const double halfRatio = std::exp2(0.5 / static_cast<double>(fraction));
    output.resize(count);
    output[0] = levels[0];
    for (std::size_t k = 1; k < count; ++k)
    {
        const double center = static_cast<double>(k);
        const double lo = std::clamp(center / halfRatio + 0.5, 0., static_cast<double>(count));
        const double hi = std::clamp(center * halfRatio + 0.5, 0., static_cast<double>(count));
        const double span = hi - lo;
        const double mean = span > 0. ? (integral(hi) - integral(lo)) / span : 0.;
        output[k] = mean > 0. ? static_cast<float>(std::max(-200., 10. * std::log10(mean))) : -200.f;
    }
    return output;
}

class SpectrumPeakHold
{
    struct Trace
    {
        double sampleRate{};
        double binHz{};
        std::vector<float> db;
    };
    std::map<std::pair<std::uint64_t,int>,Trace> traces;
public:
    void update(std::uint64_t liveId, int channel, double sampleRate, double binHz, std::span<const float> levels)
    {
        if (levels.empty() || !(sampleRate > 0.) || !(binHz > 0.)) return;
        auto& trace = traces[{liveId, channel}];
        if (trace.sampleRate != sampleRate || trace.binHz != binHz || trace.db.size() != levels.size())
        {
            trace.sampleRate = sampleRate;
            trace.binHz = binHz;
            trace.db.assign(levels.begin(), levels.end());
            return;
        }
        for (std::size_t i = 0; i < levels.size(); ++i)
            trace.db[i] = std::max(trace.db[i], levels[i]);
    }
    std::span<const float> held(std::uint64_t liveId, int channel) const noexcept
    {
        const auto it = traces.find({liveId, channel});
        return it == traces.end() ? std::span<const float>{} : std::span<const float>(it->second.db);
    }
    void clear() noexcept { traces.clear(); }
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
                               double upperHz, juce::Colour colour, bool allowFill = true, float strokeWidth = 1.5f)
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
    g.strokePath(trace, juce::PathStrokeType(strokeWidth));
    if (allowFill && display.fill)
    {
        trace.lineTo(static_cast<float>(box.getX() + traceWidth - 1), static_cast<float>(box.getBottom()));
        trace.lineTo(static_cast<float>(box.getX()), static_cast<float>(box.getBottom()));
        trace.closeSubPath();
        g.setColour(colour.withAlpha(.14f));
        g.fillPath(trace);
    }
}

}
