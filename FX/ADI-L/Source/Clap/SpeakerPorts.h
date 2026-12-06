#pragma once

#include <clap/ext/audio-ports-config.h>
#include <clap/ext/configurable-audio-ports.h>
#include <clap/ext/surround.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <optional>

namespace adil::clapPorts
{
using Channels = juce::AudioChannelSet;
using Layout = juce::AudioProcessor::BusesLayout;
using Order = std::array<uint8_t, 16>;

constexpr Order nativeOrder{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

struct Configuration
{
    clap_id id;
    const char* name;
    Channels channels;
};

inline const auto& configurations()
{
    // IDs are saved in host projects; keep them independent of menu position.
    static const std::array choices{
        Configuration{2, "Stereo", Channels::stereo()},
        Configuration{1, "Mono", Channels::mono()},
        Configuration{3, "LCR", Channels::createLCR()},
        Configuration{4, "Quad", Channels::quadraphonic()},
        Configuration{50, "5.0", Channels::create5point0()},
        Configuration{51, "5.1", Channels::create5point1()},
        Configuration{60, "6.0", Channels::create6point0()},
        Configuration{61, "6.1", Channels::create6point1()},
        Configuration{70, "7.0", Channels::create7point0()},
        Configuration{71, "7.1", Channels::create7point1()},
        Configuration{512, "5.1.2", Channels::create5point1point2()},
        Configuration{514, "5.1.4", Channels::create5point1point4()},
        Configuration{712, "7.1.2", Channels::create7point1point2()},
        Configuration{714, "7.1.4", Channels::create7point1point4()},
        Configuration{716, "7.1.6", Channels::create7point1point6()},
        Configuration{914, "9.1.4 ITU", Channels::create9point1point4ITU()},
        Configuration{916, "9.1.6 ITU", Channels::create9point1point6ITU()}};
    return choices;
}

inline const char* portType(const Channels& channels)
{
    if (channels == Channels::mono()) return CLAP_PORT_MONO;
    if (channels == Channels::stereo()) return CLAP_PORT_STEREO;
    return CLAP_PORT_SURROUND;
}

inline uint8_t speaker(const Channels& channels, int index)
{
    switch (channels.getTypeOfChannel(index))
    {
        case Channels::left: return CLAP_SURROUND_FL;
        case Channels::right: return CLAP_SURROUND_FR;
        case Channels::centre: return CLAP_SURROUND_FC;
        case Channels::LFE: return CLAP_SURROUND_LFE;
        case Channels::leftCentre: return CLAP_SURROUND_FLC;
        case Channels::rightCentre: return CLAP_SURROUND_FRC;
        case Channels::centreSurround: return CLAP_SURROUND_BC;
        case Channels::leftSurroundSide: return CLAP_SURROUND_SL;
        case Channels::rightSurroundSide: return CLAP_SURROUND_SR;
        case Channels::leftSurroundRear: return CLAP_SURROUND_BL;
        case Channels::rightSurroundRear: return CLAP_SURROUND_BR;
        case Channels::leftSurround:
            return static_cast<uint8_t>(channels == Channels::quadraphonic() || channels.getChannelIndexForType(Channels::leftSurroundSide) >= 0
                ? CLAP_SURROUND_BL : CLAP_SURROUND_SL);
        case Channels::rightSurround:
            return static_cast<uint8_t>(channels == Channels::quadraphonic() || channels.getChannelIndexForType(Channels::rightSurroundSide) >= 0
                ? CLAP_SURROUND_BR : CLAP_SURROUND_SR);
        case Channels::topFrontLeft: return CLAP_SURROUND_TFL;
        case Channels::topFrontRight: return CLAP_SURROUND_TFR;
        case Channels::topRearLeft: return CLAP_SURROUND_TBL;
        case Channels::topRearRight: return CLAP_SURROUND_TBR;
        case Channels::topSideLeft: return CLAP_SURROUND_TSL;
        case Channels::topSideRight: return CLAP_SURROUND_TSR;
        default: return 0xff;
    }
}

inline uint64_t speakerMask(const Channels& channels)
{
    uint64_t mask{};
    for (int i = 0; i < channels.size(); ++i)
    {
        const auto id = speaker(channels, i);
        if (id >= 64 || (mask & (uint64_t{1} << id)) != 0) return 0;
        mask |= uint64_t{1} << id;
    }
    return mask;
}

inline bool readInfo(const juce::AudioProcessor& processor, uint32_t index, bool input, clap_audio_port_info_t* info)
{
    if (!info || index >= static_cast<uint32_t>(processor.getBusCount(input))) return false;
    const auto* bus = processor.getBus(input, static_cast<int>(index));
    const auto& channels = bus->getCurrentLayout();
    *info = {};
    // Preserve the original wrapper's audio-port IDs and in-place pairs.
    info->id = (input ? 32768u : 1u) + index;
    info->flags = index == 0 ? static_cast<uint32_t>(CLAP_AUDIO_PORT_IS_MAIN) : 0u;
    info->in_place_pair = index == 0 ? (input ? 1u : 32768u) : CLAP_INVALID_ID;
    info->channel_count = static_cast<uint32_t>(channels.size());
    info->port_type = portType(channels);
    std::snprintf(info->name, sizeof(info->name), "%s", bus->getName().toRawUTF8());
    return true;
}

inline bool readConfiguration(uint32_t index, clap_audio_ports_config_t* info)
{
    const auto& choices = configurations();
    if (!info || index >= choices.size()) return false;
    const auto& choice = choices[index];
    *info = {};
    info->id = choice.id;
    std::snprintf(info->name, sizeof(info->name), "%s", choice.name);
    info->input_port_count = 2;
    info->output_port_count = 1;
    info->has_main_input = info->has_main_output = true;
    info->main_input_channel_count = info->main_output_channel_count = static_cast<uint32_t>(choice.channels.size());
    info->main_input_port_type = info->main_output_port_type = portType(choice.channels);
    return true;
}

inline bool select(juce::AudioProcessor& processor, clap_id id)
{
    for (const auto& choice : configurations())
        if (choice.id == id)
        {
            auto layout = processor.getBusesLayout();
            layout.getChannelSet(true, 0) = layout.getChannelSet(true, 1) = layout.getChannelSet(false, 0) = choice.channels;
            return processor.setBusesLayout(layout);
        }
    return false;
}

inline std::optional<Order> matchOrder(const Channels& channels, const clap_audio_port_configuration_request_t& request)
{
    if (request.channel_count != static_cast<uint32_t>(channels.size()) || !request.port_type
        || std::strcmp(portType(channels), request.port_type) != 0) return {};
    auto order = nativeOrder;
    if (channels.size() <= 2) return order;
    const auto* map = static_cast<const uint8_t*>(request.port_details);
    if (!map) return {};
    const auto* end = map + channels.size();
    for (int i = 0; i < channels.size(); ++i)
    {
        const auto* position = std::find(map, end, speaker(channels, i));
        if (position == end) return {};
        order[static_cast<std::size_t>(i)] = static_cast<uint8_t>(position - map);
    }
    return order;
}

struct Selection
{
    Layout layout;
    Order order;
};

inline std::optional<Selection> requested(const juce::AudioProcessor& processor, const Order& current,
                                      const clap_audio_port_configuration_request_t* requests, uint32_t count)
{
    if (count > 3 || (count != 0 && !requests)) return {};
    auto layout = processor.getBusesLayout();
    std::array<bool, 3> seen{};
    std::array<Order, 3> orders{current, current, current};
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto& request = requests[i];
        if (request.port_index >= (request.is_input ? 2u : 1u)) return {};
        const auto port = request.is_input ? request.port_index : 2u;
        if (seen[port]) return {};
        seen[port] = true;
        const auto& choices = configurations();
        bool accepted = false;
        for (const auto& choice : choices)
        {
            if (const auto order = matchOrder(choice.channels, request))
            {
                layout.getChannelSet(request.is_input, static_cast<int>(request.port_index)) = choice.channels;
                orders[port] = *order;
                accepted = true;
                break;
            }
        }
        if (!accepted) return {};
    }
    if (layout.getMainInputChannelSet() != layout.getMainOutputChannelSet()
        || layout.getMainInputChannelSet() != layout.getChannelSet(true, 1)
        || orders[0] != orders[1] || orders[0] != orders[2]) return {};
    return Selection{std::move(layout), orders[0]};
}
}
