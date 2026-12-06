#include "UiTiming.h"
#include "PluginEditor.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

int setTimingEnvironment(const char* name, const char* value)
{
#if JUCE_WINDOWS
    return _putenv_s(name, value == nullptr ? "" : value);
#else
    return value == nullptr ? unsetenv(name) : setenv(name, value, 1);
#endif
}

struct TimingEnvironment
{
    explicit TimingEnvironment(const char* variable = "ADI_Q_UI_TIMING") : name(variable)
    {
#if defined(_MSC_VER)
        char* value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, name.c_str()) == 0 && value != nullptr)
            previous = value;
        std::free(value);
#else
        if (const auto* value = std::getenv(name.c_str())) previous = value;
#endif
    }

    ~TimingEnvironment()
    {
        setTimingEnvironment(name.c_str(), previous ? previous->c_str() : nullptr);
    }

    void set(const char* value)
    {
        require(setTimingEnvironment(name.c_str(), value) == 0, "Cannot set timing test environment");
    }

    std::string name;
    std::optional<std::string> previous;
};

void requireDisabled(juce::Component& editor)
{
    adiq::UiTiming timing;
    require(!timing.enabled() && !timing.limitReached() && timing.path().isEmpty(), "Disabled timing must not create a log");
    timing.mark("disabled", editor);
}

void testReactiveRangeControls()
{
    ADIQAudioProcessor processor;
    auto editor = std::make_unique<ADIQAudioProcessorEditor>(processor);
    editor->setVisible(true);
    for (auto* child : editor->getChildren())
        require(child->getTitle() != "Display range" || dynamic_cast<juce::ComboBox*>(child) == nullptr,
            "Reactive scaling must not retain the old manual range selector");
    require(editor->getPeer() == nullptr && editor->getDisplayRange() == 12.0f,
        "Reactive-range component checks must stay offscreen and begin at 12 dB");
    for (int frame = 0; frame < 120; ++frame) editor->advanceDisplayRange(1.0 / 60.0);
    require(editor->getDisplayRange() == 12.0f,
        "Advancing frames with no enabled bands must not change the nominal display range");
}

#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
class BadgeInvalidationSpy final : public juce::CachedComponentImage
{
public:
    void paint(juce::Graphics&) override {}
    bool invalidateAll() override { return true; }
    bool invalidate(const juce::Rectangle<int>& area) override
    {
        if (area == juce::Rectangle<int>(24, 38, 130, 12)) ++badgeInvalidations;
        return true;
    }
    void releaseResources() override {}
    int badgeInvalidations = 0;
};

void requireLog(const juce::String& path, bool expectNative, bool expectComponent)
{
    const juce::File file(path);
    require(file.existsAsFile(), "Enabled timing must create a log file");
    const auto text = file.loadFileAsString();
    require(text.startsWith("# ADI-Q ") && text.contains("Present is submission, not visible scanout"),
        "Timing header must identify its presentation limitation");
    require(text.contains("qpc_ms,thread,event,editor,hwnd,context,sequence,band,x,y,freq_hz,gain_db,q,detail,label\n"),
        "Timing log must contain the expected CSV column header");
    require(text.contains("# dropped=") && text.contains("; registry_dropped="),
        "Timing destruction must flush the queue and report dropped events");
    require(text.contains("; limit_reached=0; io_error=0;"), "Normal logs must report a clean uncapped shutdown");
    bool foundMark = false, foundNative = false, foundComponent = false;
    double previousTimestamp = 0;
    for (const auto& line : juce::StringArray::fromLines(text))
    {
        if (line.isEmpty() || line.startsWithChar('#') || line.startsWith("qpc_ms,")) continue;
        const auto fields = juce::StringArray::fromTokens(line, ",", "");
        require(fields.size() == 15, "Timing event must retain its 14 original CSV columns followed by label");
        const auto timestamp = fields[0].getDoubleValue();
        require(timestamp > 0 && timestamp >= previousTimestamp, "Single-thread timing records must be monotonic");
        previousTimestamp = timestamp;
        if (fields[2] == "csv_copy_phase_")
        {
            foundMark = true;
            require(fields[3] != "0x0" && fields[4] == "0x0" && fields[5] == "0x0",
                "Component timing must preserve editor identity without inventing a native peer");
            require(fields[6] == "42" && fields[7] == "3" && fields[8].getFloatValue() == 12.5f
                && fields[9].getFloatValue() == -8.25f && fields[10].getFloatValue() == 1000.0f
                && fields[11].getFloatValue() == 6.0f && fields[12].getFloatValue() == 1.5f
                && fields[13].getDoubleValue() == 7.0,
                "Timing records must preserve sequence, band, node state and detail");
        }
        if (fields[2] == "native_test")
        {
            foundNative = true;
            require(fields[4] == "0x12345678" && fields[5] == fields[4]
                && fields[13].getDoubleValue() == -42.0,
                "Native timing must preserve HWND as both hwnd and context and keep HRESULT details");
        }
        if (fields[2] == "component_test")
        {
            foundComponent = true;
            require(fields[3] == "0x0" && fields[4] == "0x12345678" && fields[5] == "0x23456789"
                && fields[6] == "0" && fields[13].getDoubleValue() == 7.0 && fields[14] == "child__node_",
                "Component timing must copy sanitized labels, opaque pointers and depth without inventing editor or sequence");
        }
    }
    require(foundMark, "Timing writer must retain copied labels after caller storage changes");
    require(foundNative == expectNative, "Native timing events must follow the active recorder lifetime");
    require(foundComponent == expectComponent, "Detailed component events must honor their independent runtime gate");
    require(file.deleteFile(), "Completed timing test log must be removable after recorder destruction");
}

void markRepeatedly(adiq::UiTiming& timing, juce::Component& editor, bool includeNative)
{
    for (int repeat = 0; repeat < 16; ++repeat)
    {
        std::array<char, 64> label {};
        const std::string original = "csv_copy,phase\n";
        std::copy(original.begin(), original.end(), label.begin());
        timing.mark(label.data(), editor, 42, 3, { 12.5f, -8.25f }, 1000.0f, 6.0f, 1.5f, 7.0);
        label.fill('X');
        if (includeNative)
            juce::adiQRecordNativeUiTiming("native_test", reinterpret_cast<const void*>(uintptr_t { 0x12345678 }), -42.0);
        std::array<char, 128> componentLabel {};
        const std::string componentName = "child,\"node\n";
        std::copy(componentName.begin(), componentName.end(), componentLabel.begin());
        juce::adiQRecordComponentUiTiming("component_test", reinterpret_cast<const void*>(uintptr_t { 0x23456789 }),
            reinterpret_cast<const void*>(uintptr_t { 0x12345678 }), componentLabel.data(), 7);
        componentLabel.fill('X');
        juce::Thread::sleep(1);
    }
}

void testTimingLimits(juce::Component& editor, TimingEnvironment& limitEnvironment, TimingEnvironment& componentEnvironment)
{
    componentEnvironment.set("1");
    limitEnvironment.set("1");
    juce::String path;
    {
        adiq::UiTiming timing;
        require(timing.enabled() && !timing.limitReached() && juce::adiQComponentUiTimingEnabled(),
            "One-megabyte timing must initially accept events and detailed component records");
        ADIQAudioProcessor processor;
        auto pluginEditor = std::make_unique<ADIQAudioProcessorEditor>(processor);
        pluginEditor->setVisible(true);
        auto* invalidation = new BadgeInvalidationSpy();
        pluginEditor->setCachedComponentImage(invalidation);
        path = timing.path();
        const std::string label(180, 'L');
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 4000.0;
        while (timing.enabled() && juce::Time::getMillisecondCounterHiRes() < deadline)
        {
            for (int index = 0; index < 2048 && timing.enabled(); ++index)
                juce::adiQRecordComponentUiTiming("component_limit_test", &editor, nullptr, label.c_str(), index);
            juce::Thread::sleep(10);
        }
        require(!timing.enabled() && timing.limitReached() && timing.path() == path,
            "Reaching the timing limit must stop recording while retaining its path and status");
        require(!juce::adiQComponentUiTimingEnabled(), "The expensive component timing gate must close at the size limit");
        invalidation->badgeInvalidations = 0;
        juce::Thread::sleep(80);
        juce::Timer::callPendingTimersSynchronously();
        require(invalidation->badgeInvalidations == 1,
            "Reaching the timing cap must schedule one badge repaint without user interaction");
        juce::Thread::sleep(50);
        juce::Timer::callPendingTimersSynchronously();
        require(invalidation->badgeInvalidations == 1,
            "A capped recorder must not keep invalidating the unchanged badge");
        timing.mark("after_limit_must_not_record", editor);
        juce::adiQRecordNativeUiTiming("after_limit_must_not_record", nullptr, 0.0);
    }
    const juce::File file(path);
    require(file.getSize() <= 1024 * 1024 && file.getSize() >= 1024 * 1024 - 1024,
        "The timing log must stop at a complete CSV boundary within its hard byte limit");
    const auto text = file.loadFileAsString();
    require(text.contains("; max_bytes=1048576;") && text.contains("; limit_reached=1; io_error=0;")
        && text.contains("# dropped=") && !text.contains("after_limit_must_not_record"),
        "Capped logs must preserve their footer and reject all events after stopping");
    bool foundBoundedLabel = false;
    for (const auto& line : juce::StringArray::fromLines(text))
    {
        if (line.isEmpty() || line.startsWithChar('#') || line.startsWith("qpc_ms,")) continue;
        const auto fields = juce::StringArray::fromTokens(line, ",", "");
        require(fields.size() == 15 && fields[14].length() <= 127,
            "All capped records must retain complete CSV lines and bounded labels");
        if (fields[2] == "component_limit_test")
        {
            foundBoundedLabel = true;
            require(fields[14].length() == 127, "Long component labels must be truncated to their exact capacity");
        }
    }
    require(foundBoundedLabel, "The cap test must retain its deliberately oversized component labels");
    require(file.deleteFile(), "The completed cap-test log must be removable");
    componentEnvironment.set(nullptr);
    for (const char* limit : { "0", "257", "nonsense", "999999999999999999999", "256", "2" })
    {
        limitEnvironment.set(limit);
        {
            adiq::UiTiming timing;
            require(timing.enabled(), "Invalid cap configuration must fall back without disabling timing");
            path = timing.path();
        }
        const juce::File configuredFile(path);
        const auto expectedMegabytes = std::string(limit) == "256" ? 256 : std::string(limit) == "2" ? 2 : 64;
        require(configuredFile.loadFileAsString().contains("; max_bytes="
            + juce::String(static_cast<juce::uint64>(expectedMegabytes) * 1024 * 1024) + ";"),
            "Timing cap must accept 1-256 MiB and fall back to 64 MiB for invalid values");
        require(configuredFile.deleteFile(), "The completed configuration-test log must be removable");
    }
}
#endif
}

void runADIQUiTimingTests()
{
    TimingEnvironment environment;
    TimingEnvironment componentEnvironment("ADI_Q_UI_COMPONENT_TIMING");
    TimingEnvironment limitEnvironment("ADI_Q_UI_TIMING_MAX_MB");
    componentEnvironment.set(nullptr);
    limitEnvironment.set(nullptr);
    juce::Component editor;
    environment.set(nullptr);
    requireDisabled(editor);
    testReactiveRangeControls();
    environment.set("0");
    requireDisabled(editor);
    environment.set("1");
#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
    juce::String previousPath;
    for (int cycle = 0; cycle < 3; ++cycle)
    {
        componentEnvironment.set(cycle == 2 ? "1" : nullptr);
        juce::String path;
        {
            auto first = std::make_unique<adiq::UiTiming>();
            require(first->enabled(), "Timing variant must honor the runtime enable gate");
            require(juce::adiQComponentUiTimingEnabled() == (cycle == 2),
                "Detailed component tracing must be off by default and opt-in per recorder");
            adiq::UiTiming second;
            path = first->path();
            require(path.isNotEmpty() && second.enabled() && second.path() == path && path != previousPath,
                "Concurrent timing owners must share one recorder and new lifetimes must use unique logs");
            environment.set("0");
            requireDisabled(editor);
            require(second.enabled(), "Disabling future owners must not destroy an existing recorder");
            environment.set("1");
            first.reset();
            markRepeatedly(second, editor, cycle == 1);
        }
        requireLog(path, cycle == 1, cycle == 2);
        require(!juce::adiQComponentUiTimingEnabled(), "Component timing must stop with its final owner");
        previousPath = path;
        environment.set("0");
        juce::adiQRecordNativeUiTiming("outside_lifetime", nullptr, 0);
        requireDisabled(editor);
        environment.set("1");
    }
    testTimingLimits(editor, limitEnvironment, componentEnvironment);
#else
    requireDisabled(editor);
#endif
    std::cout << "ADI-Q timing tests passed (compile/runtime gates, recorder lifecycle and CSV flush).\n";
}
