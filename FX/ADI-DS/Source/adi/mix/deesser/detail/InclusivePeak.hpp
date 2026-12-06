// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace adi::mix::deesser::detail {
// At most one entry expires on each sample. Monotone entries retain the
// newest equal peak. Unsigned age remains correct across a position wrap.
class InclusivePeak final {
  public:
    void prepare(std::uint32_t window) {
        const auto capacity = std::bit_ceil(static_cast<std::size_t>(window) + 1);
        auto replacement = std::make_unique<Entry[]>(capacity);
        entries_.swap(replacement);
        window_ = window;
        mask_ = capacity - 1;
        reset();
    }

    void reset() noexcept {
        head_ = tail_ = 0;
        position_ = 0;
    }

    float push(float value) noexcept {
        const auto now = position_++;
        if (head_ != tail_ && now - entries_[head_ & mask_].position > window_)
            ++head_;
        while (tail_ != head_ && entries_[(tail_ - 1) & mask_].value <= value)
            --tail_;
        entries_[tail_++ & mask_] = {value, now};
        return entries_[head_ & mask_].value;
    }

  private:
    struct Entry {
        float value;
        std::uint32_t position;
    };
    std::unique_ptr<Entry[]> entries_;
    std::size_t head_ = 0, tail_ = 0, mask_ = 0;
    std::uint32_t position_ = 0, window_ = 0;
};
} // namespace adi::mix::deesser::detail
