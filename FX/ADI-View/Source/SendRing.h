#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace adi::view
{
// One producer and one reader per mapping. A mapping's rate is immutable.
// All pointers below are local to the attaching process. Only offsets, sample
// data and lock-free integers are written to shared storage.
struct AudioStamp
{
    std::uint64_t transportEpoch {};
    std::int64_t songSample {};
    std::uint64_t monotonicNanos {};
    bool hasSongSample {};
    bool playing {}, hasTempo {}, hasBarPosition {};
    // Only the receiver's private tap supplies these two bytes.
    // Shared Send readers ignore them, including padding from earlier writers.
    std::uint8_t scopeNotePlusOne {}, scopeNoteStarts {};
    double tempo {}, barStartPpq {};
};
static_assert(sizeof(AudioStamp)==48 && offsetof(AudioStamp,tempo)==32);

struct AudioParts
{
    std::span<const float> first, second;
};

class SendRing
{
    struct Packet
    {
        AudioStamp stamp;
        std::uint64_t firstFrame, sequence, subscription;
        std::uint32_t frames, channels;
    };

    struct alignas(64) Writer
    {
        std::atomic<std::uint64_t> published {};
        std::uint64_t frames {}, sequence {};
        std::byte padding[40] {};
    };
    struct alignas(64) Reader
    {
        std::atomic<std::uint64_t> packets {}, frames {}, subscription {};
        std::byte padding[40] {};
    };
    struct alignas(64) Header
    {
        std::uint32_t format, frameCount, packetCount, reserved;
        double rate;
        std::byte padding[40] {};
        Writer writer;
        Reader reader;
    };
    static constexpr std::uint32_t formatVersion = 2;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(sizeof(Writer) == 64 && sizeof(Reader) == 64 && sizeof(Header) == 192);
    static_assert(std::is_trivially_copyable_v<Packet>);

    static std::uint32_t framesFor(double rate) noexcept
    {
        if (!std::isfinite(rate) || rate <= 0.0 || rate > 768000.0)
            return 0;
        return static_cast<std::uint32_t>(std::ceil(rate * .5));
    }

    static std::uint32_t packetsFor(std::uint32_t frames) noexcept
    {
        // Half a second at 8 frames per callback and longer blocks.
        // At shorter blocks a stalled reader can exhaust packet headers first.
        return (frames + 7u) / 8u + 1u;
    }

public:
    static constexpr std::size_t alignment = alignof(Header);
    static std::size_t bytesFor(double rate) noexcept
    {
        const auto frames = framesFor(rate);
        if (frames == 0) return 0;
        return sizeof(Header) + sizeof(Packet) * packetsFor(frames) + 2 * frames * sizeof(float);
    }

    // Called once on the control thread before the mapping is advertised.
    static bool initialise(std::span<std::byte> memory, double rate) noexcept
    {
        const auto size = bytesFor(rate);
        if (size == 0 || memory.size() < size || !aligned(memory.data())) return false;
        const auto frames = framesFor(rate);
        auto* h = std::construct_at(reinterpret_cast<Header*>(memory.data()));
        h->format = formatVersion;
        h->rate = rate;
        h->frameCount = frames;
        h->packetCount = packetsFor(frames);
        auto* p = reinterpret_cast<Packet*>(memory.data() + sizeof(Header));
        std::uninitialized_value_construct_n(p, h->packetCount);
        auto* audio = reinterpret_cast<float*>(p + h->packetCount);
        std::uninitialized_value_construct_n(audio, 2 * frames);
        return true;
    }

    SendRing() = default;
    explicit SendRing(std::span<std::byte> memory) noexcept
    {
        if (memory.size() < sizeof(Header) || !aligned(memory.data())) return;
        auto* h = reinterpret_cast<Header*>(memory.data());
        const auto required = bytesFor(h->rate);
        if (h->format != formatVersion || required == 0 || required > memory.size()
            || h->frameCount != framesFor(h->rate) || h->packetCount != packetsFor(h->frameCount)) return;
        header = h;
        packets = reinterpret_cast<Packet*>(memory.data() + sizeof(Header));
        left = reinterpret_cast<float*>(packets + h->packetCount);
        right = left + h->frameCount;
    }

    bool valid() const noexcept { return header != nullptr; }
    double rate() const noexcept { return header ? header->rate : 0.0; }
    std::uint64_t queuedPackets() const noexcept
    {
        if (!header) return 0;
        return header->writer.published.load(std::memory_order_acquire)
            - header->reader.packets.load(std::memory_order_relaxed);
    }

    // The reader thread exclusively controls visibility and consumes packets.
    void listen(bool showing) noexcept
    {
        if (!header) return;
        auto& reader = header->reader;
        const auto old = reader.subscription.load(std::memory_order_relaxed);
        if (((old & 1u) != 0) == showing) return;
        reader.subscription.store(old + 1u, std::memory_order_release);
        if (!showing) discardPublished();
    }

    bool publish(const AudioStamp& stamp, std::span<const float> channel1,
                 std::span<const float> channel2 = {}) noexcept
    {
        if (!header) return false;
        const auto& reader = header->reader;
        const auto subscription = reader.subscription.load(std::memory_order_acquire);
        if ((subscription & 1u) == 0) return false;
        auto& writer = header->writer;
        const auto sequence = ++writer.sequence;
        if (channel1.empty() || channel1.size() > header->frameCount
            || (!channel2.empty() && channel2.size() != channel1.size())) return false;
        const auto published = writer.published.load(std::memory_order_relaxed);
        if (published - reader.packets.load(std::memory_order_acquire) >= header->packetCount
            || writer.frames - reader.frames.load(std::memory_order_acquire) >
                header->frameCount - channel1.size()) return false;

        const auto count = static_cast<std::uint32_t>(channel1.size());
        const auto offset = static_cast<std::uint32_t>(writer.frames % header->frameCount);
        const auto first = std::min(count, header->frameCount - offset);
        auto write = [offset, first](float* dest, std::span<const float> input)
        {
            std::copy_n(input.data(), first, dest + offset);
            std::copy(input.begin() + first, input.end(), dest);
        };
        write(left, channel1);
        if (!channel2.empty()) write(right, channel2);
        packets[published % header->packetCount] = {stamp, writer.frames, sequence, subscription,
                                                     count, channel2.empty() ? 1u : 2u};
        writer.frames += count;
        writer.published.store(published + 1u, std::memory_order_release);
        return true;
    }

    // Spans live only during the visitor. A slow viewer cannot block the audio
    // thread or cause it to overwrite a packet that the visitor is inspecting.
    template<class Visitor>
    bool read(Visitor&& visit)
    {
        if (!header) return false;
        auto& reader = header->reader;
        const auto subscription = reader.subscription.load(std::memory_order_relaxed);
        const auto published = header->writer.published.load(std::memory_order_acquire);
        auto index = reader.packets.load(std::memory_order_relaxed);
        while (index != published)
        {
            const auto& packet = packets[index % header->packetCount];
            const bool current = packet.subscription == subscription && (subscription & 1u) != 0;
            if (current)
            {
                const auto offset = static_cast<std::uint32_t>(packet.firstFrame % header->frameCount);
                const auto first = std::min(packet.frames, header->frameCount - offset);
                auto parts = [offset, first, &packet](const float* data) -> AudioParts
                {
                    return {{data + offset, first}, {data, packet.frames - first}};
                };
                visit(packet.stamp, packet.sequence, parts(left),
                      packet.channels == 2 ? parts(right) : AudioParts{});
            }
            reader.frames.store(packet.firstFrame + packet.frames, std::memory_order_release);
            reader.packets.store(++index, std::memory_order_release);
            if (current) return true;
        }
        return false;
    }

private:
    static bool aligned(const std::byte* p) noexcept
    {
        return p && reinterpret_cast<std::uintptr_t>(p) % alignof(Header) == 0;
    }

    void discardPublished() noexcept
    {
        const auto end = header->writer.published.load(std::memory_order_acquire);
        if (end == header->reader.packets.load(std::memory_order_relaxed)) return;
        const auto& last = packets[(end - 1) % header->packetCount];
        header->reader.frames.store(last.firstFrame + last.frames, std::memory_order_release);
        header->reader.packets.store(end, std::memory_order_release);
    }

    Header* header {};
    Packet* packets {};
    float* left {};
    float* right {};
};
}
