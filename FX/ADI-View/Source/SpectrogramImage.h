// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Analysis/ViewAnalysis.h"
#include "../Analysis/upstream/adi/ui/analysis_palettes.hpp"
#include "SourceRows.h"
#include <juce_data_structures/juce_data_structures.h>
#include <juce_graphics/juce_graphics.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace adi::view {
struct SpectrogramDisplay {
    double lowHz = 20., highHz = 20000., floorDb = -96., ceilingDb = 0., gamma = 1.;
    int speed = 30;
    juce::String palette = "adi";
    bool reverse = false, sweep = false, ruler = true;
    static constexpr std::array<int,5> speeds {10, 20, 30, 60, 120};
    static SpectrogramDisplay read(const juce::ValueTree& node) {
        SpectrogramDisplay result;
        const auto bounded = [&](const char* key, double initial, double lower, double upper) {
            const double value = node.getProperty(key, initial);
            return std::isfinite(value) ? std::clamp(value, lower, upper) : initial;
        };
        result.lowHz = bounded("spectrogramLowHz", 20., 5., 10000.);
        result.highHz = bounded("spectrogramHighHz", 20000., std::max(100., result.lowHz * 1.25), 48000.);
        result.ceilingDb = bounded("spectrogramCeilingDb", 0., -60., 12.);
        result.floorDb = bounded("spectrogramFloorDb", -96., -140., std::min(-20., result.ceilingDb - 6.));
        result.gamma = bounded("gamma", 1., 0.5, 2.0);
        const int spd = int(node.getProperty("spectrogramSpeed", 30));
        if (std::find(speeds.begin(), speeds.end(), spd) != speeds.end()) result.speed = spd;
        result.palette = node.getProperty("palette", "adi").toString();
        result.reverse = bool(node["reverse"]);
        result.sweep = bool(node["sweep"]);
        result.ruler = bool(node.getProperty("ruler", true));
        return result;
    }
    adiview::SpectrogramSettings acquisition() const noexcept {
        return {lowHz, highHz, static_cast<double>(speed)};
    }
};

inline juce::String encodeSpectrogram(const adiview::AnalysisSnapshot& frame) {
    const auto& cols = frame.spectrogram;
    if (cols.empty() || cols.size() > 240 || !std::isfinite(frame.sampleRate) || frame.sampleRate <= 0.)
        return {};
    juce::MemoryOutputStream data;
    data.writeInt(1);
    data.writeDouble(frame.sampleRate);
    data.writeInt(static_cast<int>(cols.size()));
    const double nyquist = frame.sampleRate * 0.5;
    for (const auto& ptr : cols) {
        if (!ptr) return {};
        const auto& col = *ptr;
        const float lo = col.hasDb ? col.lowHz : 20.f;
        const float hi = col.hasDb ? col.highHz : static_cast<float>(std::min(20000., nyquist));
        data.writeInt64(col.endSample);
        data.writeFloat(lo);
        data.writeFloat(hi);
        for (std::size_t b = 0; b < adiview::SpectrogramColumn::bands; ++b) {
            const double db = col.hasDb
                ? static_cast<double>(col.db[b])
                : (static_cast<double>(col.level[b]) * (96. / 255.) - 96.);
            const double finiteDb = std::isfinite(db) ? std::clamp(db, -200., 120.) : -200.;
            data.writeShort(static_cast<short>(std::lround(finiteDb * 100.)));
        }
    }
    return juce::Base64::toBase64(data.getData(), data.getDataSize());
}

inline std::shared_ptr<const std::vector<LayerPicture>> decodeSpectrogram(const juce::String& encoded) {
    if (encoded.isEmpty() || encoded.length() > 1024 * 1024) return {};
    juce::MemoryOutputStream decoded;
    if (!juce::Base64::convertFromBase64(decoded, encoded)) return {};
    juce::MemoryInputStream stream(decoded.getData(), decoded.getDataSize(), false);
    if (stream.getNumBytesRemaining() < 16) return {};
    if (stream.readInt() != 1) return {};
    const double rate = stream.readDouble();
    const int count = stream.readInt();
    if (!std::isfinite(rate) || rate <= 0. || count < 1 || count > 240) return {};
    constexpr int bytesPerColumn = 8 + 4 + 4 + 2 * static_cast<int>(adiview::SpectrogramColumn::bands);
    if (stream.getNumBytesRemaining() != static_cast<juce::int64>(count) * bytesPerColumn) return {};
    auto snapshot = std::make_shared<adiview::AnalysisSnapshot>();
    snapshot->sampleRate = rate;
    snapshot->spectrogram.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        auto col = std::make_shared<adiview::SpectrogramColumn>();
        col->endSample = stream.readInt64();
        col->lowHz = stream.readFloat();
        col->highHz = stream.readFloat();
        if (!std::isfinite(col->lowHz) || !std::isfinite(col->highHz) || col->lowHz <= 0.f || col->highHz <= col->lowHz)
            return {};
        col->hasDb = true;
        for (std::size_t b = 0; b < adiview::SpectrogramColumn::bands; ++b) {
            const float db = static_cast<float>(stream.readShort()) * 0.01f;
            col->db[b] = db;
            const float clamped = std::clamp(db, -96.f, 0.f);
            col->level[b] = static_cast<std::uint8_t>(std::lround((clamped + 96.f) * (255.f / 96.f)));
        }
        snapshot->spectrogram.push_back(std::move(col));
    }
    auto layers = std::make_shared<std::vector<LayerPicture>>();
    layers->push_back({0, 0xff69cdadU, "Spectrogram", std::move(snapshot), {}});
    return layers;
}

class SpectrogramImage {
    static constexpr int width=240, height=static_cast<int>(adiview::SpectrogramColumn::bands);
    juce::Image image;
    std::shared_ptr<const adiview::SpectrogramColumn> last;
    std::array<juce::Colour,256> lut {};
    int next=0, used=0;
    std::size_t palette=adi::ui::palettes::count;
    bool reversed=false;
    double curve=1.;
    double renderedFloor=-96., renderedCeiling=0., renderedLow=20., renderedHigh=20000., renderedRate=0.;
    void clear() {
        if (!image.isValid()) image=juce::Image(juce::Image::RGB,width,height,true,juce::SoftwareImageType{});
        next=used=0;
        last.reset();
    }
    void setColours(std::size_t index,bool reverse,double gamma) {
        curve=gamma;
        palette=index;
        reversed=reverse;
        for (int i=0;i<256;++i) {
            const auto corrected=juce::roundToInt(255.*std::pow(i/255.,gamma));
            const int level=reverse ? 255-corrected : corrected;
            if (index) lut[static_cast<size_t>(i)]=juce::Colour(0xff000000U|adi::ui::palettes::rgb(index,static_cast<uint8_t>(level)));
            else {
                const juce::Colour dark(0xff11181dU), mid(0xff307986U), high(0xff8bf1c4U), bright(0xffffd784U);
                lut[static_cast<size_t>(i)]=level<110 ? dark.interpolatedWith(mid,float(level)/110.f) :
                    level<195 ? mid.interpolatedWith(high,float(level-110)/85.f) : high.interpolatedWith(bright,float(level-195)/60.f);
            }
        }
        clear();
    }
    static double columnDbAt(const adiview::SpectrogramColumn& col, double hz, double defaultUpper) noexcept {
        const double colLow = col.hasDb ? static_cast<double>(col.lowHz) : 20.;
        const double colHigh = col.hasDb ? static_cast<double>(col.highHz) : defaultUpper;
        if (!(colHigh > colLow) || hz < colLow || hz > colHigh) return -200.;
        const double pos = static_cast<double>(height) * std::log(hz / colLow) / std::log(colHigh / colLow);
        const int idx = std::clamp(static_cast<int>(std::floor(pos)), 0, height - 1);
        return col.hasDb
            ? static_cast<double>(col.db[static_cast<std::size_t>(idx)])
            : (static_cast<double>(col.level[static_cast<std::size_t>(idx)]) * (96. / 255.) - 96.);
    }
public:
    void paint(juce::Graphics& g,juce::Rectangle<int> area,const adiview::AnalysisSnapshot& frame,
               const SpectrogramDisplay& display,juce::Point<int> pointer) {
        if (area.isEmpty()) return;
        const double gamma = std::isfinite(display.gamma) ? std::clamp(display.gamma, 0.5, 2.0) : 1.0;
        const double nyquist = frame.sampleRate > 0. ? frame.sampleRate * 0.5 : 24000.;
        const double dispLow = std::min(display.lowHz, nyquist * 0.8);
        const double dispHigh = std::clamp(display.highHz, dispLow * 1.25, nyquist);
        const double ceilingDb = std::isfinite(display.ceilingDb) ? std::clamp(display.ceilingDb, -60., 12.) : 0.;
        const double floorDb = std::isfinite(display.floorDb) ? std::clamp(display.floorDb, -140., std::min(-20., ceilingDb - 6.)) : -96.;
        const double dbSpan = std::max(1., ceilingDb - floorDb);
        const auto index=adi::ui::palettes::find(display.palette.toStdString());
        if (index!=palette || display.reverse!=reversed || gamma!=curve) setColours(index,display.reverse,gamma);
        if (floorDb!=renderedFloor || ceilingDb!=renderedCeiling || dispLow!=renderedLow || dispHigh!=renderedHigh || frame.sampleRate!=renderedRate) {
            renderedFloor=floorDb; renderedCeiling=ceilingDb; renderedLow=dispLow; renderedHigh=dispHigh; renderedRate=frame.sampleRate;
            clear();
        }
        const auto& history=frame.spectrogram;
        if (history.empty()) { if (last) clear(); return; }
        const double defaultUpper = std::min(20000., nyquist);
        if (history.back()!=last) {
            auto from=history.begin();
            if (last) {
                const auto found=std::find(history.rbegin(),history.rend(),last);
                if (found!=history.rend()) from=found.base();
                else clear();
            }
            juce::Image::BitmapData pixels(image,juce::Image::BitmapData::readWrite);
            const double logRatio = std::log(dispHigh / dispLow);
            for (;from!=history.end();++from) {
                const auto& col = **from;
                const double colLow = col.hasDb ? static_cast<double>(col.lowHz) : 20.;
                const double colHigh = col.hasDb ? static_cast<double>(col.highHz) : defaultUpper;
                const bool directBands = std::abs(colLow - dispLow) < 0.01 && std::abs(colHigh - dispHigh) < 0.01;
                const double colLogRatio = colHigh > colLow ? std::log(colHigh / colLow) : 1.;
                for (int y=0;y<height;++y) {
                    double rawDb = -200.;
                    if (directBands) {
                        rawDb = col.hasDb
                            ? static_cast<double>(col.db[static_cast<std::size_t>(y)])
                            : (static_cast<double>(col.level[static_cast<std::size_t>(y)]) * (96. / 255.) - 96.);
                    } else if (colHigh > colLow) {
                        const double hz = dispLow * std::exp(logRatio * (static_cast<double>(y) + 0.5) / height);
                        if (hz >= colLow && hz <= colHigh) {
                            const int srcY = std::clamp(static_cast<int>(std::floor(height * std::log(hz / colLow) / colLogRatio)), 0, height - 1);
                            rawDb = col.hasDb
                                ? static_cast<double>(col.db[static_cast<std::size_t>(srcY)])
                                : (static_cast<double>(col.level[static_cast<std::size_t>(srcY)]) * (96. / 255.) - 96.);
                        }
                    }
                    const double norm = std::clamp((rawDb - floorDb) / dbSpan, 0., 1.);
                    const auto lutIdx = static_cast<std::size_t>(std::lround(norm * 255.));
                    pixels.setPixelColour(next,height-1-y,lut[lutIdx]);
                }
                next=(next+1)%width;
                used=std::min(width,used+1);
            }
            last=history.back();
        }
        const int begin=(next+width-used)%width;
        const int a=std::min(width-begin,used);
        const auto x=[&](int col){return area.getX()+juce::roundToInt(double(col)*area.getWidth()/width);};
        const auto draw=[&](int dest,int source,int length){
            if (length) g.drawImage(image,x(dest),area.getY(),x(dest+length)-x(dest),area.getHeight(),source,0,length,height);
        };
        if (display.sweep) {
            draw(0,0,used);
            g.setColour(juce::Colour(0xff9ac5bc));
            g.drawVerticalLine(x(next%width),float(area.getY()),float(area.getBottom()));
        } else {
            draw(width-used,begin,a);
            draw(width-used+a,0,used-a);
        }
        if (!(dispHigh > dispLow)) return;
        if (display.ruler) {
            g.setColour(juce::Colour(0xffd2ddd9));
            const bool defaultAxis = std::abs(dispLow - 20.) < 0.01 && std::abs(dispHigh - defaultUpper) < 0.01;
            const auto drawTick = [&](int frequency) {
                const auto py=area.getBottom()-juce::roundToInt(area.getHeight()*std::log(frequency/dispLow)/std::log(dispHigh/dispLow));
                g.drawHorizontalLine(py,float(area.getX()),float(area.getX()+5));
                const auto label = frequency<1000 ? juce::String(frequency)+" Hz" : juce::String(frequency/1000)+"k";
                g.drawText(label,area.getX()+7,py-7,54,14,juce::Justification::centredLeft);
                return py;
            };
            if (defaultAxis) {
                for (const int frequency:{100,1000,10000})
                    if (frequency < dispHigh) drawTick(frequency);
            } else {
                int lastY = area.getBottom() + 100;
                for (const int frequency:{10,20,50,100,200,500,1000,2000,5000,10000,20000,40000}) {
                    if (frequency <= dispLow || frequency >= dispHigh) continue;
                    const auto py=area.getBottom()-juce::roundToInt(area.getHeight()*std::log(frequency/dispLow)/std::log(dispHigh/dispLow));
                    if (py < area.getY() + 8 || py > area.getBottom() - 8 || lastY - py < 18) continue;
                    lastY = drawTick(frequency);
                }
            }
        }
        if (!area.contains(pointer)) return;
        const auto col=std::min(width-1,(pointer.x-area.getX())*width/area.getWidth());
        const auto position=display.sweep ? (col-begin+width)%width : col-(width-used);
        if (position<0 || position>=used) return;
        const auto band=std::clamp((area.getBottom()-1-pointer.y)*height/area.getHeight(),0,height-1);
        const auto& sample=*history[static_cast<size_t>(position)];
        const auto hz=dispLow*std::pow(dispHigh/dispLow,(band+.5)/height);
        const auto seconds=frame.sampleRate>0. ? double(sample.endSample-history.back()->endSample)/frame.sampleRate : 0.;
        const auto db=columnDbAt(sample,hz,defaultUpper);
        const auto label=juce::String(seconds,2)+" s    "+juce::String(hz,1)+" Hz    "+juce::String(db,1)+" dB";
        const auto box=area.withTrimmedTop(std::max(0,area.getHeight()-22)).withWidth(std::min(215,area.getWidth()));
        g.setColour(juce::Colour(0xe211181d));g.fillRect(box);
        g.setColour(juce::Colour(0xffe1eae7));g.drawText(label,box.reduced(4,0),juce::Justification::centredLeft);
    }
    void paint(juce::Graphics& g,juce::Rectangle<int> area,const adiview::AnalysisSnapshot& frame,
               const juce::String& name,bool reverse,double gamma,bool sweep,bool ruler,juce::Point<int> pointer) {
        SpectrogramDisplay display;
        display.palette = name;
        display.reverse = reverse;
        display.gamma = gamma;
        display.sweep = sweep;
        display.ruler = ruler;
        paint(g, area, frame, display, pointer);
    }
};
}
