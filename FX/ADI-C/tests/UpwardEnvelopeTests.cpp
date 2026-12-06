// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/UpwardEnvelope.h"
#include <cmath>
#include <iostream>
#include <limits>

namespace {
bool transferBounds() {
    adic::UpwardEnvelope envelope;
    if (!envelope.prepare(48000.)) return false;
    for (float threshold : {-60.f, -41.999f, -30.f, -23.999f, -6.f, 0.f})
        for (float amount : {1.f, 1.001f, 2.f, 100.f})
            for (float range : {0.f, 3.f, 30.f, 60.f})
                for (float knee : {0.f, 12.f, 72.f}) {
                    if (!envelope.configure(threshold, amount, range, 0.f, .4f, knee)) return false;
                    const float slope = (2.f - 1.f / amount) - 1.f;
                    const float extent = std::min(36.f, range);
                    const auto boost = [&](float distance) {
                        return adic::UpwardEnvelope::quietBoost(distance, knee, slope, extent);
                    };
                    for (int exponent = -35; exponent <= 2; ++exponent) {
                        const float power = std::ldexp(1.f, exponent);
                        for (float signal : {std::nextafter(power, 0.f), power, std::nextafter(power, 8.f)}) {
                            envelope.reset();
                            const float db = std::max(-180.f, adic::envelope_math::logAmplitude(std::max(1.e-10f, signal)) * 8.68588924407959f);
                            if (envelope.reductionDb(signal) != boost(threshold + 180.f) - boost(threshold - db))
                                return false;
                        }
                    }
                }
    return true;
}

bool stereo(int hostRate, int factor) {
    std::array<adic::UpwardEnvelope, 2> separate, paired;
    for (int lane = 0; lane < 2; ++lane)
        if (!separate[lane].prepare(hostRate * factor, factor) ||
            !paired[lane].prepare(hostRate * factor, factor)) return false;
    const auto change = [&](int phase) {
        for (int lane = 0; lane < 2; ++lane) {
            for (auto* envelope : {&separate[lane], &paired[lane]})
                if (!envelope->configure(-32.f + lane * 8.f, 6.f, phase ? 20.f : 36.f,
                                         phase == 2 ? 0.f : .03f, .12f + phase * .3f,
                                         phase ? 12.f : 0.f, phase ? .75f : 1.f, phase != 1)) return false;
        }
        return true;
    };
    if (!change(0)) return false;
    for (int frame = 0; frame < 8192; ++frame) {
        if ((frame == 777 || frame == 5001) && !change(frame == 777 ? 1 : 2)) return false;
        const float l = frame % 17 == 0 ? std::numeric_limits<float>::infinity() :
                         static_cast<float>(.3 * std::sin(frame * .411));
        const float r = frame < 200 ? -0.f : static_cast<float>(.14 * std::cos(frame * .113));
        const auto gains = adic::UpwardEnvelope::stereoGain(paired[0], paired[1], l, r);
        if (gains[0] != separate[0].process(l) || gains[1] != separate[1].process(r)) return false;
    }
    return true;
}

bool releaseSwitch(int rate) {
    adic::UpwardEnvelope manual, switched;
    const auto configure = [](auto& envelope, bool automatic) {
        return envelope.configure(-24.f, 6.f, 36.f, 0.f, .18f, 6.f, 1.f, automatic);
    };
    if (!manual.prepare(rate) || !switched.prepare(rate) ||
        !configure(manual, false) || !configure(switched, false)) return false;
    for (int frame = 0; frame < rate / 100; ++frame)
        if (manual.reductionDb(.8f) != switched.reductionDb(.8f)) return false;
    if (!configure(switched, true) || manual.reductionDb(.8f) != switched.reductionDb(.8f)) return false;
    float greatestDifference = 0.f;
    for (int frame = 0; frame < rate / 10; ++frame) {
        const float fixed = manual.reductionDb(.00001f);
        const float adaptive = switched.reductionDb(.00001f);
        if (!std::isfinite(adaptive)) return false;
        greatestDifference = std::max(greatestDifference, std::abs(fixed - adaptive));
    }
    if (greatestDifference < .01f || !configure(switched, false)) return false;
    manual.reset();
    switched.reset();
    return manual.reductionDb(.2f) == switched.reductionDb(.2f);
}

bool exercise(int hostRate, int factor) {
    const int rate = hostRate * factor;
    adic::UpwardEnvelope a, b;
    if (!a.prepare(rate, factor) || !b.prepare(rate, factor)) return false;
    const auto configure = [] (auto &lane, float range) {
        return lane.configure(-30.f, 4.f, range, .3f, .4f);
    };
    if (!configure(a, 0.f) || adic::UpwardEnvelope::makeupDb(-30.f,4.f,0.f,.3f,0.f,1.f,false,false) != 0.f) return false;
    for (int i = 0; i < 64; ++i)
        if (a.process(.6f) != 1.f) return false;
    if (!configure(a, 60.f) || !configure(b, 60.f)) return false;
    a.reset();
    const float makeup = adic::UpwardEnvelope::makeupDb(-30.f,4.f,60.f,.3f,0.f,1.f,false,false);
    if (!(makeup > 0.f && std::isfinite(makeup))) return false;
    if (adic::UpwardEnvelope::makeupDb(-60.f, 4.f, 60.f, .3f, 0.f, 2.f, false, false) != 60.f)
        return false;
    if (adic::UpwardEnvelope::makeupDb(-30.f,4.f,60.f,.3f,0.f,1.f,true,false) != 0.f) return false;
    if (!(adic::UpwardEnvelope::makeupDb(-30.f,4.f,60.f,.3f,24.f,1.f,true,true) < 0.f)) return false;
    if (adic::UpwardEnvelope::quietBoost(0.f,12.f,.75f,36.f) != 0.f ||
        adic::UpwardEnvelope::quietBoost(6.f,12.f,.75f,36.f) != 1.125f ||
        adic::UpwardEnvelope::quietBoost(12.f,12.f,.75f,36.f) != 4.5f ||
        adic::UpwardEnvelope::quietBoost(24.f,12.f,.75f,36.f) != 13.5f) return false;
    for (int i = 0; i < 1537; ++i) {
        const float sample = static_cast<float>(.33 * std::sin(i * .17));
        const float ref = b.process(i == 47 ? 0.f : sample);
        const float actual = a.process(i == 47 ? std::numeric_limits<float>::quiet_NaN() : sample);
        if (actual != ref || !std::isfinite(actual)) return false;
    }
    a.reset();
    b.reset();
    return a.process(.4f) == b.process(.4f);
}
}

int main() {
    if (!transferBounds()) {
        std::cerr << "Upward transfer endpoints disagree with the full curve\n";
        return 1;
    }
    for (int rate : {44100, 96000, 768000})
        if (!releaseSwitch(rate)) {
            std::cerr << "Upward release switch failed at " << rate << '\n';
            return 1;
        }
    for (const int rate : {44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
        for (int factor : {1, 2, 4, 8, 16, 32})
            if (!exercise(rate, factor) || !stereo(rate, factor)) {
                std::cerr << "Upward envelope failed at " << rate << " x " << factor << '\n';
                return 1;
            }
    return 0;
}
