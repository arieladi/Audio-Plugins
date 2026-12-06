#include "Discovery.h"
#include <atomic>
#include <bit>
#include <type_traits>
#include <utility>

namespace adi::view
{
namespace
{
using Word = std::uint64_t;
using Atomic = std::atomic_ref<Word>;
static_assert(Atomic::is_always_lock_free);
struct Record
{
    Word projectId, targetId, ringToken, connectedReceiver, rateBits, heartbeat, colour, flags;
    std::array<char, 96> name;
    std::array<Word,16> shownSends;
};
static_assert(sizeof(Record) % sizeof(Word) == 0 && std::has_unique_object_representations_v<Record>);
using Encoded = std::array<Word, sizeof(Record) / sizeof(Word)>;
constexpr auto pageBytes = sizeof(Word) + sizeof(Record);
constexpr auto directoryBytes = (Discovery::sendCount + Discovery::receiverCount) * sizeof(Word);

Atomic word(const LocalMapping& region, std::size_t index)
{
    return Atomic(reinterpret_cast<Word*>(region.memory().data())[index]);
}

void writeRecord(const LocalMapping& page, const EndpointInfo& info, Word now)
{
    const Record record{info.projectId, info.targetId, info.ringToken, info.connectedReceiver, std::bit_cast<Word>(info.rate),
                        now, info.colour, Word(info.master) | (Word(info.available) << 1), info.name, info.shownSends};
    const auto encoded = std::bit_cast<Encoded>(record);
    auto version = word(page, 0);
    // Only the record owner writes. All fields are atomic so that even an
    // interrupted snapshot has defined behaviour. These are control-rate stores.
    const auto current = version.load(std::memory_order_relaxed);
    version.store(current + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 0; i < encoded.size(); ++i)
        word(page, i + 1).store(encoded[i], std::memory_order_relaxed);
    version.store(current + 2, std::memory_order_release);
}

bool readRecord(const LocalMapping& page, Record& result)
{
    const auto start = word(page, 0).load(std::memory_order_acquire);
    if (!start || start % 2) return false;
    Encoded encoded;
    for (std::size_t i = 0; i < encoded.size(); ++i)
        encoded[i] = word(page, i + 1).load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (word(page, 0).load(std::memory_order_relaxed) != start) return false;
    result = std::bit_cast<Record>(encoded);
    return true;
}
}

Discovery::Discovery(std::string hostKey, EndpointKind type, std::uint64_t liveId, MappingScope preferredScope)
    : family(std::move(hostKey)), kind(type), id(liveId), scope(preferredScope) {}

Discovery::~Discovery()
{
    if (slot != slotCount)
    {
        auto previous = id;
        word(directory, slot).compare_exchange_strong(previous, 0);
    }
}

std::string Discovery::recordName(std::uint64_t liveId) const
{
    return "v1-r-" + family + "-" + std::to_string(liveId);
}

std::string Discovery::audioName(std::uint64_t sendLiveId, std::uint64_t generation) const
{
    return "v2-a-" + family + "-" + std::to_string(sendLiveId) + "-" + std::to_string(generation);
}

bool Discovery::attachDirectory()
{
    if (!directory.memory().empty()) return true;
    if (family.empty() || family.size() > 72 || !id) return false;
    const auto name = "v1-d-" + family;
    auto attach = [&] {
        directory = LocalMapping::open(name, directoryBytes, scope);
        if (directory.memory().empty()) directory = LocalMapping::create(name, directoryBytes, scope);
        if (directory.memory().empty()) directory = LocalMapping::open(name, directoryBytes, scope);
    };
    attach();
    if (directory.memory().empty() && scope == MappingScope::session)
    {
        scope = MappingScope::module;
        attach();
    }
    return !directory.memory().empty();
}

bool Discovery::publish(const EndpointInfo& info, std::uint64_t now)
{
    if (!attachDirectory()) return false;
    if (own.memory().empty()) own = LocalMapping::create(recordName(id), pageBytes, scope);
    if (own.memory().empty()) return false;
    writeRecord(own, info, now);
    if (slot < slotCount && word(directory, slot).load() == id) return true;
    const auto first = kind == EndpointKind::send ? std::size_t{} : sendCount;
    const auto end = kind == EndpointKind::send ? sendCount : slotCount;
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        for (auto index = first; index < end; ++index)
        {
            Word empty = 0;
            if (word(directory, index).compare_exchange_strong(empty, id))
            {
                slot = index;
                return true;
            }
        }
        // A full table may contain registry slots from terminated instances.
        if (!attempt) find(kind, now);
    }
    slot = slotCount;
    return false;
}

std::vector<FoundEndpoint> Discovery::find(EndpointKind type, std::uint64_t now)
{
    std::vector<FoundEndpoint> found;
    if (!attachDirectory()) return found;
    const auto first = type == EndpointKind::send ? std::size_t{} : sendCount;
    const auto end = type == EndpointKind::send ? sendCount : slotCount;
    for (auto index = first; index < end; ++index)
    {
        const auto live = word(directory, index).load();
        auto& cached = watches[index];
        if (cached.id != live)
        {
            cached.page = live ? LocalMapping::open(recordName(live), pageBytes, scope) : LocalMapping{};
            cached.id = live;
        }
        if (!live) continue;
        Record snapshot {};
        if (!cached.page.memory().empty() && readRecord(cached.page, snapshot))
        {
            if (now <= snapshot.heartbeat || now - snapshot.heartbeat <= expiryMs)
            {
                EndpointInfo info{snapshot.projectId,snapshot.targetId,snapshot.ringToken,snapshot.connectedReceiver,
                    std::bit_cast<double>(snapshot.rateBits),static_cast<std::uint32_t>(snapshot.colour),
                    bool(snapshot.flags & 1),bool(snapshot.flags & 2),snapshot.name,snapshot.shownSends};
                info.name.back() = 0;
                if (word(directory, index).load() == live) found.push_back({live,type,info});
                continue;
            }
        }
        else if (!cached.page.memory().empty())
        {
            // A writer can be preempted or killed between its two sequence
            // updates. An inconsistent snapshot must not evict a live writer.
            const auto heartbeat = word(cached.page, 1 + offsetof(Record, heartbeat) / sizeof(Word)).load();
            if (now <= heartbeat || now - heartbeat <= expiryMs) continue;
        }
        auto expected = live;
        word(directory, index).compare_exchange_strong(expected, 0);
        cached = {};
    }
    return found;
}

const FoundEndpoint* Discovery::chooseReceiver(const std::vector<FoundEndpoint>& choices, std::uint64_t preferred)
{
    const FoundEndpoint* selected = nullptr;
    for (const auto& item : choices)
    {
        if (item.kind != EndpointKind::receiver || (preferred && item.info.projectId != preferred)) continue;
        // Stable tie-break for restored copies with the same project ID.
        if (!selected || (item.info.master && !selected->info.master)
            || (item.info.master == selected->info.master && item.liveId < selected->liveId)) selected = &item;
    }
    return selected;
}
}
