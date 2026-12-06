#include "LayerTransport.h"

namespace adi::view
{
namespace
{
bool shown(const EndpointInfo& info, std::uint64_t send)
{
    return send && std::find(info.shownSends.begin(),info.shownSends.end(),send) != info.shownSends.end();
}
}

struct SendTransport::Buffer
{
    LocalMapping mapping;
    SendRing ring;
};

SendTransport::SendTransport(std::string family, std::uint64_t liveId, MappingScope scope)
    : directory(std::move(family), EndpointKind::send, liveId, scope), id(liveId) {}

SendTransport::~SendTransport() = default;

void SendTransport::retire()
{
    active.store(nullptr);
    // Only one audio callback can be in flight. When it is still copying the
    // previous generation, subsequent (unused) generations can be freed here.
    auto* held = reading.load();
    if (retired.get() != held) retired.reset();
    if (current && held == current.get()) retired = std::move(current);
    else current.reset();
}

LinkState SendTransport::refresh(EndpointInfo info, std::uint64_t nowMs)
{
    const auto peers = receivers(nowMs);
    const auto* peer = Discovery::chooseReceiver(peers, info.targetId);
    info.connectedReceiver = peer ? peer->liveId : 0;
    const bool compatible = peer && info.rate > 0 && peer->info.rate == info.rate;
    const bool wanted = compatible && info.available && peer->info.available && shown(peer->info,info.projectId);
    if (!wanted || receiverId != info.connectedReceiver || (current && current->ring.rate() != info.rate))
        retire();
    else if (retired && reading.load() != retired.get())
        retired.reset();
    receiverId = info.connectedReceiver;
    if (wanted && !current)
    {
        const auto bytes = SendRing::bytesFor(info.rate);
        if (bytes)
        {
            auto mapping = LocalMapping::create(directory.audioName(id, ++generation), bytes, directory.mappingScope());
            if (SendRing::initialise(mapping.memory(), info.rate))
            {
                auto buffer = std::make_unique<Buffer>();
                buffer->ring = SendRing(mapping.memory());
                buffer->mapping = std::move(mapping);
                current = std::move(buffer);
                active.store(current.get());
            }
        }
    }
    info.ringToken = current ? generation : 0;
    if (!directory.publish(info, nowMs))
    {
        retire();
        return LinkState::waiting;
    }
    if (!peer) return LinkState::waiting;
    if (!compatible) return LinkState::wrongRate;
    if (wanted && !current) return LinkState::waiting;
    return current ? LinkState::sending : LinkState::connected;
}

bool SendTransport::write(double rate, const AudioStamp& stamp, std::span<const float> left,
                          std::span<const float> right) noexcept
{
    auto* pointer = active.load();
    if (!pointer) return false;
    reading.store(pointer);
    // A reconfiguration between the first load and hazard publication simply
    // drops this block. Never retry, wait or reclaim storage in the callback.
    const bool sent = active.load() == pointer && pointer->ring.rate() == rate
                   && pointer->ring.publish(stamp,left,right);
    reading.store(nullptr);
    return sent;
}

LayerTransport::LayerTransport(std::string family, std::uint64_t liveId, MappingScope scope)
    : directory(std::move(family),EndpointKind::receiver,liveId,scope), id(liveId) {}

LayerTransport::~LayerTransport()
{
    for (auto& source : sources) detach(source);
}

void LayerTransport::detach(Source& source)
{
    source.ring.listen(false);
    source = {};
}

std::vector<FoundEndpoint> LayerTransport::refresh(const EndpointInfo& info, std::uint64_t nowMs)
{
    const bool listed = directory.publish(info, nowMs);
    auto sends = directory.find(EndpointKind::send, nowMs);
    auto eligible = [&](const FoundEndpoint& send)
    {
        return listed && info.available && send.info.available && send.info.connectedReceiver == id
            && info.rate == send.info.rate && send.info.ringToken && shown(info,send.info.projectId);
    };
    for (auto& source : sources)
    {
        if (!source.liveId) continue;
        const bool keep = std::any_of(sends.begin(),sends.end(),[&](const auto& send)
            { return eligible(send) && send.liveId == source.liveId && send.info.ringToken == source.generation; });
        if (!keep) detach(source);
    }
    for (const auto& send : sends)
    {
        if (!eligible(send)) continue;
        if (std::any_of(sources.begin(),sources.end(),[&](const auto& s){return s.liveId == send.liveId;})) continue;
        auto place = std::find_if(sources.begin(),sources.end(),[](const auto& s){return !s.liveId;});
        if (place == sources.end()) break;
        auto mapping = LocalMapping::open(directory.audioName(send.liveId,send.info.ringToken),
                                          SendRing::bytesFor(info.rate), directory.mappingScope());
        SendRing ring(mapping.memory());
        if (!ring.valid() || ring.rate() != info.rate) continue;
        ring.listen(true);
        *place = {send.liveId,send.info.ringToken,std::move(mapping),ring};
    }
    return sends;
}
}
