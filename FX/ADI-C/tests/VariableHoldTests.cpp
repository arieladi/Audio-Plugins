// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix/compressor/HoldStorage.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

using adi::mix::compressor::HoldStorage;

static float reference(const std::vector<float> &history, std::uint32_t window) {
    const auto length = std::min(history.size(), static_cast<std::size_t>(window) + 1);
    return *std::max_element(history.end() - static_cast<std::ptrdiff_t>(length), history.end());
}

static bool reductionWindowsKeepOnlySurvivingPeaks() {
    HoldStorage storage;
    if (!storage.prepare(8000., 128.f)) return false;
    storage.activate(&storage, 1);
    std::array<std::vector<float>,2> history;
    std::uint32_t retained = 0;
    bool linked = true;
    for (std::uint32_t frame = 0; frame < 9000; ++frame) {
        if (frame % 691 == 194) {
            linked = !linked;
            if (!linked) { storage.unlink(); history[1] = history[0]; }
        }
        const auto requested = ((frame / 379) % 3 == 0) ? 27u : (frame * 13) % 1000u;
        retained = std::min(retained + 1, requested);
        for (std::size_t ch = 0; ch < (linked ? 1u : 2u); ++ch) {
            auto& values = history[ch];
            const int phase = static_cast<int>((frame + 23 * ch) % 151);
            const float sample = static_cast<float>((frame < 1000 ? 100 : 0) + (phase < 30 ? 4 * phase - 69 : 81 - phase));
            values.push_back(sample);
            const auto last = values.size() - 1;
            const auto first = last - std::min<std::size_t>(last, retained);
            const auto boundary = last - std::min<std::size_t>(last, requested);
            float expected = std::max(sample, values[boundary]);
            for (auto i = first; i <= last; ++i)
                if (!i || values[i] >= values[i-1]) expected = std::max(expected, values[i]);
            const float observed = storage.pushReduction(ch, sample, retained, requested);
            if (observed != expected) {
                std::fprintf(stderr, "reduction window %u lane %zu: %f, expected %f\n", frame, ch, observed, expected);
                return false;
            }
        }
    }
    return true;
}

static bool bulkHistoryMatchesAClosedWindowAcrossReactivation() {
    HoldStorage bulk, scalar;
    if (!bulk.prepare(8000., 20.f) || !scalar.prepare(8000., 20.f)) return false;
    bulk.activate(&bulk, 1);
    scalar.activate(&scalar, 1);
    std::array<float, 547> samples;
    for (int pass = 0; pass < 4; ++pass) {
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<float>(900 - pass * 25 - static_cast<int>(i));
        for (auto count : {1u, 34u, 547u}) {
            const auto input = std::span<const float>(samples).first(count);
            bulk.remember(0, input);
            for (const auto value : input) (void)scalar.pushReduction(0, value, 0, 0);
        }
        bulk.unlink();
        scalar.unlink();
        for (std::uint32_t i = 0; i < 190; ++i) {
            const auto retained = std::min(i + 1, 155u);
            for (std::size_t lane = 0; lane < 2; ++lane) {
                const float value = static_cast<float>((i * 7u + lane) % 23u);
                if (bulk.pushReduction(lane, value, retained, 155) !=
                    scalar.pushReduction(lane, value, retained, 155)) return false;
            }
        }
    }
    return true;
}
int main() {
    if (!bulkHistoryMatchesAClosedWindowAcrossReactivation()) return 8;
    if (!reductionWindowsKeepOnlySurvivingPeaks()) return 1;
    HoldStorage storage;
    if (!storage.prepare(8000., 128.f) || storage.maximumFrames() != 1024) return 1;
    std::array<std::vector<float>,2> history;
    std::uint32_t random = 1249;
    const auto value = [&] {
        random = random * 1664525u + 1013904223u;
        return static_cast<float>(random & 65535u) / 1024.f;
    };
    constexpr std::array<std::uint32_t,13> windows{0,1,2,17,63,64,65,127,133,256,935,1023,1024};
    int ownerA = 0, ownerB = 1;
    for (int bank=0; bank<4; ++bank) {
        const auto *owner = bank < 2 ? &ownerA : &ownerB;
        const auto generation = static_cast<std::uint64_t>((bank % 2) + 1);
        const auto bankCapacity = bank == 2 ? 70u : 1024u;
        storage.activate(owner, generation, bankCapacity);
        for (auto &h : history) h.clear();
        bool linked = true;
        for (std::size_t i=0; i<17000; ++i) {
            if (i % 157 == 0) storage.activate(owner, generation, bankCapacity);
            if (i % 973 == 257) {
                linked = !linked;
                if (!linked) { storage.unlink(); history[1] = history[0]; }
            }
            auto window = windows[(i / 191) % windows.size()];
            if (i % 633 < 72) window = windows[i % windows.size()];
            window = std::min(window, bankCapacity);
            for (std::size_t ch=0; ch<(linked ? 1u : 2u); ++ch) {
                const float sample = (i / 400) % 2 == 0 ? value() : static_cast<float>(10000 - i % 913);
                history[ch].push_back(sample);
                const float observed = storage.push(ch, sample, window);
                if (observed != reference(history[ch], window)) {
                    std::fprintf(stderr,"frame %zu, channel %zu, window %u, got %g expected %g\n",
                                 i, ch, window, observed, reference(history[ch], window));
                    return 2;
                }
            }
        }
    }
    if (!storage.prepare(24576000.) || storage.maximumFrames() != 12288000) return 3;
    if (storage.allocatedBytes() > static_cast<std::size_t>(storage.maximumFrames()) * 9) return 4;
    std::printf("Variable Hold exact for changing lengths, split histories and banks; top-rate storage %zu bytes\n",
                storage.allocatedBytes());
}
