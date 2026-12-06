// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "Settings.hpp"
#include "HoldStorage.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace adi::mix::compressor {

enum class Status {
    Ok,
    NotPrepared,
    InvalidSpec,
    InvalidSettings,
    UnsupportedLayout,
    UnsupportedConfiguration,
    InvalidBlock,
    InvalidBuffers,
    AllocationFailed
};

struct PrepareSpec {
    // Accepted range 8..768 kHz; processing coefficients use float(sampleRate).
    double sampleRate = 48000.0;
    std::int32_t maximumFrames = 512;
    std::int32_t mainChannels = 2;
    int rateMultiplier = 1;
};

struct BlockContext {
    std::uint64_t epoch = 0;
    std::uint64_t sequence = 0;
    std::int32_t frames = 0;
    [[nodiscard]] bool valid() const noexcept { return epoch != 0 && sequence != 0 && frames > 0; }
};

// One serialized audio owner. Prepare/destruction require stopped processing.
// Reset also works between calls on the audio owner after a drained graph tail.
// Float processing uses double envelope state. Double I/O is converted to float
// for this same engine, then widened; it is not a double-precision DSP engine.
// All allocation and curve generation occur in prepare. No callback allocation,
// deallocation, lock, SDK, UI or worker is used.
class Core final {
  public:
    Core() noexcept;
    ~Core();
    Core(const Core &) = delete;
    Core &operator=(const Core &) = delete;
    Core(Core &&) = delete;
    Core &operator=(Core &&) = delete;

    // A successful prepare starts a fresh stream. Failure preserves the prior
    // prepared stream. Mono supports fully linked processing only; a stereo key
    // still contributes both planes to that linked detector. Key source, link
    // amount and link mode can be retargeted between blocks. M/S routing
    // interpolates the complementary signal toward dry unity, including makeup.
    // Hold above float epsilon requires internal-key fully linked stereo and Auto controls
    // off. Its prepared maximum and post-envelope retain running history.
    [[nodiscard]] Status prepare(const PrepareSpec &, const Settings & = {}) noexcept;
    // Reserve both channels' moving Hold maxima off the audio thread. With
    // this opt-in, subsequent route edits may choose a different Hold duration.
    [[nodiscard]] Status prepareVariableHold(float maximumMs = 500.f) noexcept;
    [[nodiscard]] Status attachVariableHold(HoldStorage &, float maximumMs = 500.f) noexcept;
    // Longest Clean release is two cascaded detector stages at at most 2.2 s
    // per decade. Two 24 s intervals bound the remaining reduction below
    // 1e-9 dB, including parameter changes while silence drains.
    static constexpr double quietTailSeconds = 48.;
    void reset() noexcept;
    // Reset at newly authored controls on the same prepared route. The first
    // processed sample starts at their settled make-up gain. Failure leaves
    // the stream unchanged. This overload is safe on the audio owner.
    [[nodiscard]] Status reset(const Settings &) noexcept;
    // Between blocks, keep detector history across key selection and link edits.
    // Hold has separate storage and cannot be resized by this operation.
    [[nodiscard]] Status retargetRouting(const Settings &) noexcept;
    [[nodiscard]] Status canRetargetRouting(const Settings &) const noexcept;
    // Stationary reduction before make-up, using the same knee as the audio path.
    [[nodiscard]] double staticReductionDb(float inputDb, const Settings &) const noexcept;
    // The other detector styles use the same prepared soft-knee curve. The
    // caller supplies a finite level relative to threshold and a valid width.
    [[nodiscard]] double kneeExcessDb(double level, float width) const noexcept;
    [[nodiscard]] bool isPrepared() const noexcept;
    [[nodiscard]] bool hasIndependentDetectorHistory() const noexcept;
    [[nodiscard]] std::int32_t latencySamples() const noexcept { return 0; }

    // Every physical callback starts here, then its contiguous segments process
    // in order. Another begin before completion is refused. A reset/prepare or
    // foreign Core invalidates old contexts. beginBlock and process are RT-safe.
    [[nodiscard]] BlockContext beginBlock(std::int32_t frames) noexcept;

    // Pointers address the physical block's start; offset is block-relative.
    // Settings apply at this segment's first sample. Settings-only restore is
    // therefore another settings update, retaining the envelope/maximum histories.
    // Ordinary edits to make-up gain keep their continuous transition.
    // Main planes are mandatory and distinct. Key has 0, 1 or 2 complete planes:
    // an absent external key is zero; a mono key feeds both stereo detectors.
    // Exact main/key aliases (including crossed planes) work; partial overlapping
    // spans are refused before writing audio or advancing envelope/block state.
    // Input samples must be finite and within float's finite range. Ordinary
    // double samples round to float on entry; exact float representation is not
    // required. A zero-plane key
    // is temporary silence on the same prepared route. A nonzero key width or
    // source identity change belongs to the host's stopped stream lifecycle;
    // no route identity is inferred from pointers. Fractional-rate reference
    // parity is unverified; equal float-rounded rates share coefficient laws.
    [[nodiscard]] Status process(const BlockContext &, std::int32_t offset, std::int32_t frames,
                                 float *const *main, const float *const *key, std::int32_t keyChannels,
                                 const Settings &) noexcept;
    [[nodiscard]] Status process(const BlockContext &, std::int32_t offset, std::int32_t frames,
                                 double *const *main, const double *const *key, std::int32_t keyChannels,
                                 const Settings &) noexcept;

    // Replace only the selected-key envelope. Linking, M/S programme
    // routing and the prepared makeup ramp stay shared with the stock path.
    struct Detector {
        void *state;
        float (*gain)(void *state, float magnitude, std::size_t lane) noexcept;
        // Raw reduction before reduction mix and conversion to linear. A
        // detector which supports Hold supplies this additional entry point.
        double (*reduction)(void *, float, std::size_t) noexcept = nullptr;
        float (*nextMix)(void *, std::size_t) noexcept = nullptr;
        // A signed, stateful filter must see each key channel before linking gains.
        bool linkAfterDetection = false;
        enum class LinkDomain { AppliedGain, RawGain, ReductionDb };
        LinkDomain linkDomain = LinkDomain::AppliedGain;
        // An optical key filter runs independently on each signed lane before linking.
        float (*filterKey)(void *, float, std::size_t) noexcept = nullptr;
        std::array<float, 2> (*stereoGain)(void *, float, float) noexcept = nullptr;
        std::array<float, 2> (*stereoReduction)(void *, float, float) noexcept = nullptr;
        // For envelopes whose steady gain includes the mix, supply raw
        // reduction while the shared mix control is moving.
        bool useSharedMix = false;
    };
    using GainShaper = Detector;
    // Used when a monitor crossfades between compensated and uncompensated programme.
    using StereoTap = std::array<float*, 2>;
    [[nodiscard]] Status processWithMakeupTap(const BlockContext &, std::int32_t frames,
                                              float *const *main, const float *const *key,
                                              const Settings &, Detector, GainShaper, StereoTap) noexcept;
    [[nodiscard]] Status processWithShaper(const BlockContext &, std::int32_t frames,
                                          float *const *main, const float *const *key,
                                          const Settings &, Detector, GainShaper) noexcept;
    [[nodiscard]] Status processWithDetector(const BlockContext &, std::int32_t frames,
                                             float *const *main, const float *const *key,
                                             const Settings &, Detector) noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace adi::mix::compressor
