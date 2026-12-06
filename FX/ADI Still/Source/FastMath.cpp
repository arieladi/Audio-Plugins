#include "FastMath.h"

#include <algorithm>
#include <cmath>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#ifdef _MSC_VER
#pragma warning(push)
// The vendor SSE constants intentionally narrow to the intrinsic float lanes.
#pragma warning(disable: 4305)
#endif
#include "SseMathfun.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#define STILL_FAST_MATH_HAS_SSE2 1
#else
#define STILL_FAST_MATH_HAS_SSE2 0
#endif

namespace still::fastMath
{
namespace
{
#if STILL_FAST_MATH_HAS_SSE2
__m128 log1pSmall(__m128 value) noexcept
{
    auto polynomial = _mm_set1_ps(1.0f / 9.0f);
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(-1.0f / 8.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 7.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(-1.0f / 6.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 5.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(-1.0f / 4.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 3.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(-0.5f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f));
    return _mm_mul_ps(value, polynomial);
}

__m128 expm1Small(__m128 value) noexcept
{
    auto polynomial = _mm_set1_ps(1.0f / 3628800.0f);
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 362880.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 40320.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 5040.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 720.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 120.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 24.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f / 6.0f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(0.5f));
    polynomial = _mm_add_ps(_mm_mul_ps(polynomial, value), _mm_set1_ps(1.0f));
    return _mm_mul_ps(value, polynomial);
}
#endif

template <bool exponential>
void stableFunction(float* values, int count) noexcept
{
    if (values == nullptr || count <= 0)
        return;
    int index = 0;
#if STILL_FAST_MATH_HAS_SSE2
    const auto zero = _mm_setzero_ps();
    const auto one = _mm_set1_ps(1.0f);
    const auto minimum = _mm_set1_ps(exponential ? -80.0f : 0.0f);
    const auto maximum = _mm_set1_ps(exponential ? 80.0f : 1.0e30f);
    const auto signClear = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const auto zeroBits = _mm_setzero_si128();
    const auto maximumSubnormalBits = _mm_set1_epi32(0x007fffff);
    for (; index <= count - 4; index += 4)
    {
        const auto value = _mm_loadu_ps(values + index);
        const auto magnitudeBits = _mm_castps_si128(_mm_and_ps(value, signClear));
        const auto zeroOrNormal = _mm_or_si128(_mm_cmpeq_epi32(magnitudeBits, zeroBits),
                                               _mm_cmpgt_epi32(magnitudeBits, maximumSubnormalBits));
        const auto eligible = _mm_and_ps(_mm_and_ps(_mm_cmpge_ps(value, minimum), _mm_cmple_ps(value, maximum)),
                                          _mm_castsi128_ps(zeroOrNormal));
        if (_mm_movemask_ps(eligible) != 15)
        {
            for (int lane = 0; lane < 4; ++lane)
                values[index + lane] = exponential ? std::expm1(values[index + lane]) : std::log1p(values[index + lane]);
            continue;
        }
        const auto smallMask = exponential
            ? _mm_cmple_ps(_mm_and_ps(value, signClear), _mm_set1_ps(0.5f))
            : _mm_cmple_ps(value, _mm_set1_ps(0.125f));
        const auto smallInput = _mm_and_ps(value, smallMask);
        const auto smallValue = exponential ? expm1Small(smallInput) : log1pSmall(smallInput);
        if (_mm_movemask_ps(smallMask) == 15)
        {
            _mm_storeu_ps(values + index, smallValue);
            continue;
        }
        __m128 largeValue;
        if (exponential)
            largeValue = _mm_sub_ps(sse_mathfun_exp_ps(value), one);
        else
        {
            const auto sum = _mm_add_ps(one, value);
            const auto difference = _mm_sub_ps(sum, one);
            const auto denominator = _mm_add_ps(difference, _mm_and_ps(_mm_cmpeq_ps(difference, zero), one));
            largeValue = _mm_div_ps(_mm_mul_ps(sse_mathfun_log_ps(sum), value), denominator);
        }
        _mm_storeu_ps(values + index, _mm_or_ps(_mm_and_ps(smallMask, smallValue), _mm_andnot_ps(smallMask, largeValue)));
    }
#endif
    for (; index < count; ++index)
        values[index] = exponential ? std::expm1(values[index]) : std::log1p(values[index]);
}
}

void complexExp(std::complex<float>* values, int count) noexcept
{
    if (values == nullptr || count <= 0)
        return;
    int index = 0;
#if STILL_FAST_MATH_HAS_SSE2
    const auto minimumReal = _mm_set1_ps(-28.0f);
    const auto maximumReal = _mm_set1_ps(2.2f);
    const auto maximumPhase = _mm_set1_ps(8192.0f);
    const auto signClear = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    for (; index <= count - 4; index += 4)
    {
        const auto first = _mm_loadu_ps(reinterpret_cast<const float*>(values + index));
        const auto second = _mm_loadu_ps(reinterpret_cast<const float*>(values + index + 2));
        const auto real = _mm_shuffle_ps(first, second, _MM_SHUFFLE(2, 0, 2, 0));
        const auto phase = _mm_shuffle_ps(first, second, _MM_SHUFFLE(3, 1, 3, 1));
        const auto eligible = _mm_and_ps(_mm_and_ps(_mm_cmpge_ps(real, minimumReal),
                                                   _mm_cmple_ps(real, maximumReal)),
                                          _mm_cmple_ps(_mm_and_ps(phase, signClear), maximumPhase));
        if (_mm_movemask_ps(eligible) != 15)
        {
            for (int lane = 0; lane < 4; ++lane)
                values[index + lane] = std::exp(values[index + lane]);
            continue;
        }
        const auto magnitude = sse_mathfun_exp_ps(real);
        __m128 sine;
        __m128 cosine;
        sse_mathfun_sincos_ps(phase, &sine, &cosine);
        const auto realOutput = _mm_mul_ps(magnitude, cosine);
        const auto imaginaryOutput = _mm_mul_ps(magnitude, sine);
        _mm_storeu_ps(reinterpret_cast<float*>(values + index), _mm_unpacklo_ps(realOutput, imaginaryOutput));
        _mm_storeu_ps(reinterpret_cast<float*>(values + index + 2), _mm_unpackhi_ps(realOutput, imaginaryOutput));
    }
#endif
    for (; index < count; ++index)
        values[index] = std::exp(values[index]);
}

void log1p(float* values, int count) noexcept
{
    stableFunction<false>(values, count);
}

void expm1(float* values, int count) noexcept
{
    stableFunction<true>(values, count);
}

void positivePow(float* values, const float* exponents, int count) noexcept
{
    if (values == nullptr || exponents == nullptr || count <= 0)
        return;
    int index = 0;
#if STILL_FAST_MATH_HAS_SSE2
    const auto minimumBaseExclusive = _mm_set1_epi32(0x337fffff);
    const auto maximumBaseExclusive = _mm_set1_epi32(0x4b800001);
    const auto minimumExponentExclusive = _mm_set1_epi32(0x3effffff);
    const auto maximumExponentExclusive = _mm_set1_epi32(0x3f4cccce);
    const auto magnitudeMask = _mm_set1_epi32(0x7fffffff);
    const auto zeroBits = _mm_setzero_si128();
    const auto one = _mm_set1_ps(1.0f);
    for (; index <= count - 4; index += 4)
    {
        const auto value = _mm_loadu_ps(values + index);
        const auto exponent = _mm_loadu_ps(exponents + index);
        const auto valueBits = _mm_castps_si128(value);
        const auto exponentBits = _mm_castps_si128(exponent);
        const auto zeroMask = _mm_cmpeq_epi32(_mm_and_si128(valueBits, magnitudeMask), zeroBits);
        const auto eligibleBase = _mm_or_si128(zeroMask,
            _mm_and_si128(_mm_cmpgt_epi32(valueBits, minimumBaseExclusive),
                          _mm_cmpgt_epi32(maximumBaseExclusive, valueBits)));
        const auto eligibleExponent = _mm_and_si128(_mm_cmpgt_epi32(exponentBits, minimumExponentExclusive),
                                                     _mm_cmpgt_epi32(maximumExponentExclusive, exponentBits));
        if (_mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(eligibleBase, eligibleExponent))) != 15)
        {
            for (int lane = 0; lane < 4; ++lane)
                values[index + lane] = std::pow(values[index + lane], exponents[index + lane]);
            continue;
        }
        const auto zeroLanes = _mm_castsi128_ps(zeroMask);
        if (_mm_movemask_ps(zeroLanes) == 15)
        {
            _mm_storeu_ps(values + index, _mm_setzero_ps());
            continue;
        }
        const auto safeValue = _mm_or_ps(_mm_andnot_ps(zeroLanes, value), _mm_and_ps(zeroLanes, one));
        const auto logarithm = sse_mathfun_log_ps(safeValue);
        const auto result = sse_mathfun_exp_ps(_mm_mul_ps(exponent, logarithm));
        _mm_storeu_ps(values + index, _mm_andnot_ps(zeroLanes, result));
    }
#endif
    for (; index < count; ++index)
        values[index] = std::pow(values[index], exponents[index]);
}

void phaseLogMask(const float* input, std::complex<float>* output, int count,
                  float effectiveMix, float responseTrim) noexcept
{
    if (input == nullptr || output == nullptr || count <= 0)
        return;
    const auto gainScale = effectiveMix * responseTrim;
    const auto dryGain = 1.0f - effectiveMix;
    const auto scalar = [&](int index)
    {
        const auto mixedGain = gainScale * std::exp(input[index]) + dryGain;
        output[index] = { std::log(std::max(1.0e-12f, mixedGain)), 0.0f };
    };
    int index = 0;
#if STILL_FAST_MATH_HAS_SSE2
    if (std::isfinite(gainScale) && std::isfinite(dryGain) && std::isfinite(responseTrim))
    {
        const auto minimum = _mm_set1_ps(-28.0f);
        const auto maximum = _mm_set1_ps(2.2f);
        const auto scale = _mm_set1_ps(gainScale);
        const auto dry = _mm_set1_ps(dryGain);
        const auto floor = _mm_set1_ps(1.0e-12f);
        const auto zero = _mm_setzero_ps();
        const auto signClear = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
        const auto largest = _mm_set1_ps(3.40282346638528859812e38f);
        for (; index <= count - 4; index += 4)
        {
            const auto value = _mm_loadu_ps(input + index);
            const auto eligible = _mm_and_ps(_mm_cmpge_ps(value, minimum), _mm_cmple_ps(value, maximum));
            if (_mm_movemask_ps(eligible) != 15)
            {
                for (int lane = 0; lane < 4; ++lane)
                    scalar(index + lane);
                continue;
            }
            const auto mixed = _mm_add_ps(_mm_mul_ps(scale, sse_mathfun_exp_ps(value)), dry);
            if (_mm_movemask_ps(_mm_cmple_ps(_mm_and_ps(mixed, signClear), largest)) != 15)
            {
                for (int lane = 0; lane < 4; ++lane)
                    scalar(index + lane);
                continue;
            }
            const auto logarithm = sse_mathfun_log_ps(_mm_max_ps(mixed, floor));
            _mm_storeu_ps(reinterpret_cast<float*>(output + index), _mm_unpacklo_ps(logarithm, zero));
            _mm_storeu_ps(reinterpret_cast<float*>(output + index + 2), _mm_unpackhi_ps(logarithm, zero));
        }
    }
#endif
    for (; index < count; ++index)
        scalar(index);
}
}
