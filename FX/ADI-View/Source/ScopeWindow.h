#pragma once
#include <algorithm>
#include <cmath>

namespace adi::view
{
// A frozen column represents a measured min/max range, not an interpolated sample.
struct ScopeWindow
{
    static constexpr int columns=512;
    int start=0,visible=columns;
    double detailFirst{},detailColumns{};
    double panOrigin() const { return detailColumns>0. ? detailFirst : double(start); }
    int at(double fraction) const
    {
        if (detailColumns>0.)
            return std::clamp(static_cast<int>(std::floor(detailFirst+detailColumns*std::clamp(fraction,0.,1.))),0,columns-1);
        return start+static_cast<int>(std::lround((visible-1)*std::clamp(fraction,0.,1.)));
    }
    void zoom(bool in,double fraction,double minimumColumns=8.)
    {
        if (detailColumns>0. || (in && visible==8 && minimumColumns<8.)) {
            const double cursor=std::clamp(fraction,0.,1.);
            const double previous=detailColumns>0. ? detailColumns : double(visible);
            const double anchor=panOrigin()+cursor*previous;
            const double next=std::clamp(previous*(in ? .5 : 2.),std::clamp(minimumColumns,.000001,8.),8.);
            detailFirst=std::clamp(anchor-cursor*next,0.,double(columns)-next);
            if (next<8.) { detailColumns=next; return; }
            start=std::clamp(static_cast<int>(std::lround(detailFirst)),0,columns-8);
            detailColumns=0.;visible=8;return;
        }
        const int anchor=at(fraction);
        visible=std::clamp(in ? visible/2 : visible*2,8,columns);
        start=std::clamp(anchor-static_cast<int>(std::lround((visible-1)*std::clamp(fraction,0.,1.))),0,columns-visible);
    }
    void pan(double origin,double widthFraction)
    {
        if (detailColumns>0.) {
            detailFirst=std::clamp(origin-widthFraction*detailColumns,0.,double(columns)-detailColumns);
            return;
        }
        start=std::clamp(static_cast<int>(origin)-static_cast<int>(std::lround(std::clamp(widthFraction,-64.,64.)*(visible-1))),0,columns-visible);
    }
};
}
