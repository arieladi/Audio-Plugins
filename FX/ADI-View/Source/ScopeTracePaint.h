// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopePeakOverview.h"
#include "ScopeBandColours.h"
#include <juce_graphics/juce_graphics.h>

namespace adi::view {
// Bound the error of a drawn segment to one tenth of a display pixel.
// The slope interval covers every omitted point, including the neighbours of
// an intersample peak. Vertical steps keep both ends.
class ScopeStroke {
public:
    explicit ScopeStroke(juce::Path& output) : path(output) {}
    void add(float x,float y) {
        if (!started) {
            started=true;
            path.startNewSubPath(x,y);
            anchor=previous={x,y};
            return;
        }
        if (previous.x==x && previous.y==y) return;
        if (x==previous.x) {
            commit();
            previous={x,y};
            commit();
            return;
        }
        float dx=x-anchor.x;
        const float dy=y-anchor.y;
        if (dy<low*dx || dy>high*dx) {
            commit();
            dx=x-anchor.x;
        }
        previous={x,y};
        const float slope=(y-anchor.y)/dx;
        const float margin=.1f/dx;
        low=std::max(low,slope-margin);
        high=std::min(high,slope+margin);
    }
    void finish() { if (started) commit(); }
private:
    void commit() {
        if (previous!=anchor) path.lineTo(previous);
        anchor=previous;
        low=-std::numeric_limits<float>::infinity();
        high=std::numeric_limits<float>::infinity();
    }
    juce::Path& path;
    juce::Point<float> anchor,previous;
    float low=-std::numeric_limits<float>::infinity(),high=std::numeric_limits<float>::infinity();
    bool started{};
};
inline float scopePeakY(juce::Rectangle<float> lane,float level) noexcept {
    const float radius=std::min(.75f,.5f*lane.getHeight());
    const float position=lane.getCentreY()-.49f*lane.getHeight()*std::clamp(level,-2.f,2.f);
    return std::clamp(position,lane.getY()+radius,lane.getBottom()-radius);
}
template<class Emit>
void visitOverviewMarks(juce::Rectangle<float> lane,std::span<const adiview::ScopeColumn> scope,ScopeWindow window,
                        const ScopePeakOverview& peaks,Emit emit) {
    if (peaks.size()!=scope.size() || lane.getHeight()<=0.f) return;
    if (window.detailColumns>0.) {
        window.start=window.at(0.);
        window.visible=std::max(2,window.at(1.)-window.start+1);
    }
    const int end=std::min(static_cast<int>(scope.size()),window.start+window.visible);
    if (window.start<0 || window.visible<2 || window.start>=end) return;
    const float dx=lane.getWidth()/float(window.visible-1);
    const float margin=.5f/(.49f*lane.getHeight());
    for (int i=window.start;i<end;++i) {
        const auto idx=static_cast<std::size_t>(i);
        const auto threshold=std::max(std::abs(scope[idx].minimum),std::abs(scope[idx].maximum))+margin;
        const auto& peak=peaks[idx];
        const auto mark=[&](float level,float position) {
            if (std::abs(level)<=threshold) return;
            const auto x=std::clamp(lane.getX()+dx*(float(i-window.start)+position),lane.getX(),lane.getRight());
            emit(x,level);
        };
        mark(peak.positive,peak.positivePosition);
        mark(peak.negative,peak.negativePosition);
    }
}
inline void drawScopeTrace(juce::Graphics& g,juce::Rectangle<float> lane,
                           const std::vector<adiview::ScopeColumn>& scope,juce::Colour colour,ScopeWindow window,
                           ScopeSampleTrace& scratch,const ScopeWaveLayer& audio,ScopeLine line,bool partner,bool showPeaks=false,
                           const ScopePeakOverview* overview=nullptr,const ScopeBandPaint* bands=nullptr)
{
    juce::Path waveform;
    const auto width=juce::roundToInt(lane.getWidth());
    const auto strokeTrace=[&](const juce::Path& trace) {
        const juce::PathStrokeType style(1.f);
        if (bands) {
            const auto range=scopeAudioRange(scope,window);
            if (!range.empty() && range.first<bands->end && range.end>bands->first) {
                if (range.first>=bands->first && range.end<=bands->end) {
                    bands->set(g,lane,range,colour.getFloatAlpha());g.strokePath(trace,style);return;
                }
                const double frames=scopeSampleDistance(range.end,range.first);
                const auto x=[&](std::int64_t sample) {
                    return lane.getX()+lane.getWidth()*static_cast<float>(std::clamp(scopeSampleDistance(sample,range.first)/frames,0.,1.));
                };
                const float left=x(bands->first),right=x(bands->end);
                const auto measured=juce::Rectangle<float>(left,lane.getY(),right-left,lane.getHeight()).toNearestInt();
                {
                    juce::Graphics::ScopedSaveState outside(g);g.excludeClipRegion(measured);
                    g.setColour(colour);g.strokePath(trace,style);
                }
                juce::Graphics::ScopedSaveState inside(g);
                if (g.reduceClipRegion(measured)) {bands->set(g,lane,range,colour.getFloatAlpha());g.strokePath(trace,style);}
                return;
            }
        }
        g.setColour(colour);g.strokePath(trace,style);
    };
    if (scratch.read(audio,partner,scopeAudioRange(scope,window),width,line)) {
        ScopeStroke stroke(waveform);
        scratch.points(line,width,[&](double fraction,float sample) {
            const auto x=lane.getX()+lane.getWidth()*static_cast<float>(fraction);
            const auto y=lane.getCentreY()-.49f*lane.getHeight()*std::clamp(sample,-2.f,2.f);
            stroke.add(x,y);
        });
        stroke.finish();
        juce::Graphics::ScopedSaveState saved(g);
        g.reduceClipRegion(lane.toNearestInt());
        strokeTrace(waveform);
        if (showPeaks && lane.getHeight()>1.f) {
            const float extent=.49f*lane.getHeight();
            g.setColour(juce::Colour(0xffee8274));
            juce::RectangleList<float> marks;
            scratch.visiblePeaks(audio,partner,scopeAudioRange(scope,window),width,line,.5/double(extent),[&](double fraction,float level) {
                const auto x=lane.getX()+lane.getWidth()*static_cast<float>(fraction);
                const auto y=scopePeakY(lane,level);
                marks.addWithoutMerging({x-.75f,y-.75f,1.5f,1.5f});
            });
            if (!marks.isEmpty()) g.fillRectList(marks);
        }
        return;
    }
    if (window.detailColumns>0.) {
        window.start=window.at(0.);
        window.visible=std::max(2,window.at(1.)-window.start+1);
        window.detailColumns=0.;
    }
    const int end=std::min(static_cast<int>(scope.size()),window.start+window.visible);
    const float dx=lane.getWidth()/float(window.visible-1);
    const float extent=lane.getHeight()*.49f;
    const float centre=lane.getCentreY();
    bool pendingFlat=false;
    float lastX=0.f,lastY=0.f;
    for (int i=window.start;i<end;++i) {
        const auto& sample=scope[static_cast<std::size_t>(i)];
        const float x=lane.getX()+dx*float(i-window.start);
        const float hi=centre-extent*sample.maximum,lo=centre-extent*sample.minimum;
        if (i==window.start) waveform.startNewSubPath(x,hi);
        else if (lastY==hi && lo==hi) {
            // A run of identical sample extrema is one horizontal stroke.
            pendingFlat=true;lastX=x;continue;
        } else {
            if (pendingFlat) {waveform.lineTo(lastX,lastY);pendingFlat=false;}
            waveform.lineTo(x,hi);
        }
        if (lo!=hi) waveform.lineTo(x,lo);
        lastX=x;lastY=lo;
    }
    if (pendingFlat) waveform.lineTo(lastX,lastY);
    strokeTrace(waveform);
    if (!showPeaks || !overview) return;
    juce::Graphics::ScopedSaveState saved(g);
    g.reduceClipRegion(lane.toNearestInt());
    g.setColour(juce::Colour(0xffee8274));
    juce::RectangleList<float> marks;
    visitOverviewMarks(lane,scope,window,*overview,[&](float x,float level) {
        marks.addWithoutMerging({x-.75f,scopePeakY(lane,level)-.75f,1.5f,1.5f});
    });
    if (!marks.isEmpty()) g.fillRectList(marks);
}
}
