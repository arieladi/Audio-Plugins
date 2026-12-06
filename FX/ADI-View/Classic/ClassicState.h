#pragma once
#include "Smexoscope.h"
#include "../Source/AnalysisBandFilter.h"
#include <cstdint>
#include <map>
#include <string>

using ClassicValues = std::array<float, Smexoscope::kNumParams>;
inline constexpr ClassicValues defaultClassicValues {.5f,0.f,.5f,.5f,.75f,.5f,0.f,0.f,0.f,0.f};
struct ClassicPicture {
    Smexoscope::PeaksArray trace;
    double rate = 0;
};
struct ClassicRequest {
    ClassicValues values=defaultClassicValues;
    std::uint64_t source{}; // stable project ID; zero selects the receiver input
    adi::view::AnalysisBand band {};
    bool acceptsAudio() const noexcept { return values[Smexoscope::kFreeze]<=.5f; }
    bool operator==(const ClassicRequest&) const = default;
};
using ClassicRequests = std::map<std::string, ClassicRequest>;
