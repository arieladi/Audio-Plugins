#pragma once
// Checks of the routing against numbers read from the measurement pack
// (pack/tables/impulse_freqresp/48000/4b_xodef_solo<b>.csv, controls.md,
// stereo_midside.csv, latency_level.csv). Included by Checks.cpp, which
// defines check(bool, const char*).
#include "ClipRouting.h"
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace routingchecks
{
// Response of each band of the split at `hz`, from an impulse at `rate`.
inline std::array<std::complex<double>, 4> bandResponse(double rate, std::array<float, 3> xo, double hz, int length)
{
    using namespace adiclip;
    routing::RoutingState s;
    routing::prepare(s, rate / 2, rate, 1);
    routing::setCrossovers(s, xo[0], xo[1], xo[2]);
    std::vector<float> in((size_t)length, 0.f), b0((size_t)length), b1((size_t)length), b2((size_t)length),
        b3((size_t)length);
    in[0] = 1.f;
    const float *inp[1] = {in.data()};
    float *c0[1] = {b0.data()}, *c1[1] = {b1.data()}, *c2[1] = {b2.data()}, *c3[1] = {b3.data()};
    float *const *bands[4] = {c0, c1, c2, c3};
    routing::splitBands(inp, bands, 1, length, s);
    std::array<std::complex<double>, 4> h{};
    const std::array<const std::vector<float> *, 4> all{&b0, &b1, &b2, &b3};
    for (size_t b = 0; b < 4; ++b)
        for (int i = 0; i < length; ++i)
            h[b] += double((*all[b])[(size_t)i]) * std::polar(1.0, -2 * std::numbers::pi * hz * i / rate);
    return h;
}
inline double db(std::complex<double> v) { return 20 * std::log10(std::abs(v) + 1e-300); }

inline void run()
{
    using namespace adiclip;
    // 1. The split at the default crossovers, 2x of 48 kHz. Pack values (dB, the
    //    oversampling chain's own gain at these frequencies is below 0.003 dB):
    //    band 2 at 100 / 200 / 500 / 1000 / 2000 Hz: -6.02, -0.54, -0.54, -6.02, -24.64 (controls.md, impulse_freqresp).
    {
        const std::array<float, 3> xo{100.f, 1000.f, 10000.f};
        const std::array<std::pair<double, double>, 5> band2{{{100, -6.02}, {200, -0.54}, {500, -0.54}, {1000, -6.02}, {2000, -24.64}}};
        for (auto [hz, want] : band2)
        {
            const auto h = bandResponse(96000, xo, hz, 96000);
            check(std::abs(db(h[1]) - want) < 0.02, "split: band 2 level as measured");
            check(std::abs(std::abs(h[0] + h[1] + h[2] + h[3]) - 1) < 1e-6, "split: bands add up to an all-pass");
            // the four bands are in phase where they overlap
            check(std::abs(std::arg(h[1] / (h[0] + h[1] + h[2] + h[3]))) < 1e-6, "split: band in phase with the sum");
        }
        // band 1 alone is -6 dB at its crossover; crossed fields (Low 250 above Mid 100): band 2 almost silent
        check(std::abs(db(bandResponse(96000, xo, 100, 96000)[0]) + 6.02) < 0.02, "split: band 1 -6 dB at Low");
        // crossed fields (Low 250 above Mid 100): band 2 is -34.44 dB at its loudest point,
        // 152.2 Hz (impulse_freqresp/48000/4b_xocross_solo2.csv, I0.1)
        const auto crossed = bandResponse(96000, {250.f, 100.f, 1000.f}, 152.219, 96000);
        check(std::abs(db(crossed[1]) + 34.44) < 0.05, "split: crossed fields leave band 2 almost silent");
    }
    // 2. Mid Side (stereo_midside.csv / sine_steps.csv): mono at +100 % is silent,
    //    at -100 % doubled (+6.02 dB), at +50 % halved; at 0 % untouched.
    {
        routing::RoutingState s;
        routing::prepare(s, 48000, 96000, 2);
        for (auto [ms, gain] : std::array<std::pair<float, float>, 4>{{{100.f, 0.f}, {-100.f, 2.f}, {50.f, .5f}, {0.f, 1.f}}})
        {
            const float x[4] = {.3f, -.2f, .1f, 0.f};
            float l[4] = {x[0], x[1], x[2], x[3]}, r[4] = {x[0], x[1], x[2], x[3]};
            routing::stereoBeforeShaping(ms, l, r, 4, s);
            for (int i = 0; i < 4; ++i)
                check(l[i] == r[i] && std::abs(l[i] - gain * x[i]) < 1e-6f, "mid side: mono gain as measured");
        }
        float l[1] = {1.995f}, r[1] = {-1.995f}; // antiphase at -50 %: halved, not clipped (0.997 measured)
        routing::stereoBeforeShaping(-50.f, l, r, 1, s);
        check(std::abs(l[0] - .9975f) < 1e-4 && std::abs(r[0] + .9975f) < 1e-4, "mid side: side halved at -50 %");
    }
    // 3. The output stage (controls.md, latency_level.csv): the output limit is
    //    1.41254 (+3.0 dBFS); Clip Guard on stops at the Ceiling; Mix 0 % is
    //    bit-identical to Plugin Bypassed; Clip Guard off ignores the Ceiling;
    //    Mix does not apply to Delta.
    {
        routing::RoutingState s;
        routing::prepare(s, 48000, 96000, 1);
        const float in[5] = {4.f, -4.f, .5f, 1.2f, -.01f};
        const float *dry[1] = {in};
        auto finish = [&](routing::OutputSettings o, const float *processedIn)
        {
            std::array<float, 5> p{};
            std::copy(processedIn, processedIn + 5, p.begin());
            float *pp[1] = {p.data()};
            routing::finishOutput(o, dry, pp, 1, 5, s);
            return p;
        };
        const float processed[5] = {3.f, -3.f, .25f, 1.1f, -.01f};
        routing::OutputSettings bypass;
        bypass.bypassed = true;
        const auto b = finish(bypass, processed);
        check(std::abs(b[0] - 1.41254f) < 1e-5f && std::abs(b[1] + 1.41254f) < 1e-5f && b[2] == .5f,
              "bypass: input limited at +3 dBFS");
        routing::OutputSettings mix0;
        mix0.mixPercent = 0;
        check(finish(mix0, processed) == b, "Mix 0 % bit-identical to Plugin Bypassed");
        routing::OutputSettings guard;
        guard.ceilingDb = -6;
        const auto g = finish(guard, processed);
        check(std::abs(g[0] - .501187f) < 1e-5f && std::abs(g[2] - .125297f) < 1e-5f, "Clip Guard on: scaled and stopped at the Ceiling");
        routing::OutputSettings off;
        off.guardOn = false;
        off.ceilingDb = -6;
        const auto o = finish(off, processed);
        check(std::abs(o[0] - 1.41254f) < 1e-5f && o[3] == 1.1f && o[2] == .25f, "Clip Guard off: Ceiling ignored, limit +3 dBFS");
        routing::OutputSettings d1, d2;
        d1.delta = d2.delta = true;
        d2.mixPercent = 50;
        check(finish(d1, processed) == finish(d2, processed), "Delta ignores Mix");
    }
}
} // namespace routingchecks
