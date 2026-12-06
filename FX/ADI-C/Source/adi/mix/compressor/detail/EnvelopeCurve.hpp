// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cmath>
#include <limits>

namespace adi::mix::compressor::detail {
struct EnvelopeCurve {
    double ax, bx, cx, ay, by, cy, x1, y1, x2, y2;
    EnvelopeCurve(float a, float b, float c, float d) noexcept
        : ax(0), bx(0), cx(3.0 * a), ay(0), by(0), cy(3.0 * b), x1(a), y1(b), x2(c), y2(d) {
        bx = 3.0 * (x2 - x1) - cx;
        ax = (1.0 - cx) - bx;
        by = 3.0 * (y2 - y1) - cy;
        ay = (1.0 - cy) - by;
    }
    double x(double t) const noexcept { return ((t * t) * t * ax + t * t * bx) + t * cx; }
    double y(double t) const noexcept { return ((t * t) * t * ay + t * t * by) + t * cy; }
    double value(double input) const noexcept {
        if (input < 0.0)
            return x1 != 0.0 ? input * (y1 / x1) : 0.0;
        if (input > 1.0)
            return (input - 1.0) * ((1.0 - y2) / (1.0 - x2)) + 1.0;
        if (input <= std::numeric_limits<double>::epsilon())
            return 0.0;
        if (input >= 1.0 - std::numeric_limits<double>::epsilon())
            return 1.0;
        double lo = 0.0, hi = 1.0, t = 0.5;
        for (;;) {
            if (std::abs(y(hi) - y(lo)) <= 0.0001)
                return y(t);
            const double v = x(t);
            if (v == input)
                return y(t);
            if (input > v)
                lo = t;
            else
                hi = t;
            t = (hi + lo) * 0.5;
        }
    }
};
}
