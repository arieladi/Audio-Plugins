#include "Dsp/FiniteSample.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
#if defined(_M_X64) || defined(__SSE2__)
#include <xmmintrin.h>
#endif

void runFiniteSampleTests()
{
    const auto verify = [](std::uint32_t bits)
    {
        const auto input = std::bit_cast<float>(bits);
        const auto expected = std::isfinite(input) ? input : 0.0f;
        const auto actual = adil::finiteSample(input);
        if (std::bit_cast<std::uint32_t>(actual) != std::bit_cast<std::uint32_t>(expected))
            throw std::runtime_error("Finite sample must preserve every finite bit pattern and reject nonfinite values");
    };
    const auto exercise = [&]
    {
        for (std::uint32_t exponent = 0; exponent < 256; ++exponent)
            for (const auto sign : {0u, 0x80000000u})
                for (const auto mantissa : {0u, 1u, 2u, 0x3fffffu, 0x400000u, 0x400001u, 0x7ffffeu, 0x7fffffu})
                    verify(sign | (exponent << 23) | mantissa);
        std::uint32_t bits = 0x17621abeu;
        for (int sample = 0; sample < 1000000; ++sample)
        {
            bits = bits * 1664525u + 1013904223u;
            verify(bits);
        }
    };
#if defined(_M_X64) || defined(__SSE2__)
    struct RestoreMode
    {
        unsigned original = _mm_getcsr();
        ~RestoreMode() { _mm_setcsr(original); }
    } restore;
    for (const auto mode : {0u, 0x8040u})
    {
        _mm_setcsr((restore.original & ~0x8040u) | mode);
        exercise();
    }
#else
    exercise();
#endif
    std::cout << "PASS finite-sample signed zero, subnormal, infinity, NaN and randomized bit patterns\n";
}
