// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Core.hpp"
#include <array>

namespace adi::mix::deesser::detail {
class DetectorStage final {
  public:
    DetectorStage() noexcept;
    ~DetectorStage();
    Status prepare(double baseRate, int factor, const Settings&);
    Status configure(const Settings&, bool fresh) noexcept;
    void reset() noexcept;
    void mixKeyBlock(float* const* raw, int frames) noexcept;
    void filterBlock(float* const* filtered, int frames, float* peak) noexcept;
    void apply(float* const* programme, const float* const* selected, const float* const* filtered,
               int frames, float* reductionDb, int traceStride, Monitor output,
               float* const* removed = nullptr) noexcept;
  private:
    bool beginKeyBlock() noexcept;
    void advanceKeyCutoffs(int sample) noexcept;
    std::unique_ptr<Core::Impl> impl_;
    float baseRate_ = 48000;
};
}
