#include "../Source/SendRing.h"
#include "../Source/LocalMapping.h"
#include <array>
#include <iostream>
#include <stdexcept>
#include <new>
#include <string_view>
#include <thread>
#include <vector>


using namespace adi::view;

namespace
{
void check(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

struct AlignedFree
{
    void operator()(std::byte* p) const { ::operator delete(p, std::align_val_t(SendRing::alignment)); }
};

struct TestMemory
{
    explicit TestMemory(double rate) : bytes(SendRing::bytesFor(rate)),
        data(static_cast<std::byte*>(::operator new(bytes, std::align_val_t(SendRing::alignment))))
    {
        check(SendRing::initialise(span(), rate), "initialisation failed");
    }
    std::span<std::byte> span() { return {data.get(), bytes}; }
    std::size_t bytes;
    std::unique_ptr<std::byte, AlignedFree> data;
};

void checkRate(double rate)
{
    TestMemory memory(rate);
    SendRing send(memory.span()), receive(memory.span());
    check(send.valid() && receive.rate() == rate, "rate was lost");
    check(!SendRing(memory.span().subspan(1)).valid(), "accepted misaligned header");
    check(!SendRing(memory.span().first(memory.bytes - 1)).valid(), "accepted truncated audio");
    std::array<float, 257> a{}, b{};
    for (int i = 0; i < 257; ++i) { a[i] = i * .03125f; b[i] = -a[i] - .25f; }
    AudioStamp stamp{17, -78, 1900, true, true, true, true, 0, false, 143.5, -4.0};
    check(!send.publish(stamp, a, b), "hidden viewer copied a block");
    receive.listen(true);
    const auto count = static_cast<int>(rate / 257) + 2;
    bool wrapped = false;
    std::uint64_t expected = 0;
    for (int i = 0; i < count; ++i)
    {
        const bool mono = i % 3 == 1;
        check(send.publish(stamp, a, mono ? std::span<const float>{} : std::span<const float>{b}), "write rejected");
        check(receive.read([&](const AudioStamp& info, std::uint64_t sequence, AudioParts l, AudioParts r)
        {
            check(info.songSample == stamp.songSample && info.monotonicNanos == stamp.monotonicNanos
                && info.transportEpoch == 17 && info.hasSongSample && sequence == ++expected, "wrong timestamp/sequence");
            check(info.playing && info.hasBarPosition && info.hasTempo && info.tempo == 143.5
                && info.barStartPpq == -4.0, "lost host transport metadata");
            check(l.first.size() + l.second.size() == a.size(), "dropped left samples");
            check(r.first.size() + r.second.size() == (mono ? 0 : b.size()), "wrong channel count");
            for (std::size_t k = 0; k < a.size(); ++k)
            {
                const auto get = [k](AudioParts ch){ return k < ch.first.size() ? ch.first[k] : ch.second[k-ch.first.size()]; };
                check(get(l) == a[k] && (mono || get(r) == b[k]), "audio changed at wrap");
            }
            wrapped |= !l.second.empty();
        }), "reader missed a block");
        stamp.songSample += 257;
        stamp.monotonicNanos += 240000;
    }
    check(wrapped, "test did not cross a buffer boundary");
    // Hold the oldest record while filling the ring. All old samples must
    // remain intact, and the next accepted packet must report the missed write.
    check(send.publish(stamp, a, b), "first held record failed");
    std::uint64_t accepted = 1;
    check(receive.read([&](const AudioStamp&, std::uint64_t, AudioParts l, AudioParts)
    {
        while (send.publish(stamp, b, a)) ++accepted;
        check(l.first.front() == a.front(), "writer overwrote a borrowed span");
    }), "no held record");
    while (receive.read([](const auto&, auto, auto, auto){})) {}
    check(send.publish(stamp, a, b), "writer did not recover");
    check(receive.read([&](const auto&, auto sequence, auto, auto)
    {
        check(sequence == expected + accepted + 2, "overrun was hidden from the viewer");
    }), "missing recovery block");
    check(send.publish(stamp, a), "failed preparing stale epoch");
    receive.listen(false);
    check(!send.publish(stamp, a), "disabled source published");
    receive.listen(true);
    check(!receive.read([](const auto&, auto, auto, auto){}), "old history survived reconnect");
    check(send.publish(stamp, a) && receive.read([](const auto&, auto, auto, auto){}), "reconnect failed");
}

void checkOneSampleCallbacks(double rate)
{
    TestMemory memory(rate);
    SendRing send(memory.span()), receive(memory.span());
    receive.listen(true);
    const auto fullFrames = static_cast<std::uint64_t>(std::ceil(rate * 0.5));
    AudioStamp stamp{5, 1000, 500, true, true, false, false, 0, false, 120.0, 0.0};
    float sampleL = 0.0f, sampleR = 0.0f;
    for (std::uint64_t i = 0; i < fullFrames; ++i)
    {
        sampleL = static_cast<float>((i % 1024) * 0.0005);
        sampleR = -sampleL;
        stamp.songSample = static_cast<std::int64_t>(1000 + i);
        check(send.publish(stamp, std::span<const float>(&sampleL, 1), std::span<const float>(&sampleR, 1)),
              "1-sample callback exhausted packet headers before audio capacity");
    }
    // The ring is now genuinely full of half a second of audio frames.
    check(!send.publish(stamp, std::span<const float>(&sampleL, 1), std::span<const float>(&sampleR, 1)),
          "1-sample publish succeeded past half-second frame capacity");

    std::uint64_t readCount = 0;
    while (receive.read([&](const AudioStamp& info, std::uint64_t sequence, AudioParts l, AudioParts r)
    {
        const float expectedL = static_cast<float>((readCount % 1024) * 0.0005);
        check(sequence == readCount + 1, "1-sample sequence mismatch");
        check(info.songSample == static_cast<std::int64_t>(1000 + readCount), "1-sample songSample mismatch");
        check(l.first.size() + l.second.size() == 1 && r.first.size() + r.second.size() == 1,
              "1-sample length mismatch");
        const float gotL = !l.first.empty() ? l.first[0] : l.second[0];
        const float gotR = !r.first.empty() ? r.first[0] : r.second[0];
        check(gotL == expectedL && gotR == -expectedL, "1-sample audio mismatch");
        ++readCount;
    })) {}
    check(readCount == fullFrames, "reader did not recover all 1-sample packets");
}

void checkConcurrent()
{
    TestMemory memory(48000);
    SendRing send(memory.span()), recv(memory.span());
    recv.listen(true);
    std::atomic<bool> done{false};
    std::thread writer([&]{
        std::array<float,127> x{};
        for (int i = 1; i <= 30000; ++i)
        {
            x.fill(static_cast<float>(i));
            send.publish({12,i*127,0,true},x);
        }
        done.store(true,std::memory_order_release);
    });
    bool valid = true;
    std::uint64_t last = 0;
    auto inspect = [&](const AudioStamp& stamp, std::uint64_t sequence, AudioParts l, AudioParts)
    {
        valid &= sequence > last && std::uint64_t(stamp.songSample) == sequence*127u;
        for (auto part : {l.first,l.second})
            for (float v : part) valid &= v == static_cast<float>(sequence);
        last = sequence;
    };
    while (!done.load(std::memory_order_acquire)) recv.read(inspect);
    writer.join();
    while (recv.read(inspect)) {}
    check(valid && last > 0, "concurrent publication was torn");
}

int namedMapping(const char* command, const char* name)
{
    // The parent test owns the mapping. Each command runs in another process.
    const double rate = 768000;
    const auto size = SendRing::bytesFor(rate);
    if (std::string_view(command) == "owner")
    {
        auto mapping = LocalMapping::create(name,size);
        check(mapping.memory().size() == size, "mapping creation failed");
        check(LocalMapping::create(name,size).memory().empty(), "existing mapping was re-created");
        std::cout << "ready" << std::endl;
        std::cin.get();
        return 0;
    }
    auto mapping = LocalMapping::open(name,size);
    auto bytes = mapping.memory();
    check(bytes.size() == size, "mapping attach failed");
    if (std::string_view(command) == "init")
    {
        check(SendRing::initialise(bytes, rate), "IPC init failed");
        SendRing(bytes).listen(true);
    }
    else if (std::string_view(command) == "send")
    {
        std::array<float,257> left{},right{};
        left[85] = .375f; right[143] = -.75f;
        check(SendRing(bytes).publish({99, -123456789, 777, true},left,right), "IPC publish failed");
    }
    else
    {
        check(std::string_view(command) == "read", "bad helper command");
        check(SendRing(bytes).read([](const AudioStamp& stamp, auto seq, AudioParts l, AudioParts r){
            check(seq == 1 && stamp.songSample == -123456789 && stamp.transportEpoch == 99
                && stamp.monotonicNanos == 777 && stamp.hasSongSample, "IPC metadata failed");
            check(l.first.size() == 257 && r.first.size() == 257 && l.first[85] == .375f
                && r.first[143] == -.75f && l.first[143] == 0.f, "IPC audio failed");
        }), "IPC read failed");
    }
    return 0;
}
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 3) return namedMapping(argv[1], argv[2]);
        for (const double rate : {44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.})
        {
            checkRate(rate);
            checkOneSampleCallbacks(rate);
        }
        check(SendRing::bytesFor(0) == 0 && SendRing::bytesFor(NAN) == 0, "invalid size accepted");
        checkConcurrent();
        std::cout << SendRing::bytesFor(768000) << '\n';
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
