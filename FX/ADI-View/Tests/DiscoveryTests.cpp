#include "../Source/Discovery.h"
#include "../Source/HostFamily.h"
#include "../Source/LayerTransport.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace adi::view;

namespace
{
void check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

EndpointInfo example(std::uint64_t project)
{
    EndpointInfo info;
    info.projectId = project;
    info.targetId = 45;
    info.rate = 768000;
    info.colour = 0xffea261c;
    info.available = true;
    info.shownSends[15] = 76;
    constexpr std::string_view name = "Lead vocal";
    std::copy(name.begin(),name.end(),info.name.begin());
    return info;
}

void checkCapacity(const std::string& host)
{
    Discovery reader(host,EndpointKind::receiver,1001);
    Discovery otherHost(host + "-other",EndpointKind::receiver,1002);
    std::vector<std::unique_ptr<Discovery>> sends;
    for (std::size_t i = 0; i != Discovery::sendCount; ++i)
    {
        auto send = std::make_unique<Discovery>(host,EndpointKind::send,i+1);
        check(send->publish(example(i+100),100), "send refused before capacity");
        sends.push_back(std::move(send));
    }
    check(reader.find(EndpointKind::send,150).size() == Discovery::sendCount, "incomplete directory");
    check(otherHost.find(EndpointKind::send,150).empty(), "crossed host boundary");
    Discovery extra(host,EndpointKind::send,999);
    check(!extra.publish(example(999),200), "live send evicted");
    sends[6].reset();
    check(extra.publish(example(999),202), "slot not returned on close");
    for (std::size_t i = 1; i < sends.size(); ++i)
        if (sends[i]) check(sends[i]->publish(example(i+100),2050),"heartbeat failed");
    check(extra.publish(example(999),2050),"new send heartbeat failed");
    check(reader.find(EndpointKind::send,2101).size() == Discovery::sendCount-1, "expired peer still visible");
    Discovery replacement(host,EndpointKind::send,777);
    check(replacement.publish(example(777),2102),"could not reclaim expired slot");
    check(!sends.front()->publish(example(100),2103),"resumed peer overwrote its successor");
    sends.front().reset();
    auto after = reader.find(EndpointKind::send,2104);
    check(after.size() == Discovery::sendCount && std::any_of(after.begin(),after.end(),
        [](const auto& v){ return v.liveId == 777 && v.info.projectId == 777; }), "old destructor removed new peer");
}

void checkSelection(const std::string& host, MappingScope scope)
{
    Discovery send(host,EndpointKind::send,808,scope), receiver(host,EndpointKind::receiver,1,scope),
        master(host,EndpointKind::receiver,5,scope);
    auto info = example(45);
    check(receiver.publish(info,100),"could not publish receiver");
    info.projectId = 65; info.master = true;
    check(master.publish(info,100),"could not publish master");
    const auto found = send.find(EndpointKind::receiver,100);
    const auto* automatic = Discovery::chooseReceiver(found,0);
    const auto* selected = Discovery::chooseReceiver(found,45);
    check(automatic && automatic->info.projectId == 65 && selected && selected->info.projectId == 45,
          "selection or master priority failed");
    check(!Discovery::chooseReceiver(found,999), "overrode an absent saved target");
    check(automatic->info.shownSends[15] == 76, "lost visible source selection");
}

void checkTransport(const std::string& host, MappingScope scope)
{
    SendTransport send(host,501,scope);
    LayerTransport receiver(host,601,scope), alternate(host,602,scope);
    EndpointInfo input = example(25), display = example(45), other = example(55);
    std::uint64_t tick = 200;
    input.targetId = display.projectId;
    const std::array<float,4> left{1,2,3,4}, right{-4,-3,-2,-1};
    AudioStamp stamp{12,-3,400,true,true,true,true,0,false,143.5,-4.0};
    for (const double rate : {44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.})
    {
        input.rate = display.rate = other.rate = rate;
        display.shownSends.fill(0);
        display.available = true;
        other.shownSends[0] = input.projectId;
        receiver.refresh(display,++tick);
        alternate.refresh(other,++tick);
        check(send.refresh(input,++tick) == LinkState::connected && !send.hasListener(), "allocated a hidden source");
        check(!send.write(rate,stamp,left,right), "copied a hidden track");
        display.shownSends[0] = input.projectId;
        receiver.refresh(display,++tick);
        check(send.refresh(input,++tick) == LinkState::sending, "visible track unavailable");
        const auto sends = receiver.refresh(display,++tick);
        check(sends.size()==1 && sends[0].info.connectedReceiver==601, "wrong destination");
        alternate.refresh(other,++tick);
        check(!send.write(rate+1,stamp,left,right), "accepted a block after sample rate changed");
        check(send.write(rate,stamp,left,right), "lost first visible block");
        int total = 0;
        const auto observe = [&](std::uint64_t peer, const AudioStamp& s, std::uint64_t seq, AudioParts l, AudioParts r)
        {
            ++total;
            check(peer==501 && s.tempo==143.5 && s.songSample==-3 && s.playing && seq==1
                && std::equal(left.begin(),left.end(),l.first.begin(),l.first.end())
                && std::equal(right.begin(),right.end(),r.first.begin(),r.first.end()), "wrong payload");
        };
        alternate.read(observe);
        check(!total,"a second receiver stole the selected track");
        receiver.read(observe);
        check(total==1,"missing audio");
        display.available = false;
        receiver.refresh(display,++tick);
        check(!send.write(rate,stamp,left,right), "copied after the reader closed");
        check(send.refresh(input,++tick)==LinkState::connected && !send.hasListener(), "kept hidden storage");
        input.rate = rate+1;
        check(send.refresh(input,++tick)==LinkState::wrongRate,"did not identify incompatible clock");
    }
    check(send.refresh(input,tick+Discovery::expiryMs+1)==LinkState::waiting,"expired master stayed connected");
}
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 1)
        {
            const std::array<ProcessIdentity,4> workers{{
                {123,100,400,"BitwigPluginHost-X64-SSE41.exe"},{100,99,300,"Bitwig Studio Engine.exe"},
                {99,4,200,"Bitwig Studio.exe"},{4,1,1,"explorer.exe"}}};
            check(selectHostFamily(workers)=="99-200","sandbox lost its host");
            auto second = workers;
            second[1].parent = second[2].pid = 999;
            check(selectHostFamily(second)=="999-200","two DAWs share a directory");
            second[1].born=800;
            check(selectHostFamily(second)=="123-400","accepted a recycled PID");
            second=workers;
            second[2].executable="other helper";
            check(selectHostFamily(second)=="123-400","joined an unverified process family");
            check(!currentHostFamily().empty(),"no native host identity");
            const std::array<ProcessIdentity,1> inHost{{{55,1,456,"D:/DAW/Ableton Live 12 Suite.exe"}}};
            check(selectHostFamily(inHost)=="55-456","in-process host failed");
            const auto host = "test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            checkCapacity(host);
            checkSelection(host, MappingScope::session);
            checkSelection(host, MappingScope::module);
            checkTransport(host, MappingScope::session);
            checkTransport(host, MappingScope::module);
        }
        else if (argc == 3)
        {
            const std::string_view command(argv[1]);
            Discovery endpoint(argv[2],command == "send" ? EndpointKind::send : EndpointKind::receiver,
                               command == "send" ? 111u : 112u);
            if (command == "send")
            {
                check(endpoint.publish(example(3344),100),"publish failed");
                std::cout << "ready" << std::endl;
                std::cin.get();
            }
            else
            {
                check(command == "watch","unknown command");
                const auto found = endpoint.find(EndpointKind::send,100);
                check(found.size()==1 && found[0].info.projectId==3344 && found[0].info.targetId==45 &&
                      found[0].info.rate==768000 && std::string_view(found[0].info.name.data())=="Lead vocal",
                      "wrong cross-process metadata");
                std::cout << "ready" << std::endl;
                std::cin.get();
                check(endpoint.find(EndpointKind::send,2500).empty(),"terminated peer stayed visible");
            }
        }
        else throw std::runtime_error("wrong arguments");
        return 0;
    }
    catch(const std::exception& e){ std::cerr << e.what() << '\n'; return 1; }
}
