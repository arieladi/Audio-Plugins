#include "ControlMapping.h"
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

void runLoudnessTests();
void runStereoLoudnessTests();
void runFiniteSampleTests();
void runProcessingChecks();
void runTopologyTests();
void runConvolutionTests();
void runVectorMathTests();
void runMultirateTests();
void runEnvelopeBlockTests();
void runEnvelopeTangentTests();
void runBlockEngineTests();
void runShadowRoutingTests();
void runSampleHistoryTests();
void runAverageBlockTests();
void runDetectorEndpointTests();
void runPeakWindowTests();
void runPeakAdapterTests();

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void testControlMappings()
{
    using Mapping = double (*)(double);
    const std::array<std::pair<Mapping, Mapping>, 5> mappings {{
        { adil::inputGainFromNormalized, adil::inputGainToNormalized },
        { adil::outputLevelFromNormalized, adil::outputLevelToNormalized },
        { adil::lookaheadFromNormalized, adil::lookaheadToNormalized },
        { adil::attackFromNormalized, adil::attackToNormalized },
        { adil::releaseFromNormalized, adil::releaseToNormalized }
    }};
    for (const auto& [forward, inverse] : mappings)
    {
        auto previous = forward(0.0);
        for (int step = 0; step <= 10000; ++step)
        {
            const auto normalized = static_cast<double>(step) / 10000.0;
            const auto physical = forward(normalized);
            require(std::isfinite(physical) && physical >= previous, "Controls must be finite and monotonic");
            require(std::abs(inverse(physical) - normalized) < 1.0e-12, "Control mapping roundtrip must preserve precision");
            previous = physical;
        }
        require(forward(-1.0) == forward(0.0) && forward(2.0) == forward(1.0), "Control mappings must clamp input");
        require(std::isfinite(forward(std::numeric_limits<double>::quiet_NaN())), "Control mappings must reject nonfinite input");
    }
    require(adil::attackFromNormalized(0.5) == 625.0, "Attack power-law midpoint");
    require(std::abs(adil::releaseFromNormalized(0.9) - 5000.0) < 1.0e-9, "Release breakpoint");
    require(std::abs(adil::releaseFromNormalized(0.95) - 7500.0) < 1.0e-9, "Release upper segment");
    require(adil::channelLinkFromNormalized(0.75, false) == 100.0, "Stereo linking must saturate at full link");
    require(adil::channelLinkFromNormalized(0.75, true) == 150.0, "Surround linking must retain its second stage");
    require(adil::channelLinkToNormalized(100.0, false) == 0.5, "Full stereo link must preserve the control domain");
    std::cout << "PASS monotonic control domains, inverses, precision and link-domain saturation\n";
}
}

int main()
{
    try
    {
        testControlMappings();
        runLoudnessTests();
        runStereoLoudnessTests();
        runFiniteSampleTests();
        runProcessingChecks();
        runTopologyTests();
        runConvolutionTests();
        runVectorMathTests();
        runMultirateTests();
        runEnvelopeBlockTests();
        runEnvelopeTangentTests();
        runBlockEngineTests();
        runShadowRoutingTests();
        runSampleHistoryTests();
        runAverageBlockTests();
        runDetectorEndpointTests();
        runPeakWindowTests();
        runPeakAdapterTests();
        std::cout << "PASS ADI-L foundation checks; this is not limiter audio-equivalence validation\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
