#pragma once
#include <adi/dsp/stereo_envelope_meter.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace adi::view
{
// With the monitor closed, only the filter state at the next block boundary
// matters. Advance a complete block as one linear map. Each input contributes
// independently to every final delay, so the inner loop can use packed doubles.
class MeterFilterWarmup
{
    using Filter = adi::dsp::StereoMeterWeighting;
    using Values = std::array<double,8>;
    static constexpr int blockSize=32;
public:
    void prepare(const Filter& filter,int sections) noexcept
    {
        dimensions=2*sections;
        for (int i=0; i<dimensions; ++i)
        {
            Filter::History initial{};
            (i%2==0 ? initial[i/2].first : initial[i/2].second)=1.;
            for (int n=0;n<blockSize;++n) (void)filter.process(0.,initial);
            read(initial,previous[i]);
        }
        Filter::History impulse{};
        (void)filter.process(1.,impulse);
        for(int n=blockSize-1;n>=0;--n)
        {
            read(impulse,samples[n]);
            (void)filter.process(0.,impulse);
        }
    }
    void advance(const Filter& filter,Filter::History& state,const float* input,int count) const noexcept
    {
        if (dimensions==8) advanceSections<8>(filter,state,input,count);
        else advanceSections<4>(filter,state,input,count);
    }
private:
    template<int length>
    void advanceSections(const Filter& filter,Filter::History& state,const float* input,int count) const noexcept
    {
        int n=0;
        for (;n+blockSize<=count;n+=blockSize)
        {
            Values prior{},next{};
            read(state,prior);
            for(int k=0;k<length;++k)
                for(int j=0;j<length;++j) next[j]+=previous[k][j]*prior[k];
            for(int k=0;k<blockSize;++k)
            {
                const double sample=std::isfinite(input[n+k]) ? double(input[n+k]) : 0.;
                for(int j=0;j<length;++j) next[j]+=samples[k][j]*sample;
            }
            for(int k=0;k<length;k+=2) state[k/2]={next[k],next[k+1]};
        }
        for(;n<count;++n) (void)filter.process(std::isfinite(input[n]) ? double(input[n]) : 0.,state);
    }
    void read(const Filter::History& state,Values& values) const noexcept
    {
        for(int i=0;i<dimensions;i+=2)
        {
            values[i]=state[i/2].first;
            values[i+1]=state[i/2].second;
        }
    }
    int dimensions{};
    std::array<Values,8> previous{};
    std::array<Values,blockSize> samples{};
};
}
