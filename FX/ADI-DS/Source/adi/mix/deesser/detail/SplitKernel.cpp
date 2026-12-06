// SPDX-License-Identifier: AGPL-3.0-or-later
#include "SplitKernel.hpp"
#include "SplitTransform.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>


namespace adi::mix::deesser::detail {
template <std::size_t N> void kernel(float rate, float logarithm, std::span<float> result) {
    using Transform = FloatRealTransform<N>;
    const Transform transform;
    typename Transform::Spectrum bins{};
    typename Transform::Samples impulse{};
    const float crossoverLog = logarithm - 2.0f;
    const float crossover =
        static_cast<float>(std::exp(static_cast<double>(crossoverLog) * std::numbers::ln2));
    const float reciprocal = 1.0f / crossover;
    const float stepHz = rate / static_cast<float>(N);
    const float exponent = 12.0f * (1.0f / 6.0f);
    auto response = [&](std::size_t index) {
        const float frequency = static_cast<float>(index) * stepHz;
        const float ratio = frequency * reciprocal;
        const float power = std::pow(ratio, exponent);
        return 1.0f / (power + 1.0f);
    };
    bins[0] = {response(0), response(N / 2)};
    for (std::size_t i = 1; i < N / 2; ++i)
        bins[i] = {response(i), 0};
    transform.inverse(bins, impulse);
    const float phaseStep = static_cast<float>(2.0 * std::numbers::pi / static_cast<double>(N));
    for (std::size_t i = 0; i < N; ++i) {
        const float angle = static_cast<float>(i) * phaseStep;
        const float cosine = std::cos(angle);
        const float window = static_cast<float>(.54 - .46 * static_cast<double>(cosine));
        result[i] = impulse[(i + N / 2) % N] * window;
    }

}
int kernelSize(float rate) noexcept {
    return static_cast<int>(std::min(2048u, std::bit_ceil(static_cast<unsigned>(rate * .01f))));
}
void makeKernel(float rate, float highPassLog2, std::span<float> output) noexcept {
    switch (output.size()) {
        case 512: kernel<512>(rate, highPassLog2, output); break;
        case 1024: kernel<1024>(rate, highPassLog2, output); break;
        case 2048: kernel<2048>(rate, highPassLog2, output); break;
    }
}
} // namespace adi::mix::deesser::detail
