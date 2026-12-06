// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Analysis/ViewAnalysis.h"
#include "../Analysis/upstream/adi/ui/analysis_palettes.hpp"
#include <juce_graphics/juce_graphics.h>

namespace adi::view {
class SpectrogramImage {
    static constexpr int width=240, height=static_cast<int>(adiview::SpectrogramColumn::bands);
    juce::Image image;
    std::shared_ptr<const adiview::SpectrogramColumn> last;
    std::array<juce::Colour,256> lut {};
    int next=0, used=0;
    std::size_t palette=adi::ui::palettes::count;
    bool reversed=false;
    double curve=1.;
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
public:
    void paint(juce::Graphics& g,juce::Rectangle<int> area,const adiview::AnalysisSnapshot& frame,
               const juce::String& name,bool reverse,double gamma,bool sweep,bool ruler,juce::Point<int> pointer) {
        if (area.isEmpty()) return;
        gamma = std::isfinite(gamma) ? std::clamp(gamma, 0.5, 2.0) : 1.0;
        const auto index=adi::ui::palettes::find(name.toStdString());
        if (index!=palette || reverse!=reversed || gamma!=curve) setColours(index,reverse,gamma);
        const auto& history=frame.spectrogram;
        if (history.empty()) { if (last) clear(); return; }
        if (history.back()!=last) {
            auto from=history.begin();
            if (last) {
                const auto found=std::find(history.rbegin(),history.rend(),last);
                if (found!=history.rend()) from=found.base();
                else clear();
            }
            juce::Image::BitmapData pixels(image,juce::Image::BitmapData::readWrite);
            for (;from!=history.end();++from) {
                for (int y=0;y<height;++y) pixels.setPixelColour(next,height-1-y,lut[(*from)->level[static_cast<size_t>(y)]]);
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
        if (sweep) {
            draw(0,0,used);
            g.setColour(juce::Colour(0xff9ac5bc));
            g.drawVerticalLine(x(next%width),float(area.getY()),float(area.getBottom()));
        } else {
            draw(width-used,begin,a);
            draw(width-used+a,0,used-a);
        }
        const double upper=std::min(20000.,frame.sampleRate*.5);
        if (upper<=20.) return;
        if (ruler) {
            g.setColour(juce::Colour(0xffd2ddd9));
            for (const int frequency:{100,1000,10000}) {
                if (frequency>=upper) continue;
                const auto py=area.getBottom()-juce::roundToInt(area.getHeight()*std::log(frequency/20.)/std::log(upper/20.));
                g.drawHorizontalLine(py,float(area.getX()),float(area.getX()+5));
                g.drawText(frequency<1000 ? "100 Hz" : juce::String(frequency/1000)+"k",area.getX()+7,py-7,50,14,juce::Justification::centredLeft);
            }
        }
        if (!area.contains(pointer)) return;
        const auto col=std::min(width-1,(pointer.x-area.getX())*width/area.getWidth());
        const auto position=sweep ? (col-begin+width)%width : col-(width-used);
        if (position<0 || position>=used) return;
        const auto band=std::clamp((area.getBottom()-1-pointer.y)*height/area.getHeight(),0,height-1);
        const auto& sample=*history[static_cast<size_t>(position)];
        const auto hz=20.*std::pow(upper/20.,(band+.5)/height);
        const auto seconds=double(sample.endSample-history.back()->endSample)/frame.sampleRate;
        const auto db=double(sample.level[static_cast<size_t>(band)])*(96./255.)-96.;
        const auto label=juce::String(seconds,2)+" s    "+juce::String(hz,1)+" Hz    "+juce::String(db,1)+" dB";
        const auto box=area.withTrimmedTop(std::max(0,area.getHeight()-22)).withWidth(std::min(215,area.getWidth()));
        g.setColour(juce::Colour(0xe211181d));g.fillRect(box);
        g.setColour(juce::Colour(0xffe1eae7));g.drawText(label,box.reduced(4,0),juce::Justification::centredLeft);

    }
};
}
