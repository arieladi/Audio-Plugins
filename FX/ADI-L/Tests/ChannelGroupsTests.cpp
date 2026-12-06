#include "../Source/Dsp/ChannelGroups.h"
#include <iostream>
#include <stdexcept>

namespace
{
using Channels = juce::AudioChannelSet;

void requireGrouping(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

const adil::ChannelGroup& groupFor(const std::vector<adil::ChannelGroup>& groups,
                                 const Channels& layout, Channels::ChannelType type)
{
    const auto index = layout.getChannelIndexForType(type);
    requireGrouping(index >= 0, "Test speaker is absent");
    return groups.at(static_cast<std::size_t>(index));
}

void requirePair(const std::vector<adil::ChannelGroup>& groups, const Channels& layout,
                 Channels::ChannelType left, Channels::ChannelType right)
{
    const auto& first = groupFor(groups, layout, left);
    const auto& second = groupFor(groups, layout, right);
    requireGrouping(first.pair == second.pair && first.shared && second.shared, "A standard pair must share its group");
    requireGrouping(first.stereoPair && second.stereoPair, "A physical pair must retain stereo processing");
}

void testStandardLayouts()
{
    const std::array layouts{Channels::mono(), Channels::stereo(), Channels::create5point1(),
                            Channels::create7point1(), Channels::create9point1point6(), Channels::create9point1point6ITU()};
    for (const auto& layout : layouts)
        for (const auto centerLink : {false, true})
            for (const auto lfeLink : {false, true})
            {
                const auto result = adil::classifyChannelGroups(layout, centerLink, lfeLink);
                requireGrouping(result.has_value() && result->size() == static_cast<std::size_t>(layout.size()), "Standard layout must classify");
                const auto& groups = *result;
                if (layout == Channels::mono())
                {
                    requireGrouping(groups.front().pair == 0 && !groups.front().shared, "Mono has no linking peers");
                    requireGrouping(!groups.front().stereoPair, "Mono must retain singleton processing");
                    continue;
                }
                requirePair(groups, layout, Channels::left, Channels::right);
                for (int channel = 0; channel < layout.size(); ++channel)
                {
                    const auto type = layout.getTypeOfChannel(channel);
                    const auto singleton = type == Channels::centre || type == Channels::centreSurround || type == Channels::LFE;
                    requireGrouping(groups[static_cast<std::size_t>(channel)].stereoPair != singleton,
                                    "Every surround and height pair must retain its physical role for all link settings");
                }
                if (layout.getChannelIndexForType(Channels::centre) >= 0)
                {
                    const auto& center = groupFor(groups, layout, Channels::centre);
                    const auto& front = groupFor(groups, layout, Channels::left);
                    requireGrouping((center.pair == front.pair) == centerLink && center.shared == centerLink, "Center inclusion must affect front and global groups");
                    requireGrouping(!center.stereoPair, "Center linking must not change its physical singleton role");
                }
                if (layout.getChannelIndexForType(Channels::LFE) >= 0)
                {
                    const auto& lfe = groupFor(groups, layout, Channels::LFE);
                    requireGrouping(lfe.shared == lfeLink, "LFE inclusion must affect global group");
                    requireGrouping(!lfe.stereoPair, "LFE linking must not change its physical singleton role");
                    for (int channel = 0; channel < layout.size(); ++channel)
                        if (layout.getTypeOfChannel(channel) != Channels::LFE)
                            requireGrouping(lfe.pair != groups[static_cast<std::size_t>(channel)].pair, "LFE must never enter a speaker pair");
                }
            }

    for (const auto& layout : {Channels::create9point1point6(), Channels::create9point1point6ITU()})
    {
        const auto groups = *adil::classifyChannelGroups(layout, false, false);
        requirePair(groups, layout, Channels::topFrontLeft, Channels::topFrontRight);
        requirePair(groups, layout, Channels::topRearLeft, Channels::topRearRight);
        requirePair(groups, layout, Channels::topSideLeft, Channels::topSideRight);
        requireGrouping(groupFor(groups, layout, Channels::topFrontLeft).pair != groupFor(groups, layout, Channels::topRearLeft).pair,
                        "Height rows must retain separate pair groups");
        requireGrouping(groupFor(groups, layout, Channels::topSideLeft).pair != groupFor(groups, layout, Channels::left).pair,
                        "Height and front must retain separate pair groups");
        if (layout.getChannelIndexForType(Channels::wideLeft) >= 0)
            requirePair(groups, layout, Channels::wideLeft, Channels::wideRight);
        else
            requirePair(groups, layout, Channels::leftCentre, Channels::rightCentre);
    }
}

void testSurroundCenter()
{
    for (const auto& layout : {Channels::create6point1(), Channels::hexagonal()})
    {
        const auto excluded = adil::classifyChannelGroups(layout, false, false);
        const auto included = adil::classifyChannelGroups(layout, true, false);
        requireGrouping(excluded.has_value() && included.has_value(), "Surround-center layouts must classify");
        const auto surroundLeft = layout.getChannelIndexForType(Channels::leftSurround) >= 0 ? Channels::leftSurround : Channels::leftSurroundRear;
        const auto& disabledCenter = groupFor(*excluded, layout, Channels::centreSurround);
        const auto& enabledCenter = groupFor(*included, layout, Channels::centreSurround);
        requireGrouping(!disabledCenter.shared && disabledCenter.pair != groupFor(*excluded, layout, surroundLeft).pair,
                        "Excluded surround center must remain independent");
        requireGrouping(enabledCenter.shared && enabledCenter.pair == groupFor(*included, layout, surroundLeft).pair,
                        "Included surround center must join its surround pair");
        requireGrouping(!disabledCenter.stereoPair && !enabledCenter.stereoPair,
                        "Surround center must remain a physical singleton when linked");
    }
}

void testUnsupportedLayouts()
{
    requireGrouping(!adil::classifyChannelGroups(Channels::disabled(), false, false), "Empty layout must be rejected");
    requireGrouping(!adil::classifyChannelGroups(Channels::discreteChannels(2), false, false), "Untyped channels must be rejected");
    requireGrouping(!adil::classifyChannelGroups(Channels::ambisonic(1), false, false), "Ambisonic channels must be rejected");
    auto unsupported = Channels::stereo();
    unsupported.addChannel(Channels::topMiddle);
    requireGrouping(!adil::classifyChannelGroups(unsupported, true, true), "Unmapped speakers must be rejected");
    auto incomplete = Channels::stereo();
    incomplete.addChannel(Channels::topFrontLeft);
    requireGrouping(!adil::classifyChannelGroups(incomplete, false, false), "Incomplete pairs must be rejected");
    auto bassOnly = Channels::disabled();
    bassOnly.addChannel(Channels::LFE);
    requireGrouping(!adil::classifyChannelGroups(bassOnly, false, true), "Unsupported isolated speaker layout must be rejected");
}
}

void runChannelGroupsTests()
{
    testStandardLayouts();
    testSurroundCenter();
    testUnsupportedLayouts();
    std::cout << "PASS speaker pairing, center/LFE flags, height layouts and unsupported-layout rejection\n";
}
