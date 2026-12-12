#include "Dsp/DetectorEndpointCache.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

void runDetectorEndpointTests()
{
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto largest = std::numeric_limits<float>::max();
    const auto tiny = std::numeric_limits<float>::denorm_min();
    const auto nan = std::bit_cast<float>(std::uint32_t{0x7fc12345});
    const std::array magnitudes{-infinity, -largest, -2.0f, -0.0f, 0.0f, tiny,
        0.25f, 1.0f, 1.25f, 2.0f, largest, infinity, nan};
    const std::array thresholds{-infinity, -12.0f, -0.0f, 0.0f, 3.0f, largest, infinity, nan};
    const std::array knees{0.0f, adil::envelopeEpsilon, 0.75f, largest, infinity, nan};
    const std::array ratios{-1.0f, 0.0f, 1.0f, 2.0f, 99.9999f, 100.0f, infinity, nan};
    const std::array limits{-infinity, -1.0f, -0.0f, 0.0f, tiny, 0.001f, 12.0f, 180.0f, infinity, nan};
    std::size_t iteration = 0;
    for (const auto expansion : {false, true})
        for (const auto limit : limits)
            for (const auto fixed : {false, true})
            {
                adil::DetectorEndpointCache cache(fixed, limit, expansion);
                for (const auto magnitude : magnitudes)
                    for (const auto threshold : thresholds)
                        for (const auto knee : knees)
                            for (const auto ratio : ratios)
                            {
                                const auto actualLimit = fixed ? limit : limits[iteration++ % limits.size()];
                                const auto expected = adil::detectReduction(magnitude, threshold, knee, ratio,
                                    actualLimit, false, expansion);
                                const auto actual = cache.process(magnitude, threshold, knee, ratio, actualLimit);
                                // NaN payloads from the math library vary with optimization and platform.
                                if (!(std::isnan(expected) && std::isnan(actual))
                                    && std::bit_cast<std::uint32_t>(expected) != std::bit_cast<std::uint32_t>(actual))
                                    throw std::runtime_error("Detector endpoint reuse changes output bits");
                            }
            }
}
