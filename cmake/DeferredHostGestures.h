#pragma once

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace adi
{
template <typename ParameterId>
class DeferredHostGestures final
{
public:
    template <typename Begin, typename End>
    void begin(ParameterId identifier, bool onMessageThread, Begin&& beginEdit, End&& endEdit)
    {
        if (!onMessageThread) return;
        drain(endEdit);
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (restoreDepth != 0 || std::find(open.begin(), open.end(), identifier) != open.end()) return;
            open.push_back(identifier);
        }
        beginEdit(identifier);
    }

    template <typename End>
    bool end(ParameterId identifier, bool onMessageThread, End&& endEdit)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (std::find(open.begin(), open.end(), identifier) == open.end()) return false;
            if (std::find(pending.begin(), pending.end(), identifier) == pending.end())
                pending.push_back(identifier);
        }
        return flush(onMessageThread, endEdit);
    }

    void enterRestore()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        ++restoreDepth;
        restoring.store(true, std::memory_order_release);
    }

    template <typename End>
    bool leaveRestore(bool onMessageThread, End&& endEdit)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (restoreDepth != 0) --restoreDepth;
            restoring.store(restoreDepth != 0, std::memory_order_release);
        }
        return flush(onMessageThread, endEdit);
    }

    template <typename End>
    bool flush(bool onMessageThread, End&& endEdit)
    {
        if (onMessageThread) drain(endEdit);
        const std::lock_guard<std::mutex> lock(mutex);
        return !pending.empty();
    }

    bool isRestoring() const noexcept { return restoring.load(std::memory_order_acquire); }

    template <typename End>
    bool finishAll(bool onMessageThread, End&& endEdit)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            pending = open;
        }
        return flush(onMessageThread, endEdit);
    }

    void cancel()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        pending.clear();
        open.clear();
    }

private:
    template <typename End>
    void drain(End&& endEdit)
    {
        while (true)
        {
            ParameterId identifier {};
            {
                const std::lock_guard<std::mutex> lock(mutex);
                if (restoreDepth != 0 || pending.empty()) return;
                identifier = pending.front();
                pending.erase(pending.begin());
                const auto found = std::find(open.begin(), open.end(), identifier);
                if (found == open.end()) continue;
                open.erase(found);
            }
            endEdit(identifier);
        }
    }

    std::mutex mutex;
    std::vector<ParameterId> open;
    std::vector<ParameterId> pending;
    unsigned int restoreDepth = 0;
    std::atomic<bool> restoring { false };
};
}
