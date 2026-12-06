// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "Settings.hpp"
#include <cstdint>
#include <memory>

namespace adi::mix::gate {
enum class Status {
    Ok,
    NotPrepared,
    InvalidSpec,
    InvalidSettings,
    UnsupportedLayout,
    UnsupportedConfiguration,
    UnsupportedEnvironment,
    InvalidBlock,
    InvalidBuffers,
    AllocationFailed
};
enum class ProcessingContract { Incremental, CompleteRequests };
enum class PreparationPolicy { Fixed, Plugin };
struct PrepareSpec {
    double sampleRate = 48000;
    std::int32_t maximumFrames = 512;
    std::int32_t mainChannels = 2;
    ProcessingContract contract = ProcessingContract::Incremental;
    PreparationPolicy policy = PreparationPolicy::Fixed;
};
struct BlockContext {
    std::uint64_t epoch = 0, sequence = 0;
    std::int32_t frames = 0;
    [[nodiscard]] bool valid() const noexcept { return epoch != 0 && sequence != 0 && frames > 0; }
};

// One serialized audio owner. Prepare/reset/destruction require stopped audio.
// Float signal boundaries with double envelope history. Double I/O rounds to
// float on entry and widens the result; this is not a double signal engine.
// No callback allocation/free, locks, SDK, UI, worker or timer.
// Round-to-nearest is required and must stay fixed through processing. Prepare
// refuses other rounding modes before initializing shared immutable tables.
// The core does not change the caller's FTZ/DAZ policy or truncate long tails.
class Core final {
  public:
    Core() noexcept;
    ~Core();
    Core(const Core &) = delete;
    Core &operator=(const Core &) = delete;
    Core(Core &&) = delete;
    Core &operator=(Core &&) = delete;

    // Fresh Classic stereo stream, base rate, zero latency. Failure preserves
    // the entire previous stream. Accepted sample rates: 44.1..768 kHz, rounded
    // to float. Generated test coverage uses 44.1/48/96 kHz, not every rate.
    [[nodiscard]] Status prepare(const PrepareSpec &, const Settings & = {}) noexcept;
    // Stopped processing restart at the same float-rounded rate/layout. Keeps
    // settings and adaptive caches, resets signal histories as reset does.
    // Incremental capacity changes do not allocate. CompleteRequests stages
    // scratch growth before committing. Contract changes require fresh prepare.
    // Refusal or allocation failure preserves the entire old stream.
    [[nodiscard]] Status reprepare(const PrepareSpec &) noexcept;
    // Clears holds, hysteresis and block context; envelope baselines are applied
    // at the next processed sample. Adaptive lookup/coefficient caches survive.
    // The incremental API does not implement whole-request near-baseline aliasing.
    void reset() noexcept;
    // Identical settings retain all history. Changed controls are unsupported.
    [[nodiscard]] Status restore(const Settings &) noexcept;
    // Plug-in preparation reserves the full hold window and accepts virtual
    // processing rates of 1.2 kHz through 3.072 MHz. Update at an audio
    // segment boundary. Existing detector and release histories are retained.
    [[nodiscard]] Status updateControls(const Settings &) noexcept;
    [[nodiscard]] bool isPrepared() const noexcept;
    [[nodiscard]] std::int32_t latencySamples() const noexcept { return 0; }
    [[nodiscard]] BlockContext beginBlock(std::int32_t frames) noexcept;

    // Pointers address the physical block start. Contiguous segments preserve
    // the physical block's 16-sample control-update cadence. Different host
    // block partitions need not be bit-identical. Finish before beginBlock.
    // Two distinct main planes; key has zero or two complete planes. Missing
    // External key is temporary silence, never a fallback to programme audio.
    // Exact/crossed key-main aliases work; partial overlaps are refused before
    // any writes/history/cursor changes. All layout/context/settings validation
    // precedes writes. Samples must be finite and within float's finite range;
    // ordinary doubles round on entry, with no extra buffer validation scan.
    [[nodiscard]] Status process(const BlockContext &, std::int32_t offset, std::int32_t frames,
                                 float *const *main, const float *const *key, std::int32_t keyChannels,
                                 const Settings &) noexcept;
    [[nodiscard]] Status process(const BlockContext &, std::int32_t offset, std::int32_t frames,
                                 double *const *main, const double *const *key, std::int32_t keyChannels,
                                 const Settings &) noexcept;

    // CompleteRequests only: one complete, currently available graph request.
    // Pointers start at this request; no subsequent input is read. This need not
    // be an entire hardware callback. The caller owns request boundaries: each
    // starts the adaptive cadence at zero, and splitting a request can change
    // its full-span near-baseline alias decision. No partition-invariance claim.
    // Captures the full key before main writes. Buffer/sample rules above apply.
    // An aliased envelope preserves its pending reset and adaptive history.
    // Mixing this entry with beginBlock/process is refused without mutation.
    [[nodiscard]] Status processRequest(std::int32_t frames, float *const *main, const float *const *key,
                                        std::int32_t keyChannels, const Settings &) noexcept;
    [[nodiscard]] Status processRequest(std::int32_t frames, double *const *main, const double *const *key,
                                        std::int32_t keyChannels, const Settings &) noexcept;
    // Same complete-request contract with a variable Threshold target. A change
    // during processing ramps from the current value and preserves the envelopes.
    // gainsNow, when provided, receives the linear per-sample multiplier on both
    // channels. Supply two writable planes disjoint from input and output.
    // Parallel programme/detector routing. Writes both envelopes directly to dest,
    // with the same filter and smoother state transitions as processThresholdRequest.
    [[nodiscard]] Status processGains(std::int32_t frames, float *const *dest,
                                      const float *const *key, float thresholdDb) noexcept;
    [[nodiscard]] Status processThresholdRequest(std::int32_t frames, float *const *main,
                                                 const float *const *key, std::int32_t keyChannels,
                                                 float thresholdDb, float *const *gainsNow = nullptr) noexcept;
    [[nodiscard]] Status processThresholdRequest(std::int32_t frames, double *const *main,
                                                 const double *const *key, std::int32_t keyChannels,
                                                 float thresholdDb, float *const *gainsNow = nullptr) noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace adi::mix::gate
