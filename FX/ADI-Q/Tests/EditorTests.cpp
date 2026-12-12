#include "PluginEditor.h"
#include "PresetStore.h"
#include "OutputInteraction.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename Type, typename Predicate>
Type* find(juce::Component& component, Predicate predicate)
{
    if (auto* candidate = dynamic_cast<Type*>(&component)) if (predicate(*candidate)) return candidate;
    for (auto* child : component.getChildren()) if (auto* candidate = find<Type>(*child, predicate)) return candidate;
    return nullptr;
}

float value(ADIQAudioProcessor& processor, const juce::String& identifier)
{
    auto* parameter = processor.parameters.getParameter(identifier);
    require(parameter != nullptr, "Missing parameter");
    return parameter->convertFrom0to1(parameter->getValue());
}

juce::MouseEvent event(juce::Component& component, juce::Point<float> position, juce::Point<float> start,
                        int modifiers = 0, bool dragged = false, int clicks = 1, juce::int64 timestamp = 0)
{
    const auto now = timestamp == 0 ? juce::Time::getCurrentTime() : juce::Time(timestamp);
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(modifiers | juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, start, now, clicks, dragged };
}

struct GestureListener final : juce::AudioProcessorParameter::Listener
{
    explicit GestureListener(juce::RangedAudioParameter& target) : parameter(target) { parameter.addListener(this); }
    ~GestureListener() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool starting) override
    {
        if (starting) { ++begins; ++depth; }
        else { ++ends; --depth; }
        require(depth >= 0 && depth <= 1, "Output host gestures must never overlap or end twice");
    }
    juce::RangedAudioParameter& parameter;
    int begins = 0, ends = 0, depth = 0;
};

void testOutputInteractionMath()
{
    require(std::abs(adiq::outputDragGainPerPixel(12.5, false) * 0.8 - 0.0206) < 0.0002,
        "A slow drag event must retain its measured sensitivity");
    require(std::abs(adiq::outputDragGainPerPixel(25.0, false) * 0.8 - 0.0316) < 0.0002,
        "A moderate drag event must retain its measured sensitivity");
    require(std::abs(adiq::outputDragGainPerPixel(50.0, false) * 0.8 - 0.0447) < 0.0002,
        "Fast drag events must saturate before level scaling");
    double previousSensitivity = 0.0;
    for (int speed = 0; speed <= 200; ++speed)
    {
        const auto sensitivity = adiq::outputDragGainPerPixel(static_cast<double>(speed), false);
        require(sensitivity >= previousSensitivity && sensitivity <= 0.056,
            "Output sensitivity must increase monotonically to its bounded fast-drag rate");
        require(adiq::outputDragGainPerPixel(speed, true) == 0.012,
            "Fine output sensitivity must remain exactly 0.012 dB per logical pixel");
        require(sensitivity == adiq::outputDragGainPerPixel(-speed, false),
            "Output drag sensitivity must be direction-symmetric");
        previousSensitivity = sensitivity;
    }
    const adiq::OutputLevelCurve levelCurve;
    require(adiq::outputLevelBandWidth == 2.4, "Production output acceleration must use the measured level boundaries");
    const std::array<std::pair<double, double>, 7> bands {{
        { 0.0, 1.0 }, { 2.0, 1.0 }, { 3.0, 2.0 }, { 6.0, 2.0 },
        { 9.0, 3.0 }, { 12.0, 3.0 }, { 24.0, 4.5 }
    }};
    for (const auto& [level, factor] : bands)
        for (const double sign : { -1.0, 1.0 })
        {
            const adiq::OutputWheelAcceleration wheel;
            require(std::abs(wheel.change(sign * level, 1.0f, 500.0, false) - 0.048 * factor) < 1.0e-10,
                "A fresh output wheel notch must depend on current level, symmetrically");
            require(std::abs(wheel.change(sign * level, -1.0f, 500.0, false) + 0.048 * factor) < 1.0e-10,
                "Reversing a notch inside a level band must preserve its magnitude");
            require(std::abs(wheel.change(sign * level, 1.0f, 500.0, true) - 7.0 / 1500.0 * factor) < 1.0e-12,
                "Fine wheel input must apply the measured first-notch base and current level factor");
            require(std::abs(wheel.change(sign * level, -1.0f, 500.0, true) + 7.0 / 1500.0 * factor) < 1.0e-12,
                "A reversed fine wheel notch must preserve its magnitude at either sign of level");
            adiq::OutputDragAcceleration drag;
            require(drag.change(sign * level, 9.0, 100.0, false) == 0.0,
                "A new drag must consume its dead zone before applying level scaling");
            require(std::abs(drag.change(sign * level, 1.0, 20.0, false) - 0.056 * factor) < 1.0e-10,
                "A drag starting away from zero must use the current level band immediately");
            require(std::abs(drag.change(sign * level, -1.0, 20.0, true) + 0.012 * factor) < 1.0e-12,
                "Shift drag must retain its base rate and apply the same level bands as coarse dragging");
        }
    struct LevelBoundary
    {
        double level, lowerFactor, higherFactor;
    };
    const std::array<LevelBoundary, 3> boundaries {{ { 2.4, 1.0, 2.0 }, { 7.2, 2.0, 3.0 }, { 14.4, 3.0, 4.5 } }};
    for (const auto boundary : boundaries)
        for (const double sign : { -1.0, 1.0 })
        {
            const auto level = sign * (boundary.level - 0.02);
            const auto forward = levelCurve.change(level, sign * 0.08);
            const auto reverse = levelCurve.change(level + forward, -sign * 0.08);
            const auto crossingExpected = sign * (0.02 + (0.08 - 0.02 / boundary.lowerFactor) * boundary.higherFactor);
            require(std::abs(forward - crossingExpected) < 1.0e-12,
                "A step crossing a measured boundary must integrate its exact adjacent sensitivities");
            require(std::abs(forward + reverse) < 1.0e-12,
                "A crossing step must integrate the level bands continuously and reverse without a discontinuity");
            require(std::abs(levelCurve.change(sign * (boundary.level - 0.0001), sign * 0.00001)
                - sign * 0.00001 * boundary.lowerFactor) < 1.0e-12,
                "Sensitivity immediately below a measured boundary must use the lower band");
            require(std::abs(levelCurve.change(sign * (boundary.level + 0.0001), sign * 0.00001)
                - sign * 0.00001 * boundary.higherFactor) < 1.0e-12,
                "Sensitivity immediately above a measured boundary must use the higher band");
            const adiq::OutputWheelAcceleration wheel;
            const auto fineBase = 7.0 / 1500.0;
            const auto fineOffset = 0.4 * fineBase * boundary.lowerFactor;
            const auto fineStart = sign * (boundary.level - fineOffset);
            const auto fineExpected = sign * (fineOffset + 0.6 * fineBase * boundary.higherFactor);
            const auto fineChange = wheel.change(fineStart, static_cast<float>(sign), 500.0, true);
            require(std::abs(fineChange - fineExpected) < 1.0e-12,
                "A fine wheel notch crossing a level edge must integrate both bands before returning a change");
            require(std::abs(fineChange + wheel.change(fineStart + fineChange,
                static_cast<float>(-sign), 500.0, true)) < 1.0e-12,
                "Reversing a fine wheel crossing must return to its exact initial level");
            adiq::OutputDragAcceleration fineDrag;
            const auto dragStart = sign * (boundary.level - 0.004 * boundary.lowerFactor);
            require(fineDrag.change(dragStart, sign * 9.0, 100.0, true) == 0.0,
                "Fine dragging must consume its original dead zone even when starting next to an edge");
            const auto dragChange = fineDrag.change(dragStart, sign, 20.0, true);
            require(std::abs(dragChange - sign * (0.004 * boundary.lowerFactor + 0.008 * boundary.higherFactor)) < 1.0e-12,
                "Fine drag crossings must integrate the same level curve without quantizing pixel movement");
            require(std::abs(dragChange + fineDrag.change(dragStart + dragChange, -sign, 20.0, true)) < 1.0e-12,
                "Fine drag reversal must retrace a boundary without a second dead zone");
        }
    require(std::abs(levelCurve.change(2.35, 0.10) - 0.15) < 1.0e-12,
        "A notch crossing 2.4 dB must split its movement between the adjacent level bands");
    require(levelCurve.change(0.0, std::numeric_limits<double>::quiet_NaN()) == 0.0,
        "Nonfinite output movement must not corrupt level calculations");

    struct FineNotchPair
    {
        double level, up, down;
    };
    const std::array<FineNotchPair, 15> fineNotches {{
        { 0.0, 0.00466, -0.00467 }, { 2.0, 0.00467, -0.00466 },
        { 3.0, 0.00934, -0.00933 }, { 6.0, 0.00934, -0.00933 },
        { 9.0, 0.014, -0.014 }, { 12.0, 0.014, -0.014 },
        { 18.0, 0.021, -0.021 }, { 24.0, 0.021, -0.021 },
        { -2.0, 0.00467, -0.00467 }, { -3.0, 0.00933, -0.00933 },
        { -6.0, 0.00933, -0.00933 }, { -9.0, 0.014, -0.014 },
        { -12.0, 0.014, -0.014 }, { -18.0, 0.021, -0.021 },
        { -23.45812, 0.02212, -0.01988 }
    }};
    for (const auto& notch : fineNotches)
    {
        const adiq::OutputWheelAcceleration wheel;
        const auto span = wheel.change(notch.level, 1.0f, 500.0, true)
            - wheel.change(notch.level, -1.0f, 500.0, true);
        require(std::abs(span - (notch.up - notch.down)) < 1.0e-5,
            "Fine-notch signed spans must fit the recorded band sweep independent of a shared initial-readback offset");
        if (notch.level != -23.45812)
        {
            require(std::abs(wheel.change(notch.level, 1.0f, 500.0, true) - notch.up) < 1.0e-5
                && std::abs(wheel.change(notch.level, -1.0f, 500.0, true) - notch.down) < 1.0e-5,
                "Fresh fine notches must match both recorded directions to the exported parameter resolution");
        }
    }
    for (const double sign : { -1.0, 1.0 })
    {
        adiq::OutputDragAcceleration toggleDrag;
        auto toggledLevel = sign * 12.0;
        require(toggleDrag.change(toggledLevel, sign * 9.0, 100.0, false) == 0.0,
            "A coarse-to-fine gesture must consume only one initial dead zone");
        toggledLevel += toggleDrag.change(toggledLevel, sign * 2.0, 20.0, false);
        require(std::abs(toggledLevel - sign * 12.336) < 1.0e-12,
            "The coarse segment must retain the unchanged base drag law at a nonzero level");
        require(toggleDrag.change(toggledLevel, 0.0, 20.0, true) == 0.0,
            "Enabling Shift while stationary must neither jump nor restart the gesture");
        toggledLevel += toggleDrag.change(toggledLevel, sign * 4.0, 20.0, true);
        require(std::abs(toggledLevel - sign * 12.480) < 1.0e-12,
            "Shift must immediately use the same current level factor with its fine pixel rate");
        toggledLevel += toggleDrag.change(toggledLevel, sign, 20.0, false);
        require(std::abs(toggledLevel - sign * 12.648) < 1.0e-12,
            "Releasing Shift must resume coarse sensitivity without a stale fine anchor");
        toggledLevel += toggleDrag.change(toggledLevel, -sign * 4.0, 20.0, true);
        require(std::abs(toggledLevel - sign * 12.504) < 1.0e-12,
            "Fine direction reversal must not inherit the coarse segment's acceleration or dead zone");
    }

    const std::array<std::pair<double, double>, 30> measuredNotches {{
        { 2.25, 0.048 },
        { 2.50, 0.096 },
        { 2.75, 0.097 },
        { -2.25, 0.048 },
        { -2.50, 0.096 },
        { -2.75, 0.097 },
        { 6.50, 0.096 },
        { 7.00, 0.096 },
        { 7.50, 0.144 },
        { 8.00, 0.144 },
        { 8.50, 0.144 },
        { -6.50, 0.096 },
        { -7.00, 0.096 },
        { -7.50, 0.144 },
        { -8.00, 0.144 },
        { -8.50, 0.144 },
        { 13.00, 0.144 },
        { 14.00, 0.144 },
        { 15.00, 0.216 },
        { 16.00, 0.215 },
        { 17.00, 0.217 },
        { -13.00, 0.144 },
        { -14.00, 0.144 },
        { -15.00, 0.216 },
        { -16.00, 0.217 },
        { -17.00, 0.215 },
        { 20.00, 0.217 },
        { 24.00, 0.216 },
        { 27.00, 0.216 },
        { 35.00, 0.217 }
    }};
    double notchMaximumError = 0.0, notchSquaredError = 0.0;
    for (const auto& [level, measured] : measuredNotches)
    {
        const adiq::OutputWheelAcceleration wheel;
        const auto error = wheel.change(level, 1.0f, 500.0, false) - measured;
        require(std::abs(error) < 0.00101,
            "Production first-notch sensitivity must fit the recorded positive and negative threshold sweep");
        notchMaximumError = std::max(notchMaximumError, std::abs(error));
        notchSquaredError += error * error;
    }
    std::cout << "Production output threshold residual: max=" << notchMaximumError
              << " dB, RMS=" << std::sqrt(notchSquaredError / static_cast<double>(measuredNotches.size())) << " dB\n";

    struct WheelTrace
    {
        std::vector<double> times;
        double measuredTotal;
        double historicalRoundedTotal;
        bool fine;
        int reverseIndex;
    };
    const std::vector<WheelTrace> traces {
        { { 0.000, 499.918, 1009.126, 1499.968, 2000.014, 2503.823, 3005.926, 3506.856, 4004.692, 4502.214, 5002.784, 5506.117 }, 0.577, 0.577351164, false, -1 },
        { { 0.000, 204.693, 407.008, 610.582, 800.216, 1012.088, 1200.094, 1403.602, 1608.964, 1800.421, 2001.897, 2203.816 }, 1.367, 1.367393155, false, -1 },
        { { 0.000, 111.128, 206.984, 299.984, 410.364, 503.468, 599.955, 705.250, 800.067, 908.299, 1002.639, 1112.261 }, 2.945, 2.844963206, false, -1 },
        { { 0.000, 79.928, 171.970, 251.169, 328.626, 405.443, 482.457, 561.673, 641.008, 720.935, 800.141, 879.908 }, 4.317, 4.211216258, false, -1 },
        { { 0.000, 60.808, 122.144, 185.416, 249.448, 311.919, 360.007, 423.839, 487.840, 549.704, 600.038, 660.270 }, 6.559, 6.471131687, false, -1 },
        { { 0.000, 50.013, 110.443, 156.954, 203.841, 249.996, 311.401, 359.285, 406.184, 453.160, 500.004, 549.943 }, 8.948, 8.641539354, false, -1 },
        { { 0.000, 111.226, 203.105, 312.377, 406.067, 501.598, 611.384, 704.479, 799.988, 909.833, 1004.804, 1099.805 }, 0.270, 0.270353753, true, -1 },
        { { 0.000, 61.664, 109.491, 156.504, 202.062, 250.057, 310.242, 357.156, 403.475, 450.578, 500.052, 559.348 }, 0.530, 0.530422957, true, -1 },
        { { 0.000, 61.266, 108.587, 155.647, 202.690, 250.674, 300.003, 361.380 }, 4.285, 4.189579006, false, -1 },
        { { 0.000, 501.086, 1004.175, 1503.353, 2006.944, 2505.506, 3001.922, 3504.078, 4006.991, 4506.846, 5008.401, 5501.677 }, 0.577, 0.577232263, false, -1 },
        { { 0.000, 200.009, 401.591, 604.496, 808.043, 1011.052, 1202.398, 1405.475, 1608.224, 1810.556, 1999.956, 2199.943 }, 1.369, 1.368787695, false, -1 },
        { { 0.000, 109.793, 203.711, 300.011, 406.484, 499.895, 610.527, 704.163, 800.010, 909.459, 1003.764, 1112.440 }, 2.940, 2.843908902, false, -1 },
        { { 0.000, 80.055, 160.144, 250.651, 328.524, 405.960, 484.815, 564.121, 642.208, 722.152, 800.366, 879.888 }, 4.315, 4.207911141, false, -1 },
        { { 0.000, 63.279, 126.881, 190.251, 239.991, 301.981, 365.485, 428.260, 490.642, 539.978, 600.624, 660.984 }, 6.563, 6.455605135, false, -1 },
        { { 0.000, 49.997, 111.329, 159.206, 206.164, 253.330, 300.920, 350.079, 410.069, 456.901, 502.161, 550.043 }, 8.942, 8.631360646, false, -1 },
        { { 0.000, 62.102, 109.776, 155.661, 203.693, 250.020, 299.977, 379.702, 436.702, 483.591, 530.930, 579.682, 639.354, 686.521 }, -0.184, -0.185169380, false, 7 }
    };
    double fixtureMaximumError = 0.0, fixtureSquaredError = 0.0;
    for (const auto& trace : traces)
    {
        const adiq::OutputWheelAcceleration wheel;
        const adiq::OutputWheelAcceleration historicalRoundedWheel(2.5);
        double level = 0.0, historicalLevel = 0.0;
        for (size_t index = 0; index < trace.times.size(); ++index)
        {
            const auto elapsed = index == 0 ? 500.0 : trace.times[index] - trace.times[index - 1];
            const auto direction = trace.reverseIndex >= 0 && static_cast<int>(index) >= trace.reverseIndex ? -1.0f : 1.0f;
            level += wheel.change(level, direction, elapsed, trace.fine);
            historicalLevel += trace.fine ? 2.4 * direction / std::clamp(elapsed, 10.0, 500.0)
                : historicalRoundedWheel.change(historicalLevel, direction, elapsed, false);
        }
        require(std::abs(historicalLevel - trace.historicalRoundedTotal) < 1.0e-6,
            "The historical rounded-boundary and unquantized fine-wheel models must retain their explicit regression totals");
        const auto error = level - trace.measuredTotal;
        require(std::abs(error) < 0.025,
            "Production output wheel acceleration must fit the measured fractional-timestamp trajectories");
        fixtureMaximumError = std::max(fixtureMaximumError, std::abs(error));
        fixtureSquaredError += error * error;
    }
    std::cout << "Production output wheel fixture residual: max=" << fixtureMaximumError
              << " dB, RMS=" << std::sqrt(fixtureSquaredError / static_cast<double>(traces.size())) << " dB\n";
    struct FreshTrace
    {
        std::array<double, 11> gaps;
        float direction;
        double measuredTotal;
    };
    const std::array<FreshTrace, 8> fresh {{
        { { 100.2, 100.1, 99.9, 99.9, 100.1, 100.0, 100.0, 99.8, 100.2, 99.8, 100.8 }, 1.0f, 2.967 },
        { { 100.0, 100.0, 100.0, 100.1, 100.1, 99.8, 100.0, 100.0, 100.4, 100.0, 99.9 }, -1.0f, -2.971 },
        { { 80.0, 80.3, 80.0, 79.6, 80.0, 80.0, 80.2, 79.9, 80.0, 80.0, 80.0 }, 1.0f, 4.288 },
        { { 79.9, 80.0, 80.6, 79.3, 80.2, 80.0, 79.9, 80.0, 79.9, 80.1, 80.2 }, -1.0f, -4.288 },
        { { 60.0, 60.1, 59.9, 60.2, 60.0, 59.9, 60.0, 60.2, 59.7, 60.0, 60.0 }, 1.0f, 6.496 },
        { { 59.9, 60.4, 59.9, 60.0, 59.8, 60.0, 59.9, 60.0, 60.0, 60.0, 60.0 }, -1.0f, -6.496 },
        { { 49.9, 50.0, 50.3, 49.6, 50.1, 49.9, 49.9, 50.1, 49.9, 50.0, 50.2 }, 1.0f, 8.784 },
        { { 50.0, 50.0, 50.0, 49.9, 50.0, 50.0, 50.0, 50.0, 50.0, 50.0, 50.5 }, -1.0f, -8.754 }
    }};
    double freshMaximumError = 0.0, freshSquaredError = 0.0;
    for (const auto& trace : fresh)
    {
        const adiq::OutputWheelAcceleration wheel;
        double level = wheel.change(0.0, trace.direction, 500.0, false);
        double mirrored = -level;
        for (const auto gap : trace.gaps)
        {
            level += wheel.change(level, trace.direction, gap, false);
            mirrored += wheel.change(mirrored, -trace.direction, gap, false);
        }
        require(std::abs(level - trace.measuredTotal) < 0.025,
            "Fresh high-resolution positive and negative bursts must fit the measured totals");
        require(std::abs(level + mirrored) < 1.0e-12,
            "Identical input timing must never create a direction-dependent output burst");
        const auto error = level - trace.measuredTotal;
        freshMaximumError = std::max(freshMaximumError, std::abs(error));
        freshSquaredError += error * error;
    }
    std::cout << "Production output fresh-burst residual: max=" << freshMaximumError
              << " dB, RMS=" << std::sqrt(freshSquaredError / static_cast<double>(fresh.size())) << " dB\n";
    const adiq::OutputWheelAcceleration wheel;
    const std::array<double, 11> unevenDownGaps { 50.1, 49.9, 60.6, 39.5, 70.3, 37.8, 42.0, 50.8, 54.0, 45.2, 49.9 };
    double unevenDown = wheel.change(0.0, -1.0f, 500.0, false);
    double unevenUp = -unevenDown;
    for (const auto gap : unevenDownGaps)
    {
        unevenDown += wheel.change(unevenDown, -1.0f, gap, false);
        unevenUp += wheel.change(unevenUp, 1.0f, gap, false);
    }
    require(std::abs(unevenDown + 9.264607131) < 1.0e-6 && std::abs(unevenDown + unevenUp) < 1.0e-12,
        "An uneven down-burst must follow its actual high-resolution timing and mirror an identical up-burst");
    require(std::abs(wheel.change(12.0, 1.0f, 1000.0, false) - 0.144) < 1.0e-12,
        "An idle gap must reset rate acceleration without losing current-level sensitivity");
    require(std::abs(wheel.change(0.0, 1.0f, 50.125, false) - 24.0 / 50.125) < 1.0e-12,
        "Fractional handling intervals must not be rounded to a message tick");
    require(std::abs(wheel.change(0.0, 1.0f, 500.0, true) - 7.0 / 1500.0) < 1.0e-12
        && std::abs(wheel.change(0.0, 1.0f, 100.0, true) - 0.024) < 1.0e-12
        && std::abs(wheel.change(0.0, 1.0f, 50.0, true) - 0.048) < 1.0e-12,
        "Fine notch rate quantization must correct the idle notch without shrinking accelerated bursts by a fixed ratio");
    for (const float fraction : { -1.001f, -1.0f, -0.999f, -0.25f, -0.0001f,
                                  0.0001f, 0.25f, 0.999f, 1.0f, 1.001f })
        require(std::abs(wheel.change(12.0, fraction, 500.0, true)
            - static_cast<double>(fraction) * 0.014) < 1.0e-12,
            "Fine fractional wheel input must scale continuously across one detent without a quantization dead zone");
    require(wheel.change(0.0, 1.0f, std::numeric_limits<double>::quiet_NaN(), false) == 0.0,
        "Nonfinite wheel timing must not change gain");

    const std::array<int, 5> fastIntervals { 16, 32, 16, 32, 16 };
    const std::array<double, 3> startLevels { -12.0, 0.0, 12.0 };
    const std::array<double, 3> measuredChanges { 9.032, 4.948, 15.480 };
    const std::array<double, 3> analyticDragChanges { 9.093, 5.093, 15.65925 };
    for (size_t start = 0; start < startLevels.size(); ++start)
    {
        adiq::OutputDragAcceleration drag;
        adiq::OutputDragAcceleration historicalRoundedDrag(2.5);
        double level = startLevels[start];
        double historicalLevel = level;
        for (int movement = 0; movement < 106; ++movement)
        {
            level += drag.change(level, 0.8, fastIntervals[static_cast<size_t>(movement) % fastIntervals.size()], false);
            historicalLevel += historicalRoundedDrag.change(historicalLevel, 0.8,
                fastIntervals[static_cast<size_t>(movement) % fastIntervals.size()], false);
        }
        require(std::abs(level - startLevels[start] - analyticDragChanges[start]) < 1.0e-9,
            "Production drag acceleration must follow the exact new-band oracle for this synthetic event schedule");
        require(std::abs(historicalLevel - startLevels[start] - measuredChanges[start]) < 0.25,
            "The historical rounded-band approximation must retain its previous synthetic-schedule regression");
    }
    const std::array<double, 3> inferredBaseChanges { 3.750, 3.731, 3.7625 };
    const std::array<double, 3> counterfactualDragChanges { 9.100, 5.062, 15.73125 };
    double dragMaximumError = 0.0, dragSquaredError = 0.0;
    for (size_t start = 0; start < startLevels.size(); ++start)
    {
        const auto predicted = levelCurve.change(startLevels[start], inferredBaseChanges[start]);
        require(std::abs(predicted - counterfactualDragChanges[start]) < 1.0e-9,
            "The measured-band curve must transform the retained base drag movement analytically");
        const auto error = predicted - measuredChanges[start];
        dragMaximumError = std::max(dragMaximumError, std::abs(error));
        dragSquaredError += error * error;
    }
    std::cout << "Counterfactual output drag residual (inferred old base movement, not a live retest): max="
              << dragMaximumError << " dB, RMS="
              << std::sqrt(dragSquaredError / static_cast<double>(startLevels.size())) << " dB\n";
    adiq::OutputDragAcceleration drag;
    double level = 0.0;
    for (int movement = 0; movement < 213; ++movement)
        level += drag.change(level, 0.8, fastIntervals[static_cast<size_t>(movement) % fastIntervals.size()], false);
    require(std::abs(level - 17.87625) < 1.0e-9,
        "Sustained production dragging must follow the exact new-band oracle without double acceleration");
    drag.reset();
    const std::array<int, 6> moderateIntervals { 16, 32, 16, 48, 16, 32 };
    const std::array<double, 3> measuredSegments { 1.153, 0.412, 2.320 };
    const std::array<double, 3> analyticSegments { 1.177833333333333, 0.4128, 2.386366666666667 };
    level = 0.0;
    for (size_t segment = 0; segment < measuredSegments.size(); ++segment)
    {
        const auto before = level;
        for (int movement = 0; movement < 43; ++movement)
            level += drag.change(level, 0.8, moderateIntervals[static_cast<size_t>(movement) % moderateIntervals.size()], segment == 1);
        require(std::abs(level - before - measuredSegments[segment]) < 0.08,
            "The synthetic Shift schedule must retain its measured segment approximation without jumps");
        require(std::abs(level - before - analyticSegments[segment]) < 1.0e-9,
            "Production Shift toggling must follow the exact new-band segment oracle");
        require(drag.change(level, 0.0, 16.0, segment != 1) == 0.0,
            "A modifier change without movement must not jump the value");
    }
    drag.reset();
    level = 0.0;
    for (int movement = 0; movement < 57; ++movement)
        level += drag.change(level, 0.8, moderateIntervals[static_cast<size_t>(movement) % moderateIntervals.size()], false);
    require(std::abs(level - 1.660) < 0.08, "The forward half of a reversal must follow the measured trajectory");
    for (int movement = 0; movement < 57; ++movement)
        level += drag.change(level, -0.8, moderateIntervals[static_cast<size_t>(movement) % moderateIntervals.size()], false);
    require(std::abs(level + 0.333) < 0.10,
        "A reverse drag must pass the original value without a reapplied dead zone");
    drag.reset();
    require(drag.change(0.0, 9.0, 100.0, true) == 0.0, "The initial output dead zone must not change gain");
    require(std::abs(drag.change(0.0, 1.0, 16.0, true) - 0.012) < 1.0e-12,
        "Fine drag must retain exactly 0.012 dB per logical pixel");
    require(std::abs(drag.change(0.012, -10.0, 160.0, true) + 0.120) < 1.0e-12,
        "Returning across the initial position must not reapply the drag dead zone");
    drag.reset();
    require(drag.change(0.0, std::numeric_limits<double>::quiet_NaN(), 16.0, false) == 0.0,
        "Invalid drag input must not corrupt interaction state");
    level = 0.0;
    for (int movement = 0; movement < 2000; ++movement)
    {
        const auto increment = drag.change(level, 0.8, 1.0, false);
        require(std::isfinite(increment) && increment >= 0.0 && increment <= 0.2016001,
            "Drag acceleration must remain finite and bounded at 4.5 times the base increment");
        level += increment;
    }
}

juce::Point<float> point(juce::Component& graph, float frequency, float gain)
{
    const auto plot = graph.getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const float halfHeight = std::floor(plot.getHeight() * 0.4f);
    return { plot.getX() + std::log(frequency / 10.0f) / std::log(3000.0f) * plot.getWidth(),
             plot.getY() + halfHeight - gain / 12.0f * halfHeight };
}

juce::Point<float> nodePoint(juce::Component& graph, ADIQAudioProcessor& processor, int index)
{
    const auto suffix = juce::String(index);
    const int shape = static_cast<int>(value(processor, "filter_type" + suffix));
    float displayGain = value(processor, "gain" + suffix);
    if (shape == 1 || shape == 3) displayGain *= 0.5f;
    else if (shape == 2 || shape == 4)
    {
        const auto fractional = value(processor, "slope" + suffix);
        const auto slope = fractional >= 0.0f ? fractional : 6.0f * static_cast<float>(
            zlp::POrder::kOrderArray[static_cast<size_t>(value(processor, "order" + suffix))]);
        displayGain = slope > 6.0f && slope <= 96.0f
            ? 30.0f * std::log(value(processor, "q" + suffix)) / std::log(40.0f) : 0.0f;
    }
    else if (shape == 5 || shape == 6 || shape == 9) displayGain = 0.0f;
    return point(graph, value(processor, "freq" + suffix), displayGain);
}

void click(juce::Component& graph, juce::Point<float> position, int modifiers = 0)
{
    graph.mouseDown(event(graph, position, position, modifiers));
    graph.mouseUp(event(graph, position, position, modifiers));
}

void button(juce::Component& editor, const juce::String& text)
{
    auto* found = find<juce::TextButton>(editor, [&text](const auto& candidate) { return candidate.getButtonText() == text; });
    require(found != nullptr && found->onClick != nullptr, "Missing button action");
    found->onClick();
}

void writeEdgeSnapshots(const juce::File& destination)
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        processor->setRateAndBufferSizeDetails(sampleRate, 256);
        processor->prepareToPlay(sampleRate, 256);
        const auto set = [&](const juce::String& identifier, float physical)
        {
            auto* parameter = processor->parameters.getParameter(identifier);
            require(parameter != nullptr, "Snapshot parameter is missing");
            parameter->setValueNotifyingHost(parameter->convertTo0to1(physical));
        };
        set("filter_status0", 2.0f);
        set("gain0", 7.01f);
        set("q0", 3.04f);
        for (const auto shape : { 0, 3, 2, 4, 5 })
        {
            set("filter_type0", static_cast<float>(shape));
            const auto frequency = shape == 0 ? 19170.0f : shape == 3 ? 9840.0f : shape == 2 ? 15100.0f : 15.0f;
            set("freq0", frequency);
            auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
            editor->setSize(1100, 740);
            auto* graph = find<juce::Component>(*editor, [](const auto& candidate) { return candidate.getName() == "EQ graph"; });
            require(graph != nullptr, "Edge snapshot graph is missing");
            click(*graph, nodePoint(*graph, *processor, 0));
            const auto file = destination.getSiblingFile(destination.getFileNameWithoutExtension()
                + "-edge-" + juce::String(static_cast<int>(sampleRate)) + "-shape-" + juce::String(shape) + ".png");
            auto stream = file.createOutputStream();
            require(stream != nullptr && stream->setPosition(0) && stream->truncate().wasOk(), "Edge snapshot file failure");
            juce::PNGImageFormat format;
            require(format.writeImageToStream(editor->createComponentSnapshot(editor->getLocalBounds()), *stream),
                "Edge snapshot encoding failure");
        }
        processor->releaseResources();
    }
}
}

void runADIQEditorTests()
{
    testOutputInteractionMath();
    require(adiq::boundedDisplayGain(6.0f, 8.0f, 100.0f, 0.0f) == 6.0f, "Stale dynamic telemetry must stay inside current positive gain bounds");
    require(adiq::boundedDisplayGain(-6.0f, -8.0f, 100.0f, 0.0f) == -6.0f, "Stale dynamic telemetry must stay inside current negative gain bounds");
    require(adiq::boundedDisplayGain(6.0f, 8.0f, -100.0f, 0.0f) == -6.0f, "Negative gain scale must reverse bounds safely");
    require(adiq::boundedDisplayGain(20.0f, 30.0f, 200.0f, 0.0f) == 30.0f, "Display gain scaling must use engine clipping limits");
    require(adiq::boundedDisplayGain(6.0f, 8.0f, 100.0f, 7.0f) == 7.0f, "Valid dynamic telemetry must remain unchanged");
    require(adiq::boundedDisplayGain(6.0f, 8.0f, 100.0f, std::numeric_limits<float>::quiet_NaN()) == 6.0f, "Nonfinite telemetry must fall back to base gain");
    auto ownedProcessor = std::make_unique<ADIQAudioProcessor>();
    auto& processor = *ownedProcessor;
    processor.setRateAndBufferSizeDetails(48000.0, 256);
    processor.prepareToPlay(48000.0, 256);
    double outputWheelTime = 0.0;
    const auto outputWheelClock = [&outputWheelTime] { return outputWheelTime; };
    auto editor = std::make_unique<ADIQAudioProcessorEditor>(processor, outputWheelClock);
    auto* graph = find<juce::Component>(*editor, [](const auto& candidate) { return candidate.getName() == "EQ graph"; });
    require(graph != nullptr, "Graph is missing");
    const auto start = point(*graph, 1000, 3);
    graph->mouseDoubleClick(event(*graph, start, start, 0, false, 2));
    require(value(processor, "filter_status0") == 2, "Double-click must create a band");
    require(std::abs(value(processor, "freq0") - 1000) < 0.3f, "Created frequency must follow logarithmic graph");
    require(std::abs(value(processor, "gain0") - 3) < 0.02f, "Created gain must follow graph");
    require(processor.history.canUndo(), "Creation must be undoable");

    auto destination = point(*graph, 2000, 6);
    graph->mouseDown(event(*graph, start, start));
    graph->mouseDrag(event(*graph, destination, start, 0, true));
    graph->mouseUp(event(*graph, destination, start, 0, true));
    require(std::abs(value(processor, "freq0") - 2000) < 0.5f, "Drag must change frequency");
    require(std::abs(value(processor, "gain0") - 6) < 0.02f, "Drag must change gain");
    require(processor.history.undo(), "Drag undo must exist");
    require(std::abs(value(processor, "freq0") - 1000) < 0.3f, "Drag undo must restore frequency");
    require(std::abs(value(processor, "gain0") - 3) < 0.02f, "Drag undo must restore gain");
    require(processor.history.redo(), "Drag redo must exist");

    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 0.1f;
    const auto initialQ = value(processor, "q0");
    graph->mouseWheelMove(event(*graph, destination, destination), wheel);
    require(value(processor, "q0") < initialQ, "Upward wheel must decrease positive-bell Q");
    require(processor.history.undo(), "Wheel must be undoable");
    require(std::abs(value(processor, "q0") - initialQ) < 0.001f, "Wheel undo must restore Q");

    click(*graph, destination, juce::ModifierKeys::altModifier);
    require(value(processor, "filter_status0") == 1, "Alt-click must bypass");
    click(*graph, destination, juce::ModifierKeys::altModifier);
    require(value(processor, "filter_status0") == 2, "Alt-click must reactivate");
    click(*graph, destination, juce::ModifierKeys::altModifier | juce::ModifierKeys::commandModifier);
    require(value(processor, "filter_type0") == 1, "Ctrl Alt click must cycle shape");
    destination = nodePoint(*graph, processor, 0);
    click(*graph, destination, juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier);
    require(value(processor, "order0") == 2, "Alt Shift click must cycle slope");

    const auto targetBefore = value(processor, "target_gain0");
    graph->mouseWheelMove(event(*graph, destination, destination, juce::ModifierKeys::altModifier), wheel);
    require(value(processor, "dynamic_on0") == 0, "Alt-wheel must not enable dynamics");
    require(value(processor, "target_gain0") > targetBefore, "Alt-wheel must increase range");

    const auto second = point(*graph, 400, -3);
    graph->mouseDoubleClick(event(*graph, second, second, 0, false, 2));
    require(value(processor, "filter_status1") == 2, "Second band missing");
    click(*graph, destination, juce::ModifierKeys::commandModifier);
    graph->mouseDown(event(*graph, destination, destination));
    const auto grouped = destination + juce::Point<float>(25, -12);
    graph->mouseDrag(event(*graph, grouped, destination, 0, true));
    graph->mouseUp(event(*graph, grouped, destination, 0, true));
    require(value(processor, "freq0") > 2000 && value(processor, "freq1") > 400, "Multi-band drag must adjust both frequencies");
    editor->keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
    require(value(processor, "filter_status0") == 0 && value(processor, "filter_status1") == 0, "Delete must remove selected bands");
    require(processor.history.undo(), "Grouped delete must be undoable");
    require(value(processor, "filter_status0") == 2 && value(processor, "filter_status1") == 2, "Grouped delete undo must restore both bands");

    const auto firstAgain = nodePoint(*graph, processor, 0);
    click(*graph, firstAgain);
    auto* frequency = find<juce::Slider>(*editor, [](const auto& candidate) { return candidate.getTitle() == "Frequency"; });
    require(frequency != nullptr, "Numeric frequency control is missing");
    require(std::abs(frequency->valueFromTextFunction("2k") - 2000.0) < 0.1, "Frequency must accept k suffix");
    require(std::abs(frequency->valueFromTextFunction("A4") - 440.0) < 0.1, "Frequency must accept note names");
    frequency->setValue(440.0, juce::sendNotificationSync);
    require(std::abs(value(processor, "freq0") - 440.0f) < 0.2f, "Numeric frequency must notify parameter");
    const auto beforeFine = value(processor, "gain0");
    const auto fineStart = nodePoint(*graph, processor, 0);
    graph->mouseDown(event(*graph, fineStart, fineStart, juce::ModifierKeys::shiftModifier));
    graph->mouseDrag(event(*graph, fineStart + juce::Point<float>(0, -40), fineStart, juce::ModifierKeys::shiftModifier, true));
    graph->mouseUp(event(*graph, fineStart + juce::Point<float>(0, -40), fineStart, juce::ModifierKeys::shiftModifier, true));
    require(value(processor, "gain0") > beforeFine && value(processor, "gain0") - beforeFine < 0.5f, "Shift drag must fine-tune");

    button(*editor, "A > B");
    const float saved = value(processor, "freq0");
    frequency->setValue(800.0, juce::sendNotificationSync);
    button(*editor, "A / B");
    require(std::abs(value(processor, "freq0") - saved) < 0.2f, "A/B must restore copied settings");
    button(*editor, "B / A");
    require(std::abs(value(processor, "freq0") - 800.0f) < 0.2f, "A/B must preserve alternate edits");

    const auto spectralPoint = point(*graph, 5000.0f, -3.0f);
    graph->mouseDoubleClick(event(*graph, spectralPoint, spectralPoint,
        juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier, false, 2));
    require(value(processor, "spectral_on2") == 1 && value(processor, "dynamic_on2") == 1,
        "Alt Shift double click must create a spectral band");
    button(*editor, "Spectral");
    require(value(processor, "spectral_on2") == 0, "Spectral button must toggle selected band");
    require(processor.history.undo() && value(processor, "spectral_on2") == 1,
        "Spectral toggle must undo as one gesture");
    button(*editor, "Dynamic");
    require(value(processor, "spectral_on2") == 1 && value(processor, "dynamic_on2") == 0,
        "The dynamics button must change only its independent flag");
    require(processor.history.undo() && value(processor, "spectral_on2") == 1 && value(processor, "dynamic_on2") == 1,
        "Undo must restore dynamics without changing spectral mode");
    button(*editor, "Polarity");
    require(value(processor, "total_phase_flip") == 1, "Output polarity must be directly accessible");
    require(processor.history.undo() && value(processor, "total_phase_flip") == 0, "Output polarity must undo");
    button(*editor, "Auto");
    require(value(processor, "total_auto_gain") == 1, "Output auto gain must be directly accessible");
    require(processor.history.undo() && value(processor, "total_auto_gain") == 0, "Output auto gain must undo");
    button(*editor, "More");
    auto* closeDetails = find<juce::TextButton>(*editor, [](const auto& candidate) { return candidate.getButtonText() == "Close"; });
    require(closeDetails != nullptr && closeDetails->getParentComponent()->getHeight() <= 180,
        "Band details must use the compact bottom dock");
    require(closeDetails->getParentComponent()->getY() > editor->getHeight() / 2,
        "Band details must leave the upper graph unobstructed");
    button(*editor, "More");
    const auto cutPoint = point(*graph, 11.0f, -9.0f);
    graph->mouseDoubleClick(event(*graph, cutPoint, cutPoint, 0, false, 2));
    require(value(processor, "filter_type3") == 4, "Lower left edge creates a low cut");
    const auto cutNode = nodePoint(*graph, processor, 3);
    graph->mouseWheelMove(event(*graph, cutNode, cutNode, juce::ModifierKeys::shiftModifier), wheel);
    require(value(processor, "slope3") > 12.0f && value(processor, "slope3") < 12.6f,
        "Upward Shift wheel must increase continuous cut slope with bounded velocity");
    require(processor.history.undo() && value(processor, "slope3") == -1.0f,
        "Continuous slope undo must restore legacy setting");
    wheel.deltaY = -0.1f;
    graph->mouseWheelMove(event(*graph, cutNode, cutNode, juce::ModifierKeys::shiftModifier), wheel);
    require(value(processor, "slope3") < 12.0f && value(processor, "slope3") > 11.4f,
        "Downward Shift wheel must decrease continuous cut slope with bounded velocity");
    require(processor.history.undo() && value(processor, "slope3") == -1.0f,
        "Opposite continuous slope undo must restore legacy setting");
    auto* slope = find<juce::ComboBox>(*editor, [](const auto& candidate) { return candidate.getTitle() == "Band slope"; });
    require(slope != nullptr, "Editable slope selector is missing");
    slope->setText("17.35 dB/oct", juce::sendNotificationSync);
    require(std::abs(value(processor, "slope3") - 17.35f) < 0.02f,
        "Typed fractional slope must reach the host parameter");
    slope->setText("invalid", juce::sendNotificationSync);
    require(std::abs(value(processor, "slope3") - 17.35f) < 0.02f,
        "Invalid slope text must not change the audio setting");
    require(processor.history.undo() && value(processor, "slope3") == -1.0f,
        "Typed fractional slope must be undoable");

    editor->setSize(900, 600);
    require(graph->getWidth() == 900, "Graph must follow minimum resize");
    editor->setSize(1320, 840);
    require(graph->getWidth() == 1320, "Graph must follow enlarged resize");
    require(processor.editorSize == juce::Point<int>(1320, 840), "Editor size must survive reopen");
    editor.reset();
    editor = std::make_unique<ADIQAudioProcessorEditor>(processor, outputWheelClock);
    require(editor->getWidth() == 1320 && editor->getHeight() == 840, "Reopened size must be retained");
    graph = find<juce::Component>(*editor, [](const auto& candidate) { return candidate.getName() == "EQ graph"; });
    click(*graph, nodePoint(*graph, processor, 2));
    auto* outputSlider = find<juce::Slider>(*editor, [](const auto& candidate) { return candidate.getTitle() == "Output"; });
    require(outputSlider != nullptr, "Output slider must exist");
    const auto outputBefore = value(processor, "total_output_gain");
    auto* outputParameter = processor.parameters.getParameter("total_output_gain");
    GestureListener outputGestures(*outputParameter);
    processor.history.clear();
    wheel.deltaY = 120.0f / 512.0f;
    const auto wheelAt = [&](double timestamp, int modifiers = 0)
    {
        outputWheelTime = timestamp;
        outputSlider->mouseWheelMove(event(*outputSlider, { 30, 30 }, { 30, 30 }, modifiers, false, 1, 1000), wheel);
    };
    wheelAt(1000);
    require(std::abs(value(processor, "total_output_gain") - outputBefore - 0.048f) < 0.0001f,
        "First output wheel notch must add 0.048 dB");
    require(processor.history.canUndo() && outputGestures.begins == 1 && outputGestures.ends == 0,
        "A pending output wheel burst must be immediately undoable with one open host gesture");
    wheelAt(1100);
    require(std::abs(value(processor, "total_output_gain") - outputBefore - 0.288f) < 0.0001f,
        "The next output wheel notch must use its handling-clock interval despite identical message ticks");
    require(outputGestures.begins == 1, "A wheel burst must not open a host gesture per notch");
    require(processor.history.undo(), "Output wheel must be undoable before its idle timer expires");
    require(std::abs(value(processor, "total_output_gain") - outputBefore) < 0.0001f
        && !processor.history.canUndo() && outputGestures.depth == 0,
        "One undo must restore the whole wheel burst and close its host gesture");
    require(processor.history.redo() && std::abs(value(processor, "total_output_gain") - outputBefore - 0.288f) < 0.0001f,
        "One redo must restore the whole wheel burst");
    require(processor.history.undo(), "The wheel baseline must be restorable");
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    wheelAt(1500.001);
    wheelAt(1550.126);
    const auto legalOutputValue = [&](double physical)
    {
        const auto snapped = outputSlider->getNormalisableRange().snapToLegalValue(physical);
        return outputParameter->convertFrom0to1(outputParameter->convertTo0to1(static_cast<float>(snapped)));
    };
    const auto firstFractionalNotch = legalOutputValue(outputBefore + 0.048);
    const auto expectedFractional = legalOutputValue(firstFractionalNotch + 24.0 / 50.125);
    const auto expectedIntegerTick = legalOutputValue(firstFractionalNotch + 24.0 / 50.0);
    const auto actualFractional = value(processor, "total_output_gain");
    std::cout << "Fractional output wheel: actual=" << actualFractional
              << ", legal handling-clock oracle=" << expectedFractional
              << ", integer-tick oracle=" << expectedIntegerTick << '\n';
    require(std::abs(actualFractional - expectedFractional) < 0.00001f
        && std::abs(actualFractional - expectedIntegerTick) > 0.0005f,
        "Wheel timing must retain fractional high-resolution handling intervals rather than integer message ticks");
    require(processor.history.undo() && std::abs(value(processor, "total_output_gain") - outputBefore) < 0.0001,
        "A fractional-clock wheel burst must remain one undoable gesture");
    processor.history.clear();
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    wheelAt(2000);
    wheelAt(3000);
    require(processor.history.undo() && std::abs(value(processor, "total_output_gain") - outputBefore - 0.048f) < 0.0001f,
        "An idle gap must split output wheel bursts into distinct transactions");
    require(processor.history.undo() && std::abs(value(processor, "total_output_gain") - outputBefore) < 0.0001f,
        "The earlier output wheel burst must remain separately undoable");
    processor.history.clear();
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    wheelAt(4000);
    button(*editor, "Polarity");
    require(outputGestures.depth == 0 && processor.history.undo() && value(processor, "total_phase_flip") == 0,
        "An unrelated button edit must finish the output burst before opening its own transaction");
    require(std::abs(value(processor, "total_output_gain") - outputBefore - 0.048f) < 0.0001f
        && processor.history.undo() && std::abs(value(processor, "total_output_gain") - outputBefore) < 0.0001f,
        "Undoing a later button edit must not also undo or reorder the wheel burst");
    processor.history.clear();
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    wheelAt(5000);
    outputSlider->focusLost(juce::Component::focusChangedDirectly);
    require(outputGestures.depth == 0 && processor.history.undo(), "Focus loss must finish the pending wheel gesture");
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    wheelAt(5500);
    std::thread restore([&]
    {
        processor.history.clearForRestore([&]
        {
            outputParameter->setValueNotifyingHost(outputParameter->convertTo0to1(2.0f));
        });
    });
    restore.join();
    require(outputGestures.depth == 0, "A worker-thread restore must end parameter gestures before replacing state without editor callbacks");
    wheelAt(5600);
    require(std::abs(value(processor, "total_output_gain") - 2.048f) < 0.0001f
        && std::abs(outputSlider->getValue() - 2.048) < 0.0001,
        "A wheel event after worker-thread restore must resync its value and start a valid new burst");
    require(outputGestures.depth == 1 && processor.history.undo()
        && std::abs(value(processor, "total_output_gain") - 2.0f) < 0.0001f && !processor.history.canUndo(),
        "Post-restore wheel undo must restore the loaded value without reviving pre-restore history");
    outputParameter->setValueNotifyingHost(outputParameter->convertTo0to1(outputBefore));
    processor.history.clear();
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    outputSlider->mouseDown(event(*outputSlider, { 30, 40 }, { 30, 40 }, 0, false, 1, 6000));
    outputSlider->mouseDrag(event(*outputSlider, { 30, 18 }, { 30, 40 }, 0, true, 1, 6100));
    outputSlider->mouseUp(event(*outputSlider, { 30, 18 }, { 30, 40 }, 0, true, 1, 6100));
    require(std::abs(outputSlider->getValue() - outputBefore - 0.728) < 0.0001,
        "Fast output drag must consume its initial nine-pixel dead zone and use bounded sensitivity");
    require(processor.history.undo(), "Output drag must remain undoable");
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    outputSlider->mouseDown(event(*outputSlider, { 30, 40 }, { 30, 40 }, 0, false, 1, 7000));
    outputSlider->mouseDrag(event(*outputSlider, { 30, 18 }, { 30, 40 }, 0, true, 1, 9750));
    outputSlider->mouseUp(event(*outputSlider, { 30, 18 }, { 30, 40 }, 0, true, 1, 9750));
    require(std::abs(outputSlider->getValue() - outputBefore - 0.2704) < 0.0001,
        "Slow output drag must use a lower speed-dependent gain increment");
    require(processor.history.undo(), "Slow output drag must remain undoable");
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    outputSlider->mouseDown(event(*outputSlider, { 30, 40 }, { 30, 40 }, juce::ModifierKeys::shiftModifier, false, 1, 10000));
    for (int step = 1; step <= 30; ++step)
        outputSlider->mouseDrag(event(*outputSlider, { 30, 40.0f - static_cast<float>(step) * 0.5f },
            { 30, 40 }, juce::ModifierKeys::shiftModifier, true, 1, 10000 + step * 10));
    outputSlider->mouseUp(event(*outputSlider, { 30, 25 }, { 30, 40 }, juce::ModifierKeys::shiftModifier, true));
    require(std::abs(outputSlider->getValue() - outputBefore - 0.072) < 0.00001,
        "Fine output drag below the first level edge must retain its unscaled pixel sensitivity");
    require(processor.history.undo(), "Fine output drag must remain undoable");
    for (const float initialOutput : { -12.0f, 12.0f })
    {
        outputParameter->setValueNotifyingHost(outputParameter->convertTo0to1(initialOutput));
        processor.history.clear();
        outputSlider->setValue(initialOutput, juce::dontSendNotification);
        const auto beginsBefore = outputGestures.begins;
        const auto endsBefore = outputGestures.ends;
        wheelAt(11000, juce::ModifierKeys::shiftModifier);
        require(std::abs(value(processor, "total_output_gain") - initialOutput - 0.014f) < 0.00001f,
            "The editor must apply a level-scaled fine first notch at positive and negative output levels");
        wheelAt(11100);
        require(std::abs(value(processor, "total_output_gain") - initialOutput - 0.734f) < 0.00002f,
            "Releasing Shift within a wheel burst must preserve its handling-clock acceleration");
        wheelAt(11200, juce::ModifierKeys::shiftModifier);
        require(std::abs(value(processor, "total_output_gain") - initialOutput - 0.806f) < 0.00003f,
            "Re-enabling Shift within a burst must use fine rate and current level factor without restarting it");
        require(outputGestures.begins == beginsBefore + 1 && outputGestures.ends == endsBefore && outputGestures.depth == 1,
            "A mixed coarse/fine wheel burst must retain exactly one pending host gesture");
        require(processor.history.undo() && std::abs(value(processor, "total_output_gain") - initialOutput) < 0.00001f
            && outputGestures.begins == beginsBefore + 2 && outputGestures.ends == endsBefore + 2 && outputGestures.depth == 0,
            "Undo must close the mixed wheel gesture and replay the restored value in one additional balanced gesture");
        require(processor.history.redo() && std::abs(value(processor, "total_output_gain") - initialOutput - 0.806f) < 0.00003f
            && processor.history.undo(), "Redo must retain every level-scaled coarse and fine notch");
        outputSlider->setValue(initialOutput, juce::dontSendNotification);
        outputSlider->mouseDown(event(*outputSlider, { 30, 40 }, { 30, 40 }, juce::ModifierKeys::shiftModifier, false, 1, 11300));
        outputSlider->mouseDrag(event(*outputSlider, { 30, 30 }, { 30, 40 }, juce::ModifierKeys::shiftModifier, true, 1, 11320));
        require(std::abs(value(processor, "total_output_gain") - initialOutput - 0.036f) < 0.00001f,
            "Fine editor dragging must consume nine pixels once and apply the starting level's factor");
        outputSlider->mouseDrag(event(*outputSlider, { 30, 26 }, { 30, 40 }, 0, true, 1, 11340));
        outputSlider->mouseDrag(event(*outputSlider, { 30, 22 }, { 30, 40 }, juce::ModifierKeys::shiftModifier, true, 1, 11360));
        outputSlider->mouseUp(event(*outputSlider, { 30, 22 }, { 30, 40 }, juce::ModifierKeys::shiftModifier, true, 1, 11360));
        require(std::abs(value(processor, "total_output_gain") - initialOutput - 0.852f) < 0.00003f
            && outputGestures.depth == 0 && processor.history.undo()
            && std::abs(value(processor, "total_output_gain") - initialOutput) < 0.00001f,
            "Changing Shift during a level-scaled drag must remain continuous and undo as one gesture");
    }
    outputParameter->setValueNotifyingHost(outputParameter->convertTo0to1(outputBefore));
    processor.history.clear();
    outputSlider->setValue(outputBefore, juce::dontSendNotification);
    outputSlider->mouseDown(event(*outputSlider, { 30, 40 }, { 30, 40 }, 0, false, 1, 12000));
    for (int notch = 0; notch < 10; ++notch) wheelAt(12010 + notch * 50);
    const auto beforeContinuedDrag = value(processor, "total_output_gain");
    require(std::abs(beforeContinuedDrag - outputBefore) < 0.0001,
        "Output wheel input must be ignored while an output drag is held");
    outputSlider->mouseDrag(event(*outputSlider, { 30, 28 }, { 30, 40 }, 0, true, 1, 12465));
    require(std::abs(value(processor, "total_output_gain") - beforeContinuedDrag
        - 0.12116129) < 0.0001,
        "Ignored wheel input must not alter the held output drag's value or timing");
    const auto dragWheelValue = value(processor, "total_output_gain");
    outputSlider->mouseUp(event(*outputSlider, { 30, 28 }, { 30, 40 }, 0, true, 1, 12470));
    wheelAt(12510);
    require(std::abs(value(processor, "total_output_gain") - dragWheelValue - 0.048f) < 0.0001f,
        "A standalone wheel burst after drag release must restart without old acceleration");
    require(processor.history.undo() && std::abs(value(processor, "total_output_gain") - dragWheelValue) < 0.0001f
        && processor.history.undo() && std::abs(value(processor, "total_output_gain") - outputBefore) < 0.0001f,
        "A post-drag wheel burst must undo separately from the preceding drag");
    const auto snapshot = juce::SystemStats::getEnvironmentVariable("ADI_Q_UI_SNAPSHOT", {});
    if (snapshot.isNotEmpty())
    {
        const juce::File file(snapshot);
        require(file.getParentDirectory().createDirectory().wasOk(), "Snapshot directory failure");
        auto stream = file.createOutputStream();
        require(stream != nullptr, "Snapshot file failure");
        require(stream->setPosition(0) && stream->truncate().wasOk(), "Snapshot truncation failure");
        juce::PNGImageFormat format;
        require(format.writeImageToStream(editor->createComponentSnapshot(editor->getLocalBounds()), *stream), "Snapshot encoding failure");
        editor->setSize(900, 600);
        auto minimumStream = file.getSiblingFile(file.getFileNameWithoutExtension() + "-minimum.png").createOutputStream();
        require(minimumStream != nullptr && minimumStream->setPosition(0) && minimumStream->truncate().wasOk(),
            "Minimum-size snapshot file failure");
        require(format.writeImageToStream(editor->createComponentSnapshot(editor->getLocalBounds()), *minimumStream),
            "Minimum-size snapshot encoding failure");
        const auto saveStateImage = [&](const juce::String& suffix)
        {
            auto stateStream = file.getSiblingFile(file.getFileNameWithoutExtension() + suffix + ".png").createOutputStream();
            require(stateStream != nullptr && stateStream->setPosition(0) && stateStream->truncate().wasOk(), "UI state snapshot file failure");
            require(format.writeImageToStream(editor->createComponentSnapshot(editor->getLocalBounds()), *stateStream), "UI state snapshot encoding failure");
        };
        const auto dragStart = nodePoint(*graph, processor, 2);
        const auto dragEnd = dragStart + juce::Point<float>(-24, -20);
        graph->mouseDown(event(*graph, dragStart, dragStart));
        graph->mouseDrag(event(*graph, dragEnd, dragStart, 0, true));
        saveStateImage("-drag");
        graph->mouseUp(event(*graph, dragEnd, dragStart, 0, true));
        button(*editor, "More");
        saveStateImage("-details");
        button(*editor, "More");
        writeEdgeSnapshots(file);
    }
    outputSlider->setValue(value(processor, "total_output_gain"), juce::dontSendNotification);
    wheelAt(20000);
    require(outputGestures.depth == 1, "The final wheel gesture must remain pending before editor closure");
    editor.reset();
    require(outputGestures.depth == 0 && outputGestures.begins == outputGestures.ends,
        "Closing an editor must finish every output host gesture");
    require(processor.history.undo(), "Closing an editor must preserve the last wheel edit for undo");
    processor.releaseResources();
    std::cout << "Editor: create/drag/fine/wheel/modifiers/multiselect/delete/undo/redo/numeric/A-B/resize passed\n";
}
