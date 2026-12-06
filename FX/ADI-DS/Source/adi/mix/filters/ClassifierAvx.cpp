// SPDX-License-Identifier: AGPL-3.0-or-later
#include "MatchedSection.hpp"
#include <immintrin.h>
#include <limits>

namespace adi::mix::filters {
void DfiSection::classifyStereoAvx(DfiSection* left, DfiSection* right,
                                  const float* leftKey, const float* rightKey,
                                  std::array<float, 4>* bands, std::size_t frames) noexcept {
    const auto magnitudeMask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const auto highestFinite = _mm_set1_ps(std::numeric_limits<float>::max());
    for (int stage = 0; stage < 2; ++stage) {
        const std::array<DfiSection*, 4> sections{left + stage, left + stage + 2,
                                                  right + stage, right + stage + 2};
        const auto coefficient = [&](double Coefficients::* member) {
            return _mm256_setr_pd(sections[0]->coefficients_.*member, sections[1]->coefficients_.*member,
                                  sections[2]->coefficients_.*member, sections[3]->coefficients_.*member);
        };
        const auto read = [&](double DfiSection::* member) {
            return _mm256_setr_pd(sections[0]->*member, sections[1]->*member,
                                  sections[2]->*member, sections[3]->*member);
        };
        const auto store = [&](double DfiSection::* member, __m256d values) {
            std::array<double, 4> lanes;
            _mm256_storeu_pd(lanes.data(), values);
            for (std::size_t lane = 0; lane < sections.size(); ++lane) sections[lane]->*member = lanes[lane];
        };
        const auto b0 = coefficient(&Coefficients::b0), b1 = coefficient(&Coefficients::b1), b2 = coefficient(&Coefficients::b2);
        const auto a1 = coefficient(&Coefficients::a1), a2 = coefficient(&Coefficients::a2);
        auto x1 = read(&DfiSection::x1_), x2 = read(&DfiSection::x2_);
        auto y1 = read(&DfiSection::y1_), y2 = read(&DfiSection::y2_);
        for (std::size_t i = 0; i < frames; ++i) {
            const auto input = stage == 0 ? _mm_setr_ps(leftKey[i], leftKey[i], rightKey[i], rightKey[i])
                                          : _mm_loadu_ps(bands[i].data());
            const auto finite = _mm_cmple_ps(_mm_and_ps(input, magnitudeMask), highestFinite);
            const auto x = _mm256_cvtps_pd(_mm_and_ps(input, finite));
            auto y = _mm256_add_pd(_mm256_mul_pd(x, b0), _mm256_mul_pd(x1, b1));
            y = _mm256_add_pd(y, _mm256_mul_pd(x2, b2));
            y = _mm256_sub_pd(y, _mm256_mul_pd(y1, a1));
            y = _mm256_sub_pd(y, _mm256_mul_pd(y2, a2));
            _mm_storeu_ps(bands[i].data(), _mm256_cvtpd_ps(y));
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
        }
        store(&DfiSection::x1_, x1);
        store(&DfiSection::x2_, x2);
        store(&DfiSection::y1_, y1);
        store(&DfiSection::y2_, y2);
    }
}
}
