// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "Core.hpp"
#include <memory>

namespace adi::mix::deesser {
struct Options {
    Settings settings{};
    bool lookaheadEnabled = false;
    bool bypass = false;
    bool operator==(const Options&) const = default;
};

// The two arrays are optional, per-sample, caller-owned, and at the host rate.
// Values are linear key peak and positive gain reduction in dB respectively.
struct MeterTrace {
    float* keyPeak = nullptr;
    float* reductionDb = nullptr;
};

class Processor final {
  public:
    Processor() noexcept;
    ~Processor();
    Processor(const Processor&) = delete;
    Processor& operator=(const Processor&) = delete;

    // One serialized owner. prepare may allocate; subsequent processing and
    // option changes use its buffers. Both input and key planes are read before
    // either output is overwritten. An absent key supplies digital silence.
    [[nodiscard]] Status prepare(const PrepareSpec&, const Options&) noexcept;
    void reset() noexcept;
    [[nodiscard]] int latencySamples() const noexcept;
    [[nodiscard]] int latencyFor(const Options&) const noexcept;
    [[nodiscard]] Status process(float* const* programme, const float* const* key,
                                 int keyChannels, int frames, const Options&, MeterTrace = {}) noexcept;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace adi::mix::deesser
