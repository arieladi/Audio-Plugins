#pragma once
#include "../Analysis/ScopeChannel.h"
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace adi::view {
#if defined(_M_X64) || defined(__SSE2__)
inline __m128 loadScopeSamples(const float* data) noexcept
{
    const auto samples=_mm_loadu_ps(data);
    const auto exponent=_mm_set1_epi32(0x7f800000);
    const auto nonfinite=_mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(samples),exponent),exponent);
    return _mm_andnot_ps(_mm_castsi128_ps(nonfinite),samples);
}
#endif

// Two inputs need only one rounding to float. Longer sums retain a double
// accumulator, in source order, to keep low-level differences visible.
template<bool Sum,bool Difference>
void scopePair(std::span<const float> primary,std::span<const float> peer,
               float* sum,float* difference) noexcept
{
    const auto count=peer.size();
    std::size_t i=0;
#if defined(_M_X64) || defined(__SSE2__)
    for (;i+4<=count;i+=4) {
        const auto a=loadScopeSamples(primary.data()+i), b=loadScopeSamples(peer.data()+i);
        if constexpr (Sum) _mm_storeu_ps(sum+i,_mm_add_ps(a,b));
        if constexpr (Difference) _mm_storeu_ps(difference+i,_mm_sub_ps(a,b));
    }
#endif
    for (;i<count;++i) {
        const auto a=adiview::finiteScopeValue(primary[i]), b=adiview::finiteScopeValue(peer[i]);
        if constexpr (Sum) sum[i]=static_cast<float>(a+b);
        if constexpr (Difference) difference[i]=static_cast<float>(a-b);
    }
}

inline void accumulateScope(std::span<const float> source,double* totals) noexcept
{
    std::size_t i=0;
#if defined(_M_X64) || defined(__SSE2__)
    for (;i+4<=source.size();i+=4) {
        const auto samples=loadScopeSamples(source.data()+i);
        _mm_storeu_pd(totals+i,_mm_add_pd(_mm_loadu_pd(totals+i),_mm_cvtps_pd(samples)));
        _mm_storeu_pd(totals+i+2,_mm_add_pd(_mm_loadu_pd(totals+i+2),_mm_cvtps_pd(_mm_movehl_ps(samples,samples))));
    }
#endif
    for (;i<source.size();++i) totals[i]+=adiview::finiteScopeValue(source[i]);
}
}
