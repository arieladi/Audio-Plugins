#pragma once

#include "LocalMapping.h"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace adi::view
{
enum class EndpointKind { send, receiver };

struct EndpointInfo
{
    std::uint64_t projectId {}, targetId {}, ringToken {}, connectedReceiver {};
    double rate {};
    std::uint32_t colour {};
    bool master {}, available {};
    std::array<char, 96> name {};
    std::array<std::uint64_t,16> shownSends {};
};

struct FoundEndpoint
{
    std::uint64_t liveId {};
    EndpointKind kind {};
    EndpointInfo info;
};

// Control-thread only. Each publisher owns a separate, randomly named record.
// Reclaiming a stale directory entry never lets an old publisher overwrite its
// successor, including a publisher that resumes after a long process suspension.
class Discovery
{
public:
    static constexpr std::size_t sendCount = 128, receiverCount = 16;
    static constexpr std::uint64_t expiryMs = 2000;
    Discovery(std::string hostKey, EndpointKind, std::uint64_t liveId,
              MappingScope preferredScope = MappingScope::session);
    ~Discovery();
    Discovery(const Discovery&) = delete;
    Discovery& operator=(const Discovery&) = delete;
    bool publish(const EndpointInfo&, std::uint64_t nowMs);
    std::vector<FoundEndpoint> find(EndpointKind, std::uint64_t nowMs);
    MappingScope mappingScope() const noexcept { return scope; }
    std::string audioName(std::uint64_t sendLiveId, std::uint64_t generation) const;
    static const FoundEndpoint* chooseReceiver(const std::vector<FoundEndpoint>&, std::uint64_t preferred);
private:
    static constexpr auto slotCount = sendCount + receiverCount;
    struct Watched { std::uint64_t id {}; LocalMapping page; };
    bool attachDirectory();
    std::string recordName(std::uint64_t) const;
    std::string family;
    EndpointKind kind;
    std::uint64_t id;
    MappingScope scope;
    LocalMapping directory, own;
    std::size_t slot = slotCount;
    std::array<Watched, slotCount> watches;
};
}
