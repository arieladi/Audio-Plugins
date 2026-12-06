#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <emmintrin.h>
#define STILL_FFT_HAS_SSE2 1
#else
#define STILL_FFT_HAS_SSE2 0
#endif

namespace still
{
class FftPlan
{
public:
    static constexpr int maximumOrder = 18;
    static constexpr int maximumSize = 1 << maximumOrder;
    static constexpr bool hasSse2 = STILL_FFT_HAS_SSE2 != 0;

    static const FftPlan& shared() noexcept
    {
        static const FftPlan plan;
        return plan;
    }

    FftPlan(const FftPlan&) = delete;
    FftPlan& operator=(const FftPlan&) = delete;

    void perform(std::complex<float>* buffer, int size, bool inverse) const noexcept
    {
#if STILL_FFT_HAS_SSE2
        if (!valid(buffer, size))
            return;
        reorder(buffer, size);
        const auto conjugateMask = _mm_castsi128_ps(_mm_set_epi32(inverse ? static_cast<int>(0x80000000u) : 0,
                                                               0,
                                                               inverse ? static_cast<int>(0x80000000u) : 0,
                                                               0));
        const auto subtractRealMask = _mm_castsi128_ps(_mm_set_epi32(0, static_cast<int>(0x80000000u),
                                                                  0, static_cast<int>(0x80000000u)));
        for (int length = 2; length <= size; length *= 2)
        {
            const auto halfLength = length / 2;
            const auto* factors = stageFactors.data() + halfLength - 1;
            for (int start = 0; start < size; start += length)
            {
                if (halfLength == 1)
                {
                    butterfly(buffer + start, buffer + start + halfLength,
                              inverse ? std::conj(factors[0]) : factors[0]);
                    continue;
                }
                for (int offset = 0; offset < halfLength; offset += 2)
                {
                    auto* evenAddress = reinterpret_cast<float*>(buffer + start + offset);
                    auto* oddAddress = reinterpret_cast<float*>(buffer + start + offset + halfLength);
                    const auto factor = _mm_xor_ps(_mm_loadu_ps(reinterpret_cast<const float*>(factors + offset)),
                                                   conjugateMask);
                    const auto even = _mm_loadu_ps(evenAddress);
                    const auto odd = _mm_loadu_ps(oddAddress);
                    const auto realProduct = _mm_mul_ps(_mm_shuffle_ps(odd, odd, _MM_SHUFFLE(2, 2, 0, 0)), factor);
                    const auto imaginaryProduct = _mm_mul_ps(_mm_shuffle_ps(odd, odd, _MM_SHUFFLE(3, 3, 1, 1)),
                        _mm_shuffle_ps(factor, factor, _MM_SHUFFLE(2, 3, 0, 1)));
                    const auto product = _mm_add_ps(realProduct, _mm_xor_ps(imaginaryProduct, subtractRealMask));
                    _mm_storeu_ps(evenAddress, _mm_add_ps(even, product));
                    _mm_storeu_ps(oddAddress, _mm_sub_ps(even, product));
                }
            }
        }
        if (inverse)
        {
            const auto scale = _mm_set1_ps(1.0f / static_cast<float>(size));
            int index = 0;
            for (; index + 1 < size; index += 2)
            {
                auto* address = reinterpret_cast<float*>(buffer + index);
                _mm_storeu_ps(address, _mm_mul_ps(_mm_loadu_ps(address), scale));
            }
            if (index < size)
                buffer[index] *= 1.0f / static_cast<float>(size);
        }
#else
        performScalar(buffer, size, inverse);
#endif
    }

    void performScalar(std::complex<float>* buffer, int size, bool inverse) const noexcept
    {
        if (!valid(buffer, size))
            return;
        reorder(buffer, size);
        for (int length = 2; length <= size; length *= 2)
        {
            const auto halfLength = length / 2;
            const auto* factors = stageFactors.data() + halfLength - 1;
            for (int start = 0; start < size; start += length)
                for (int offset = 0; offset < halfLength; ++offset)
                    butterfly(buffer + start + offset, buffer + start + offset + halfLength,
                              inverse ? std::conj(factors[offset]) : factors[offset]);
        }
        if (inverse)
            for (int index = 0; index < size; ++index)
                buffer[index] *= 1.0f / static_cast<float>(size);
    }

private:
    FftPlan() noexcept
    {
        for (int index = 0; index < maximumSize; ++index)
        {
            auto value = index;
            auto reversed = 0;
            for (int bit = 0; bit < maximumOrder; ++bit)
            {
                reversed = (reversed << 1) | (value & 1);
                value >>= 1;
            }
            reversedIndices[static_cast<std::size_t>(index)] = reversed;
        }
        constexpr float pi = 3.14159265358979323846f;
        auto* originalTwiddles = stageFactors.data() + maximumSize / 2 - 1;
        for (int index = 0; index < maximumSize / 2; ++index)
        {
            const auto angle = -2.0f * pi * static_cast<float>(index) / maximumSize;
            originalTwiddles[index] = { std::cos(angle), std::sin(angle) };
        }
        for (int length = 2; length < maximumSize; length *= 2)
        {
            const auto halfLength = length / 2;
            const auto stride = maximumSize / length;
            for (int offset = 0; offset < halfLength; ++offset)
                stageFactors[static_cast<std::size_t>(halfLength - 1 + offset)] = originalTwiddles[offset * stride];
        }
    }

    static bool valid(const std::complex<float>* buffer, int size) noexcept
    {
        return buffer != nullptr && size > 0 && size <= maximumSize && (size & (size - 1)) == 0;
    }

    void reorder(std::complex<float>* buffer, int size) const noexcept
    {
        const auto indexStride = maximumSize / size;
        for (int index = 0; index < size; ++index)
        {
            const auto reversed = reversedIndices[static_cast<std::size_t>(index * indexStride)];
            if (index < reversed)
                std::swap(buffer[index], buffer[reversed]);
        }
    }

    static void butterfly(std::complex<float>* evenAddress, std::complex<float>* oddAddress,
                          std::complex<float> factor) noexcept
    {
        const auto even = *evenAddress;
        const auto odd = *oddAddress * factor;
        *evenAddress = even + odd;
        *oddAddress = even - odd;
    }

    std::array<int, maximumSize> reversedIndices {};
    std::array<std::complex<float>, maximumSize - 1> stageFactors {};
};
}

#undef STILL_FFT_HAS_SSE2
