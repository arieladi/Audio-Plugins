#include "DisplayRange.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void requireDisplayRange(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

float settleDisplayRange(adiq::AutomaticDisplayRange& range, float magnitude, int frames = 240)
{
    for (int frame = 0; frame < frames; ++frame) range.advance(magnitude, 1.0 / 60.0);
    return range.displayed();
}
}

void runADIQDisplayRangeTests()
{
    for (const auto sign : { -1.0f, 1.0f })
    {
        adiq::AutomaticDisplayRange range;
        requireDisplayRange(range.displayed() == 12.0f && range.target() == 12.0f,
            "The reactive display must start at twelve decibels");
        for (const auto magnitude : { 0.0f, 3.0f, 6.0f, 11.99f, 12.0f })
            requireDisplayRange(range.advance(sign * magnitude, 1.0 / 60.0) == 12.0f,
                "Values within either signed twelve-decibel boundary must retain the base scale");
        const auto firstFrame = range.advance(sign * 13.0f, 1.0 / 60.0);
        requireDisplayRange(firstFrame > 12.0f && firstFrame < range.target()
            && std::abs(range.target() - 13.08f) < 0.00001f,
            "A small excursion must begin a smooth proportional expansion, not jump to thirty");
        const auto secondFrame = range.advance(sign * 13.0f, 1.0 / 60.0);
        requireDisplayRange(secondFrame > firstFrame && secondFrame < range.target(),
            "Repeated frames must approach the required range monotonically without overshoot");
        const auto settledRange = settleDisplayRange(range, sign * 13.0f);
        requireDisplayRange(std::abs(settledRange - 13.08f) < 0.00001f,
            "A settled thirteen-decibel band must use an intermediate range");
        range.resetHistory();
        const auto inwardFrame = range.advance(sign * 6.0f, 1.0 / 60.0);
        requireDisplayRange(inwardFrame < settledRange && inwardFrame > 12.0f && range.target() == 12.0f,
            "Ending a gesture must not prevent a smooth return to the base scale");
        requireDisplayRange(settleDisplayRange(range, sign * 6.0f) == 12.0f,
            "A new gesture or click must never make an expanded scale permanent");
        const auto spike = range.advance(sign * 30.0f, 1.0 / 60.0);
        requireDisplayRange(spike > 12.0f && spike < 16.0f && range.target() == 30.0f,
            "A one-frame extreme value must animate rather than immediately consume the full range");
        range.resetHistory();
        requireDisplayRange(range.advance(0.0f, 1.0 / 60.0) < spike,
            "The next frame after a transient must immediately begin returning without a drag");
        requireDisplayRange(settleDisplayRange(range, 0.0f) == 12.0f,
            "Deleting or disabling the last outlier must restore the base range");
        requireDisplayRange(settleDisplayRange(range, sign * 1000.0f) == 30.0f,
            "Out-of-range values must remain bounded at thirty decibels");
        requireDisplayRange(settleDisplayRange(range, 0.0f) == 12.0f,
            "A sustained extreme followed by silence must not leave a sticky thirty-decibel range");
    }

    for (const auto framesPerSecond : { 30, 60, 120, 144 })
    {
        adiq::AutomaticDisplayRange whole;
        adiq::AutomaticDisplayRange partitioned;
        whole.advance(24.0f, 1.0);
        for (int frame = 0; frame < framesPerSecond; ++frame)
            partitioned.advance(24.0f, 1.0 / framesPerSecond);
        requireDisplayRange(std::abs(whole.displayed() - partitioned.displayed()) < 0.0002f,
            "Expansion must be time-based rather than dependent on display refresh rate");
        whole.advance(0.0f, 1.0);
        for (int frame = 0; frame < framesPerSecond; ++frame)
            partitioned.advance(0.0f, 1.0 / framesPerSecond);
        requireDisplayRange(std::abs(whole.displayed() - partitioned.displayed()) < 0.0002f,
            "Contraction must be time-based rather than dependent on display refresh rate");
    }

    adiq::AutomaticDisplayRange range;
    range.advance(30.0f, 0.0);
    requireDisplayRange(range.target() == 30.0f && range.displayed() == 12.0f,
        "Updating the target without elapsed time must not move the display");
    const auto invalid = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();
    for (const auto invalidMagnitude : { invalid, infinity, -infinity })
        requireDisplayRange(range.advance(invalidMagnitude, 1.0) == 12.0f && range.target() == 30.0f,
            "A nonfinite magnitude must leave the entire animation state unchanged");
    for (const auto invalidTime : { -1.0, static_cast<double>(invalid), static_cast<double>(infinity) })
        requireDisplayRange(range.advance(0.0f, invalidTime) == 12.0f && range.target() == 30.0f,
            "Invalid elapsed time must leave the entire animation state unchanged");
    range.reset(invalid);
    requireDisplayRange(range.target() == 30.0f && range.displayed() == 12.0f,
        "An invalid reset must not corrupt a valid animation");
    range.reset(100.0f);
    requireDisplayRange(range.target() == 30.0f && range.displayed() == 30.0f,
        "Reset must clamp upper bounds consistently");
    range.reset(3.0f);
    requireDisplayRange(range.target() == 12.0f && range.displayed() == 12.0f,
        "The reactive scale must never reset below its twelve-decibel base");

    requireDisplayRange(adiq::displayRangePeak(6.0f, -24.0f, false) == 6.0f
        && adiq::displayRangePeak(6.0f, -24.0f, true) == 24.0f,
        "Only enabled dynamics may contribute their endpoint to the visible range requirement");
    requireDisplayRange(adiq::displayRangePeak(invalid, -6.0f, true) == 6.0f
        && adiq::displayRangePeak(6.0f, invalid, true) == 6.0f,
        "A nonfinite endpoint must not discard another valid visible value");
    const auto initialGain = -13.3f;
    const auto gestureRange = 12.0f;
    range.advance(initialGain, 0.1);
    const auto continuedGain = initialGain - gestureRange / 240.0f;
    requireDisplayRange(range.displayed() > 12.0f
        && std::abs(continuedGain - initialGain + 0.05f) < 0.00001f,
        "Ongoing drags must retain their initial gain-per-pixel sensitivity during animation");
    std::cout << "Reactive display range animation, restoration and refresh-rate contracts passed\n";
}
