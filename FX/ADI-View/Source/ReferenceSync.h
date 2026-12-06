#pragma once
#include <atomic>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>
#include <optional>

namespace adi::view
{
class ReferenceSync
{
  public:
    enum class State
    {
        idle,
        listening,
        searching,
        matched,
        interrupted,
        noMatch,
        unreadable
    };
    struct Result
    {
        State state{};
        double offsetSeconds{};
    };
    ReferenceSync();
    void start(const juce::String &path, double rate);
    void cancel();
    void invalidate() noexcept { generation.fetch_add(1, std::memory_order_relaxed); }
    ~ReferenceSync();
    bool armed() const noexcept { return published.load(std::memory_order_acquire) != nullptr; }
    void capture(const juce::AudioBuffer<float> &, double rate,
                 std::optional<std::int64_t> playingSample) noexcept;
    Result poll();

  private:
    struct Search;
    std::unique_ptr<Search> owner;
    std::atomic<Search *> published{}, reading{};
    std::atomic<unsigned> generation{};
    unsigned startedAt{};
};
} // namespace adi::view
