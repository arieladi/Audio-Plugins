// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>

namespace adiview {

template <typename T>
class AtomicSharedPtr {
public:
    AtomicSharedPtr() noexcept = default;
    explicit AtomicSharedPtr(std::shared_ptr<T> initial) noexcept : value(std::move(initial)) {}
    AtomicSharedPtr(const AtomicSharedPtr&) = delete;
    AtomicSharedPtr& operator=(const AtomicSharedPtr&) = delete;

    std::shared_ptr<T> load(std::memory_order = std::memory_order_seq_cst) const noexcept {
        std::lock_guard<std::mutex> lock(mutex);
        return value;
    }

    void store(std::shared_ptr<T> desired, std::memory_order = std::memory_order_seq_cst) noexcept {
        std::shared_ptr<T> previous;
        {
            std::lock_guard<std::mutex> lock(mutex);
            previous = std::move(value);
            value = std::move(desired);
        }
    }

private:
    mutable std::mutex mutex;
    std::shared_ptr<T> value;
};

}
