// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

namespace adiview {
enum class PitchAlignment { off, rising, waveform };

// Align a complete cycle to the preceding waveform. The shape can have
// several rising crossings, so the most recent crossing alone is ambiguous.
class ScopeShapeAnchor {
public:
    void reset() noexcept { anchored=false; }

    template<class SampleAtAge>
    double locate(double edgeAge,double period,SampleAtAge&& at) noexcept {
        std::array<float,points> current;
        for (std::size_t i=0;i<points;++i)
            current[i]=at(edgeAge+period*(1.-static_cast<double>(i)/points));
        const auto mean=static_cast<float>(std::accumulate(current.begin(),current.end(),0.)/points);
        double energy=0.;
        for (auto& value:current) {
            value-=mean;
            energy+=static_cast<double>(value)*value;
        }
        if (!(energy>1.e-20)) return 0.;
        const float inverse=static_cast<float>(1./std::sqrt(energy));
        for (auto& value:current) value*=inverse;
        if (!anchored) {
            reference=current;
            anchored=true;
            return 0.;
        }

        // Linear spans permit vectorisation of the small circular correlation.
        std::array<float,2*points> repeated;
        std::copy(current.begin(),current.end(),repeated.begin());
        std::copy(current.begin(),current.end(),repeated.begin()+points);
        std::array<float,points> scores;
        for (std::size_t offset=0;offset<points;++offset) {
            float dot=0.f;
            for (std::size_t sample=0;sample<points;++sample)
                dot+=reference[sample]*repeated[offset+sample];
            scores[offset]=dot;
        }
        const auto best=static_cast<std::size_t>(std::max_element(scores.begin(),scores.end())-scores.begin());
        if (scores[best]<.45f) {
            reference=current;
            return 0.;
        }
        const float left=scores[(best+points-1)%points];
        const float right=scores[(best+1)%points];
        const float curvature=left+right-2.f*scores[best];
        const float delta=curvature<0.f ? std::clamp(.5f*(left-right)/curvature,-.5f,.5f) : 0.f;
        // Follow gradual timbre changes without accumulating the nearest-bin
        // rounding error in the phase of the stored template.
        for (std::size_t i=0;i<points;++i) {
            const auto k=(best+i)%points;
            const auto neighbour=(k+(delta<0.f?points-1:1))%points;
            const float aligned=std::lerp(current[k],current[neighbour],std::abs(delta));
            reference[i]=std::lerp(reference[i],aligned,.125f);
        }
        return (static_cast<double>(best)+delta)/points;
    }
private:
    static constexpr std::size_t points=64;
    std::array<float,points> reference{};
    bool anchored{};
};
}
