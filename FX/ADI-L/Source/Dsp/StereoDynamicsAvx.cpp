#include "EnvelopePrimitives.h"
#include "TruePeakDetector.h"

#if defined(ADIL_STEREO_AVX_OBJECT) && !defined(ADI_DSP_FORCE_SCALAR) && !defined(ADI_DISABLE_MULTIRATE_AVX)
namespace adil
{
namespace
{
inline __m256 complexProduct(__m256 input, __m256 kernel) noexcept
{
    const auto diagonal = _mm256_mul_ps(_mm256_moveldup_ps(input), kernel);
    const auto offDiagonal = _mm256_mul_ps(_mm256_movehdup_ps(input), _mm256_permute_ps(kernel, 0xb1));
    return _mm256_addsub_ps(diagonal, offDiagonal);
}
}

void multirate_detail::accumulateLongSpectrumAvx(const PackedSpectrum128* history, std::size_t capacity,
    std::size_t newest, const PackedSpectrum128* kernels, const unsigned char* endpointsOnly,
    std::size_t count, PackedSpectrum128& output) noexcept
{
    float dc = 0.0f;
    float nyquist = 0.0f;
    struct Product
    {
        const float* input;
        const float* kernel;
    };
    Product pending[4]{};
    std::size_t used = 0;
    auto source = newest;
    auto* sums = reinterpret_cast<float*>(output.data());
    for (std::size_t partition = 0; partition < count; ++partition)
    {
        const auto& input = history[source];
        const auto& kernel = kernels[partition];
        const auto product = input[0].imag() * kernel[0].imag();
        dc = (dc + (input[0].real() * kernel[0].real() - product)) + product;
        nyquist += product;
        if (!endpointsOnly[source])
        {
            pending[used++] = {reinterpret_cast<const float*>(input.data()),
                               reinterpret_cast<const float*>(kernel.data())};
            if (used == 4)
            {
                for (std::size_t index = 0; index < 2 * output.size(); index += 8)
                {
                    auto sum = _mm256_loadu_ps(sums + index);
                    for (const auto& pair : pending)
                        sum = _mm256_add_ps(sum, complexProduct(_mm256_loadu_ps(pair.input + index),
                                                               _mm256_loadu_ps(pair.kernel + index)));
                    _mm256_storeu_ps(sums + index, sum);
                }
                used = 0;
            }
        }
        source = source == 0 ? capacity - 1 : source - 1;
    }
    for (std::size_t partition = 0; partition < used; ++partition)
        for (std::size_t index = 0; index < 2 * output.size(); index += 8)
        {
            const auto value = complexProduct(_mm256_loadu_ps(pending[partition].input + index),
                                              _mm256_loadu_ps(pending[partition].kernel + index));
            _mm256_storeu_ps(sums + index, _mm256_add_ps(_mm256_loadu_ps(sums + index), value));
        }
    output[0] = {dc, nyquist};
}

void multirate_detail::shortFirAvx(const float* recent, float* output, std::size_t frames,
                                   const float* coefficients, std::size_t taps) noexcept
{
    // Compute independent outputs in parallel. Each lane accumulates every tap
    // in order and rounds once, identically to the baseline double accumulator.
    for (std::size_t index = 0; index < frames; index += 16)
    {
        auto a = _mm256_setzero_pd();
        auto b = _mm256_setzero_pd();
        auto c = _mm256_setzero_pd();
        auto d = _mm256_setzero_pd();
        for (std::size_t tap = 0; tap < taps; ++tap)
        {
            const auto coefficient = _mm256_set1_pd(static_cast<double>(coefficients[tap]));
            const auto* input = recent + index - tap;
            a = _mm256_add_pd(a, _mm256_mul_pd(coefficient, _mm256_cvtps_pd(_mm_loadu_ps(input))));
            b = _mm256_add_pd(b, _mm256_mul_pd(coefficient, _mm256_cvtps_pd(_mm_loadu_ps(input + 4))));
            c = _mm256_add_pd(c, _mm256_mul_pd(coefficient, _mm256_cvtps_pd(_mm_loadu_ps(input + 8))));
            d = _mm256_add_pd(d, _mm256_mul_pd(coefficient, _mm256_cvtps_pd(_mm_loadu_ps(input + 12))));
        }
        _mm_storeu_ps(output + index, _mm256_cvtpd_ps(a));
        _mm_storeu_ps(output + index + 4, _mm256_cvtpd_ps(b));
        _mm_storeu_ps(output + index + 8, _mm256_cvtpd_ps(c));
        _mm_storeu_ps(output + index + 12, _mm256_cvtpd_ps(d));
    }
}

namespace
{
// All masks here originate from packed comparisons and are all-zero/all-one
// per lane. AVX blend preserves the exact selected bits with fewer operations.
// The baseline entry and all shared helpers remain baseline-ISA functions.

static __m128 selectPairAvx(__m128 mask, __m128 first, __m128 second) noexcept
{
    return _mm_blendv_ps(second, first, mask);
}

static __m128d tangentExpPairAvx(__m128 input, const double* table) noexcept
{
    const auto bounded = _mm_min_ps(_mm_max_ps(input, _mm_set1_ps(-88.0f)), _mm_set1_ps(88.0f));
    constexpr auto step = std::numbers::ln2_v<double> / 2048.0;
    const auto indices = _mm_cvttps_epi32(_mm_mul_ps(bounded, _mm_set1_ps(static_cast<float>(1.0 / step))));
    if ((_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(indices, _mm_setzero_si128()))) & 3) == 3)
        return _mm_add_pd(_mm_set1_pd(1.0), _mm_cvtps_pd(bounded));
    const auto remainders = _mm_and_si128(indices, _mm_set1_epi32(2047));
    const auto leftRemainder = _mm_cvtsi128_si32(remainders);
    const auto rightRemainder = _mm_cvtsi128_si32(_mm_srli_si128(remainders, 4));
    const auto exponents = _mm_add_epi32(_mm_srai_epi32(indices, 11), _mm_set1_epi32(1023));
    const auto powers = _mm_castsi128_pd(_mm_slli_epi64(_mm_unpacklo_epi32(exponents, _mm_setzero_si128()), 52));
    const auto mantissas = _mm_set_pd(table[rightRemainder], table[leftRemainder]);
    const auto residual = _mm_sub_pd(_mm_add_pd(_mm_set1_pd(1.0), _mm_cvtps_pd(bounded)),
                                     _mm_mul_pd(_mm_cvtepi32_pd(indices), _mm_set1_pd(step)));
    return _mm_mul_pd(residual, _mm_mul_pd(mantissas, powers));
}

#if !defined(ADIL_DISABLE_TP_STEREO)
static float maximumFour(__m128 value) noexcept
{
    value = _mm_max_ps(value, _mm_movehl_ps(value, value));
    value = _mm_max_ps(value, _mm_shuffle_ps(value, value, _MM_SHUFFLE(1, 1, 1, 1)));
    return _mm_cvtss_f32(value);
}

static float maximumEightAbsolute(const float* input) noexcept
{
    const auto mask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7fffffff));
    // Original reduction starts at +0 and ignores NaNs. All remaining
    // absolute values are nonnegative, so max regrouping is exact.
    const auto values = _mm256_max_ps(_mm256_and_ps(_mm256_loadu_ps(input), mask), _mm256_setzero_ps());
    return maximumFour(_mm_max_ps(_mm256_castps256_ps128(values), _mm256_extractf128_ps(values, 1)));
}
template<int Factor>
static float maximumAbsolute(const float* input) noexcept
{
    if constexpr (Factor == 8) return maximumEightAbsolute(input);
    else
    {
        const auto values = Factor == 4 ? _mm_loadu_ps(input)
            : _mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)));
        const auto absolute = _mm_and_ps(values, _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)));
        return maximumFour(_mm_max_ps(absolute, _mm_setzero_ps()));
    }
}
#endif
}

struct AdaptiveEnvelope::PairedCacheAvx : PairedCache
{
    using PairedCache::PairedCache;

    __m128 process(__m128 samples, __m128 rising, const double* table) noexcept
    {
        const auto selectedKey = selectPairAvx(rising, keys[1], keys[0]);
        const auto equal = _mm_cmpeq_epi32(_mm_castps_si128(selectedKey), _mm_castps_si128(samples));
        const auto changed = _mm_castsi128_ps(_mm_xor_si128(equal, _mm_set1_epi32(-1)));
        if ((_mm_movemask_ps(changed) & 3) != 0)
        {
            const auto exponential = _mm_cvtpd_ps(tangentExpPairAvx(_mm_div_ps(_mm_set1_ps(-2.3025851f), samples), table));
            const auto coefficient = _mm_sub_ps(_mm_set1_ps(1.0f), exponential);
            const auto attackChange = _mm_and_ps(changed, rising);
            const auto releaseChange = _mm_andnot_ps(rising, changed);
            keys[1] = selectPairAvx(attackChange, samples, keys[1]);
            keys[0] = selectPairAvx(releaseChange, samples, keys[0]);
            values[1] = selectPairAvx(attackChange, coefficient, values[1]);
            values[0] = selectPairAvx(releaseChange, coefficient, values[0]);
        }
        return selectPairAvx(rising, values[1], values[0]);
    }

};

void AdaptiveEnvelope::processCachedPairAvx(AdaptiveEnvelope& left, AdaptiveEnvelope& right, std::size_t frames,
                              StereoBlockView input, StereoBlockView attack, StereoBlockView release,
                              StereoBlockView attackShape, StereoBlockView releaseShape,
                              StereoBlockView attackSmooth, StereoBlockView releaseSmooth, float* output) noexcept
{
    auto state = _mm_set_pd(right.value, left.value);
    const auto sampleRate = _mm_setr_ps(static_cast<float>(left.rate), static_cast<float>(right.rate), 0.0f, 0.0f);
    const auto absoluteMask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const auto exponentialTable = tangentTable().data();
    PairedCacheAvx cache(left, right);
    for (std::size_t sample = 0; sample < frames; ++sample)
    {
        const auto difference = _mm_sub_ps(loadStereo(input, sample), _mm_cvtpd_ps(state));
        const auto rising = _mm_cmpgt_ps(difference, _mm_setzero_ps());
        const auto duration = selectPairAvx(rising, loadStereo(attack, sample), loadStereo(release, sample));
        const auto shape = selectPairAvx(rising, loadStereo(attackShape, sample), loadStereo(releaseShape, sample));
        const auto smoothing = selectPairAvx(rising, loadStereo(attackSmooth, sample), loadStereo(releaseSmooth, sample));
        const auto magnitude = _mm_and_ps(difference, absoluteMask);
        const auto proportional = _mm_mul_ps(_mm_mul_ps(magnitude, duration), _mm_set1_ps(0.1f));
        const auto shaped = _mm_add_ps(_mm_mul_ps(shape, _mm_sub_ps(duration, proportional)), proportional);
        auto smoothed = shaped;
        const auto zeroSmoothing = _mm_cmpeq_ps(smoothing, _mm_setzero_ps());
        if ((_mm_movemask_ps(zeroSmoothing) & 3) != 3)
        {
            const auto exponential = _mm_cvtpd_ps(tangentExpPairAvx(_mm_sub_ps(_mm_setzero_ps(), magnitude), exponentialTable));
            smoothed = selectPairAvx(zeroSmoothing, shaped, _mm_add_ps(_mm_mul_ps(exponential, smoothing), shaped));
        }
        const auto samples = _mm_max_ps(_mm_mul_ps(smoothed, sampleRate), _mm_set1_ps(envelopeEpsilon));
        const auto coefficient = cache.process(samples, rising, exponentialTable);
        state = _mm_add_pd(state, _mm_cvtps_pd(_mm_mul_ps(difference, coefficient)));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(output + sample * 2), _mm_castps_si128(_mm_cvtpd_ps(state)));
    }
    alignas(16) double current[2];
    _mm_store_pd(current, state);
    left.value = current[0];
    right.value = current[1];
    cache.commit(left, right);
}

#if !defined(ADIL_DISABLE_TP_STEREO)
template<int Factor>
void TruePeakDetector::processAvx(const float* const* input, float* const* output,
                      const float* const* oversampled, int frames, float margin) noexcept
{
    if (frames >= 8 && delay >= 6)
    {
        const auto prefix = static_cast<std::size_t>(delay) + 5;
        auto* window = contiguous.data();
        for (std::size_t channel = 0; channel < states.size(); ++channel)
        {
            auto& state = states[channel];
            const auto first = (state.position + 1 - prefix) & state.mask;
            const auto firstCount = std::min(prefix, state.history.size() - first);
            std::copy_n(state.history.data() + first, firstCount, window);
            std::copy_n(state.history.data(), prefix - firstCount, window + firstCount);
            for (int i = 0; i < frames; ++i) window[prefix + i] = finiteSample(input[channel][i]);
            int frame = 0;
            while (frame + 8 <= frames)
            {
                alignas(32) float peaks[8];
                for (int i = 0; i < 8; ++i)
                    peaks[i] = maximumAbsolute<Factor>(oversampled[channel] + (frame + i) * Factor) * (1.0f + margin);
                auto a = _mm256_setzero_ps(), b = a, c = a, d = a;
                for (std::size_t tap = 0; tap < coefficients.size(); ++tap)
                {
                    const auto samples = _mm256_loadu_ps(window + frame + tap);
                    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_broadcast_ss(&coefficients[tap][0]), samples));
                    b = _mm256_add_ps(b, _mm256_mul_ps(_mm256_broadcast_ss(&coefficients[tap][1]), samples));
                    c = _mm256_add_ps(c, _mm256_mul_ps(_mm256_broadcast_ss(&coefficients[tap][2]), samples));
                    d = _mm256_add_ps(d, _mm256_mul_ps(_mm256_broadcast_ss(&coefficients[tap][3]), samples));
                }
                const auto absolute = _mm256_castsi256_ps(_mm256_set1_epi32(0x7fffffff));
                auto peak = _mm256_load_ps(peaks);
                peak = _mm256_max_ps(_mm256_and_ps(a, absolute), peak);
                peak = _mm256_max_ps(_mm256_and_ps(b, absolute), peak);
                peak = _mm256_max_ps(_mm256_and_ps(c, absolute), peak);
                peak = _mm256_max_ps(_mm256_and_ps(d, absolute), peak);
                _mm256_storeu_ps(output[channel] + frame, peak);
                frame += 8;
            }
            for (; frame < frames; ++frame)
            {
                auto samples = _mm_setzero_ps();
                for (std::size_t tap = 0; tap < coefficients.size(); ++tap)
                    samples = _mm_add_ps(samples, _mm_mul_ps(_mm_loadu_ps(coefficients[tap].data()), _mm_set1_ps(window[frame + tap])));
                samples = _mm_and_ps(samples, _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)));
                const auto peak = maximumAbsolute<Factor>(oversampled[channel] + frame * Factor) * (1.0f + margin);
                output[channel][frame] = maximumFour(_mm_max_ps(samples, _mm_set1_ps(peak)));
            }
            // Earlier writes in an over-capacity block would be overwritten.
            // Retain exactly the final ring contents and cursor, in two spans.
            const auto retained = std::min(static_cast<std::size_t>(frames), state.history.size());
            const auto skipped = static_cast<std::size_t>(frames) - retained;
            const auto write = (state.position + skipped + 1) & state.mask;
            const auto count = std::min(retained, state.history.size() - write);
            std::copy_n(window + prefix + skipped, count, state.history.data() + write);
            std::copy_n(window + prefix + skipped + count, retained - count, state.history.data());
            state.position = (state.position + static_cast<std::size_t>(frames)) & state.mask;
        }
        return;
    }
    auto& left = states[0];
    auto& right = states[1];
    for (int frame = 0; frame < frames; ++frame)
    {
        left.position = (left.position + 1) & left.mask;
        right.position = (right.position + 1) & right.mask;
        left.history[left.position] = finiteSample(input[0][frame]);
        right.history[right.position] = finiteSample(input[1][frame]);
        float peakLeft = maximumAbsolute<Factor>(oversampled[0] + frame * Factor);
        float peakRight = maximumAbsolute<Factor>(oversampled[1] + frame * Factor);
        peakLeft *= 1.0f + margin;
        peakRight *= 1.0f + margin;
        auto samples = _mm256_setzero_ps();
        for (std::size_t tap = 0; tap < coefficients.size(); ++tap)
        {
            const auto l = _mm_set1_ps(left.history[(left.position - delay - 5 + tap) & left.mask]);
            const auto r = _mm_set1_ps(right.history[(right.position - delay - 5 + tap) & right.mask]);
            const auto pair = _mm256_insertf128_ps(_mm256_castps128_ps256(l), r, 1);
            const auto coefficient = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(coefficients[tap].data()));
            samples = _mm256_add_ps(samples, _mm256_mul_ps(coefficient, pair));
        }
        const auto absolute = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
        const auto leftPhases = _mm_and_ps(_mm256_castps256_ps128(samples), absolute);
        const auto rightPhases = _mm_and_ps(_mm256_extractf128_ps(samples, 1), absolute);
        peakLeft = maximumFour(_mm_max_ps(leftPhases, _mm_set1_ps(peakLeft)));
        peakRight = maximumFour(_mm_max_ps(rightPhases, _mm_set1_ps(peakRight)));
        output[0][frame] = peakLeft;
        output[1][frame] = peakRight;
    }
}

template void TruePeakDetector::processAvx<2>(const float* const*, float* const*, const float* const*, int, float) noexcept;
template void TruePeakDetector::processAvx<4>(const float* const*, float* const*, const float* const*, int, float) noexcept;
template void TruePeakDetector::processAvx<8>(const float* const*, float* const*, const float* const*, int, float) noexcept;
#endif
}
#endif
