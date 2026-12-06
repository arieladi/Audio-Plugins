#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace adiclip
{
// BS.1770 K weighting, 400 ms windows / 100 ms hops, absolute and relative gating.
// The 0.01 LU energy histogram bounds storage for arbitrarily long sessions.
class Loudness
{
  public:
    static constexpr float silence = -1000.f;
    void prepare(double rate)
    {
        window = std::max(1, (int)std::lround(rate * .4));
        hop = std::max(1, (int)std::lround(rate * .1));
        history.assign((size_t)window, 0.0);
        histogram.assign(9001, {});
        shelf.c = coefficients(
            {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, .73248077421585},
            rate);
        highpass.c = coefficients({1., -2., 1., -1.99004745483398, .99007225036621}, rate);
        reset();
    }
    void reset() noexcept
    {
        std::fill(histogram.begin(), histogram.end(), Bin{});
        shelf.clear();
        highpass.clear();
        position = filled = sinceHop = 0;
        sum = windowEnergy = absoluteEnergy = 0;
        absoluteCount = 0;
        firstBin = (int)histogram.size();
        lastBin = 0;
        momentary = integrated = silence;
    }
    void process(const float *const *data, int channels, int samples) noexcept
    {
#if defined(_M_X64) || defined(__SSE2__)
        auto s1 = _mm_loadu_pd(shelf.z1.data()), s2 = _mm_loadu_pd(shelf.z2.data());
        auto h1 = _mm_loadu_pd(highpass.z1.data()), h2 = _mm_loadu_pd(highpass.z2.data());
        auto filter = [](__m128d x, const std::array<double, 5> &c, __m128d &z1, __m128d &z2)
        {
            const auto y = _mm_add_pd(_mm_mul_pd(_mm_set1_pd(c[0]), x), z1);
            z1 = _mm_add_pd(_mm_sub_pd(_mm_mul_pd(_mm_set1_pd(c[1]), x), _mm_mul_pd(_mm_set1_pd(c[3]), y)),
                            z2);
            z2 = _mm_sub_pd(_mm_mul_pd(_mm_set1_pd(c[2]), x), _mm_mul_pd(_mm_set1_pd(c[4]), y));
            return y;
        };
        for (int i = 0; i < samples; ++i)
        {
            auto x = _mm_set_pd(channels > 1 ? (double)data[1][i] : 0.0, (double)data[0][i]);
            x = filter(filter(x, shelf.c, s1, s2), highpass.c, h1, h2);
            const auto e = _mm_mul_pd(x, x);
            consume(_mm_cvtsd_f64(e) + _mm_cvtsd_f64(_mm_unpackhi_pd(e, e)));
        }
        _mm_storeu_pd(shelf.z1.data(), s1);
        _mm_storeu_pd(shelf.z2.data(), s2);
        _mm_storeu_pd(highpass.z1.data(), h1);
        _mm_storeu_pd(highpass.z2.data(), h2);
#else
        for (int i = 0; i < samples; ++i)
        {
            double e = 0;
            for (int c = 0; c < channels; ++c)
            {
                const auto x = highpass.tick(shelf.tick(data[c][i], c), c);
                e += x * x;
            }
            consume(e);
        }
#endif
        shelf.snap();
        highpass.snap();
        momentary = filled == window ? lufs(std::max(0.0, sum) / window) : silence;
    }
    float momentary = silence, integrated = silence;

  private:
    struct Filter
    {
        std::array<double, 5> c{};
        std::array<double, 2> z1{}, z2{};
        void clear() noexcept
        {
            z1 = {};
            z2 = {};
        }
        void snap() noexcept
        {
            for (auto *a : {&z1, &z2})
                for (auto &v : *a)
                    if (std::abs(v) < 1.e-30)
                        v = 0;
        }
        double tick(double x, int channel) noexcept
        {
            const double y = c[0] * x + z1[channel];
            z1[channel] = c[1] * x - c[3] * y + z2[channel];
            z2[channel] = c[2] * x - c[4] * y;
            return y;
        }
    } shelf, highpass;
    struct Bin
    {
        double energy = 0;
        std::uint64_t count = 0;
    };
    std::vector<double> history;
    std::vector<Bin> histogram;
    int window = 1, hop = 1, position = 0, filled = 0, sinceHop = 0, firstBin = 0, lastBin = 0;
    double sum = 0, windowEnergy = 0, absoluteEnergy = 0;
    std::uint64_t absoluteCount = 0;
    static std::array<double, 5> coefficients(std::array<double, 5> c, double rate)
    {
        const double r = rate / 48000.;
        auto transform = [r](double a, double b, double d)
        {
            const double s = a + b + d, t = 2 * (a - d) * r, q = (a - b + d) * r * r;
            return std::array<double, 3>{s + t + q, 2 * (s - q), s - t + q};
        };
        const auto n = transform(c[0], c[1], c[2]), d = transform(1, c[3], c[4]);
        return {n[0] / d[0], n[1] / d[0], n[2] / d[0], d[1] / d[0], d[2] / d[0]};
    }
    static float lufs(double energy) noexcept
    {
        return energy > 1.e-16 ? (float)(-.691 + 10 * std::log10(energy)) : silence;
    }
    void consume(double energy) noexcept
    {
        sum += energy - (filled==window ? history[static_cast<size_t>(position)] : 0.);
        windowEnergy += energy;
        history[(size_t)position] = energy;
        if (++position == window)
        {
            position = 0;
            // This is the same ordered sum as walking the completed window. Accumulate
            // it as samples arrive, so a 400 ms window never falls on one callback.
            sum = windowEnergy;
            windowEnergy = 0;
        }
        filled = std::min(filled + 1, window);
        if (++sinceHop != hop)
            return;
        sinceHop = 0;
        if (filled < window)
            return;
        const double mean = std::max(0.0, sum) / window;
        const float level = lufs(mean);
        if (level < -70.f)
            return;
        const int bin = std::clamp((int)std::floor((level + 70.) * 100.), 0, (int)histogram.size() - 1);
        histogram[(size_t)bin].energy += mean;
        ++histogram[(size_t)bin].count;
        absoluteEnergy += mean;
        ++absoluteCount;
        firstBin = std::min(firstBin, bin);
        lastBin = std::max(lastBin, bin);
        const double gate = absoluteEnergy / (double)absoluteCount * .1;
        double gated = 0;
        std::uint64_t count = 0;
        for (int i = firstBin; i <= lastBin; ++i)
        {
            const auto &b = histogram[(size_t)i];
            if (b.count && b.energy / (double)b.count >= gate)
            {
                gated += b.energy;
                count += b.count;
            }
        }
        integrated = count ? lufs(gated / (double)count) : silence;
    }
};
} // namespace adiclip
