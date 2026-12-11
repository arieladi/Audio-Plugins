// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/mix/filters/FiniteInput.hpp"
#include "SplitTransform.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <type_traits>

namespace adi::mix::deesser::detail {

template<bool measureWork = false>
class FixedSplitConvolver {
public:
    static constexpr std::size_t hop = 128;
    static constexpr std::size_t latency = 2 * hop;

    struct Work {
        std::size_t forwardStages = 0;
        std::size_t products = 0;
        std::size_t inverseStages = 0;
        std::size_t transferSteps = 0;
        bool operator==(const Work&) const = default;
    };

    bool prepare(std::span<const float> taps, bool retainHistory = false) noexcept {
        if ((taps.size() != 4 * hop && taps.size() != 8 * hop && taps.size() != 16 * hop)
            || !std::all_of(taps.begin(), taps.end(), [](float tap) { return std::isfinite(tap); }))
            return false;
        retainHistory = retainHistory && partitions == taps.size() / hop;
        const auto destination = kernelBank ^ 1;
        partitions = taps.size() / hop;
        channelSpacing = partitions <= 8 ? 2 : 1;
        for (std::size_t partition = 0; partition < partitions; ++partition) {
            Samples samples{};
            std::copy_n(taps.data() + partition * hop, hop, samples.data());
            transform.forward(samples, kernel[destination][partition]);
        }
        pendingKernel = true;
        if (!retainHistory) reset();
        return true;
    }

    void publishKernel() noexcept {
        if (pendingKernel) { kernelBank ^= 1; pendingKernel = false; }
    }
    void reset() noexcept {
        publishKernel();
        channels = {};
        work = {};
        position = inputBank = outputBank = historyWrite = 0;
        activeHop = false;
        nextWork = hop;
    }

    std::array<float, 2> process(const std::array<float, 2>& input) noexcept {
        std::array<float, 2> output{};
        for (std::size_t ch = 0; ch < channels.size(); ++ch) {
            auto& channel = channels[ch];
            output[ch] = channel.output[outputBank][position];
            channel.input[inputBank][position] = adi::mix::filters::finiteInput(input[ch]);
        }

        // Alternate channels, one operation phase at a time. All phases
        // complete before the next hop begins reading the finished output.
        if (position == nextWork) {
            const auto phase = position / (channelSpacing * channels.size());
            const auto ch = (position / channelSpacing) % channels.size();
            processPhase(channels[ch], phase);
            nextWork = ch == channels.size() - 1 && phase == phases() - 1 ? hop : nextWork + channelSpacing;
        }
        if (++position == hop) {
            publishKernel();
            position = 0;
            inputBank = (inputBank + 1) % 3;
            outputBank ^= 1;
            if (activeHop)
                historyWrite = (historyWrite + 1) & (partitions - 1);
            activeHop = partitions != 0;
            nextWork = activeHop ? 0 : hop;
        }
        return output;
    }

    Work workDone() const noexcept requires measureWork { return work; }

private:
    using Transform = FloatRealTransform<latency>;
    using Spectrum = typename Transform::Spectrum;
    using Samples = typename Transform::Samples;
    using Half = std::array<float, hop>;
    static constexpr std::size_t maxPartitions = 16;
    std::size_t channelSpacing = 2;
    static constexpr std::size_t stages = 8;
    static constexpr std::size_t productPhase = stages + 2;
    static constexpr std::size_t nonProductPhases = 2 * stages + 4;
    static_assert((nonProductPhases + maxPartitions) * 2 <= hop);

    struct Channel {
        std::array<Half, 3> input{};
        std::array<Half, 2> output{};
        std::array<Samples, 2> scratch{};
        std::array<Spectrum, maxPartitions> history{};
        Spectrum accumulator{};
    };

    std::size_t phases() const noexcept { return nonProductPhases + partitions; }

    template<bool inverse>
    void transformStage(Channel& channel, std::size_t stage) noexcept {
        using Stage = void (Transform::*)(const Samples&, Samples&) const noexcept;
        // GCC must emit the member template definitions addressed by these tables.
        static const std::array<Stage, stages> forward{
            &Transform::template runForwardStage<2>, &Transform::template runForwardStage<4>, &Transform::template runForwardStage<8>,
            &Transform::template runForwardStage<16>, &Transform::template runForwardStage<32>, &Transform::template runForwardStage<64>,
            &Transform::template runForwardStage<128>, &Transform::template runForwardStage<256>};
        static const std::array<Stage, stages> backward{
            &Transform::template runInverseStage<256>, &Transform::template runInverseStage<128>, &Transform::template runInverseStage<64>,
            &Transform::template runInverseStage<32>, &Transform::template runInverseStage<16>, &Transform::template runInverseStage<8>,
            &Transform::template runInverseStage<4>, &Transform::template runInverseStage<2>};
        const auto& operations = inverse ? backward : forward;
        const auto bank = stage & 1;
        (transform.*operations[stage])(channel.scratch[bank], channel.scratch[bank ^ 1]);
        if constexpr (measureWork) {
            if constexpr (inverse)
                ++work.inverseStages;
            else
                ++work.forwardStages;
        }
    }

    void processPhase(Channel& channel, std::size_t phase) noexcept {
        if (phase >= productPhase && phase < productPhase + partitions) {
            const auto partition = phase - productPhase;
            const auto source = (historyWrite + partitions - partition) & (partitions - 1);
            Transform::accumulateProduct(channel.history[source], kernel[kernelBank][partition], channel.accumulator);
            if constexpr (measureWork)
                ++work.products;
            return;
        }
        if (phase > 0 && phase <= stages) {
            transformStage<false>(channel, phase - 1);
            return;
        }
        const auto inverseLoad = productPhase + partitions;
        if (phase > inverseLoad && phase <= inverseLoad + stages) {
            transformStage<true>(channel, phase - inverseLoad - 1);
            return;
        }
        if (phase == 0)
            transform.loadForward(channel.input[(inputBank + 1) % 3], channel.input[(inputBank + 2) % 3],
                                  channel.scratch[0]);
        else if (phase == productPhase - 1) {
            Transform::packForward(channel.scratch[stages & 1], channel.history[historyWrite]);
            channel.accumulator.fill({});
        } else if (phase == inverseLoad)
            Transform::loadInverse(channel.accumulator, channel.scratch[0]);
        else
            transform.publishInverseHalf(channel.scratch[stages & 1], channel.output[outputBank ^ 1]);
        if constexpr (measureWork)
            ++work.transferSteps;
    }

    Transform transform;
    std::array<std::array<Spectrum, maxPartitions>, 2> kernel{};
    std::size_t kernelBank = 0;
    bool pendingKernel = false;
    std::array<Channel, 2> channels{};
    struct NoWork {};
    [[no_unique_address]] std::conditional_t<measureWork, Work, NoWork> work{};
    std::size_t partitions = 0;
    std::size_t position = 0, inputBank = 0, outputBank = 0, historyWrite = 0, nextWork = hop;
    bool activeHop = false;
};

} // namespace adi::mix::deesser::detail
