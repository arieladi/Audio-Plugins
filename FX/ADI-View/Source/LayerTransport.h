#pragma once

#include "Discovery.h"
#include "SendRing.h"

namespace adi::view
{
enum class LinkState { waiting, wrongRate, connected, sending };

class SendTransport
{
public:
    SendTransport(std::string family, std::uint64_t liveId, MappingScope = MappingScope::session);
    ~SendTransport();
    // Call refresh on the control thread. The host must have released its audio
    // callback before destroying the processor, as with its other DSP resources.
    LinkState refresh(EndpointInfo info, std::uint64_t nowMs);
    bool hasListener() const noexcept { return active.load(std::memory_order_acquire) != nullptr; }
    bool write(double hostRate, const AudioStamp& stamp, std::span<const float> left,
               std::span<const float> right = {}) noexcept;
    std::vector<FoundEndpoint> receivers(std::uint64_t nowMs) { return directory.find(EndpointKind::receiver, nowMs); }

private:
    struct Buffer;
    void retire();
    Discovery directory;
    std::uint64_t id, generation {}, receiverId {};
    std::unique_ptr<Buffer> current, retired;
    std::atomic<Buffer*> active {}, reading {};
};

class LayerTransport
{
public:
    LayerTransport(std::string family, std::uint64_t liveId, MappingScope = MappingScope::session);
    ~LayerTransport();
    // The analysis worker owns all reader handles. It calls refresh and read on
    // the same thread. Snapshot the returned source list for display elsewhere.
    std::vector<FoundEndpoint> refresh(const EndpointInfo& info, std::uint64_t nowMs);
    template<class Visitor> void read(Visitor&& visit)
    {
        for (auto& source : sources)
        {
            // New audio arriving during the pass belongs to the next worker wake.
            const auto pending = source.ring.queuedPackets();
            for (std::uint64_t i = 0; i < pending; ++i)
                if (!source.ring.read([&](const AudioStamp& stamp, std::uint64_t sequence, AudioParts l, AudioParts r)
                        { visit(source.liveId, stamp, sequence, l, r); })) break;
        }
    }
private:
    struct Source
    {
        std::uint64_t liveId {}, generation {};
        LocalMapping mapping;
        SendRing ring;
    };
    static void detach(Source&);
    Discovery directory;
    std::uint64_t id;
    std::array<Source,16> sources;
};
}
