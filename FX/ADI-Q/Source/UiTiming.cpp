#include "UiTiming.h"
#include <array>
#include <atomic>
#include <mutex>
#include <vector>

#if ADI_Q_UI_TIMING
namespace adiq
{
namespace
{
struct TimingEvent
{
    double timestamp = 0;
    juce::uint64 thread = 0, editor = 0, hwnd = 0, context = 0, sequence = 0;
    std::array<char, 64> phase {};
    std::array<char, 128> label {};
    int band = -1;
    float x = 0, y = 0, frequency = 0, gain = 0, quality = 0;
    double detail = 0;
};

std::mutex registryMutex;
std::weak_ptr<UiTimingRecorder> registry;
std::atomic<unsigned> activeRecorders { 0 };
std::atomic<unsigned> activeComponentRecorders { 0 };
std::atomic<juce::uint64> registryDrops { 0 };

juce::uint64 address(const void* pointer) noexcept
{
    return static_cast<juce::uint64>(reinterpret_cast<uintptr_t>(pointer));
}

juce::String pointerText(juce::uint64 value)
{
    return "0x" + juce::String::toHexString(static_cast<juce::int64>(value));
}

template <size_t Size>
void copyCsvText(std::array<char, Size>& destination, const char* source) noexcept
{
    if (source == nullptr) return;
    for (size_t index = 0; index + 1 < destination.size() && source[index] != '\0'; ++index)
    {
        const auto character = static_cast<unsigned char>(source[index]);
        destination[index] = character < 32 || character >= 127 || character == ',' || character == '"'
            ? '_' : static_cast<char>(character);
    }
}

juce::uint64 timingByteLimit()
{
    const auto text = juce::SystemStats::getEnvironmentVariable("ADI_Q_UI_TIMING_MAX_MB", "").trim();
    const auto requested = text.length() <= 3 && text.containsOnly("0123456789") ? text.getIntValue() : 0;
    return static_cast<juce::uint64>(requested >= 1 && requested <= 256 ? requested : 64) * 1024 * 1024;
}
}

class UiTimingRecorder final : private juce::Thread
{
public:
    UiTimingRecorder() : Thread("ADI-Q UI timing writer")
    {
        pending.reserve(capacity);
        batch.reserve(capacity);
        const auto directory = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("ADI/ADI-Q/Logs");
        if (directory.createDirectory().failed()) return;
        file = directory.getChildFile("timing-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S")
            + "-" + juce::Uuid().toString() + ".log");
        stream = file.createOutputStream();
        if (stream == nullptr || stream->failedToOpen()) { stream.reset(); return; }
        const auto header = "# ADI-Q 0.3.6 timing; " + juce::SystemStats::getJUCEVersion()
            + "; qpc_ms=juce::Time::getMillisecondCounterHiRes; Present is submission, not visible scanout"
            + "; max_bytes=" + juce::String(maximumBytes) + "; component_detail=" + juce::String(componentDetail ? 1 : 0)
            + "\nqpc_ms,thread,event,editor,hwnd,context,sequence,band,x,y,freq_hz,gain_db,q,detail,label\n";
        if (!write(header)) return;
        active.store(true, std::memory_order_release);
        activeRecorders.fetch_add(1, std::memory_order_release);
        if (componentDetail) activeComponentRecorders.fetch_add(1, std::memory_order_release);
        if (!startThread(juce::Thread::Priority::low)) deactivate();
    }

    ~UiTimingRecorder() override
    {
        deactivate();
        stopThread(-1);
        flush();
        finish();
    }

    bool enabled() const noexcept { return active.load(std::memory_order_acquire); }
    bool limitReached() const noexcept { return limited.load(std::memory_order_acquire); }
    bool componentsEnabled() const noexcept { return componentDetail && enabled(); }
    juce::String path() const { return file.getFullPathName(); }

    void record(TimingEvent event) noexcept
    {
        if (!enabled()) return;
        event.timestamp = juce::Time::getMillisecondCounterHiRes();
        event.thread = address(juce::Thread::getCurrentThreadId());
        const std::unique_lock lock(mutex, std::try_to_lock);
        if (!lock.owns_lock() || pending.size() >= capacity)
        {
            dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (!enabled()) return;
        pending.push_back(event);
    }

private:
    void run() override
    {
        while (!threadShouldExit() && !finished) { flush(); wait(100); }
    }

    void deactivate() noexcept
    {
        if (active.exchange(false, std::memory_order_acq_rel))
        {
            activeRecorders.fetch_sub(1, std::memory_order_release);
            if (componentDetail) activeComponentRecorders.fetch_sub(1, std::memory_order_release);
        }
    }

    bool write(const juce::String& text)
    {
        const auto length = text.getNumBytesAsUTF8();
        if (stream == nullptr || !stream->write(text.toRawUTF8(), length))
        {
            ioFailed = true;
            deactivate();
            return false;
        }
        writtenBytes += length;
        return true;
    }

    void finish()
    {
        if (finished) return;
        finished = true;
        if (stream == nullptr) return;
        const auto footer = "# dropped=" + juce::String(dropped.load()) + "; registry_dropped="
            + juce::String(registryDrops.load() - initialRegistryDrops)
            + "; limit_reached=" + juce::String(limitReached() ? 1 : 0)
            + "; io_error=" + juce::String(ioFailed ? 1 : 0)
            + "; max_bytes=" + juce::String(maximumBytes) + "; event_bytes=" + juce::String(writtenBytes) + "\n";
        if (writtenBytes + footer.getNumBytesAsUTF8() <= maximumBytes) write(footer);
        stream->flush();
    }

    void discardPending()
    {
        const std::lock_guard lock(mutex);
        dropped.fetch_add(static_cast<juce::uint64>(pending.size()), std::memory_order_relaxed);
        pending.clear();
    }

    void flush()
    {
        if (finished) return;
        {
            const std::lock_guard lock(mutex);
            batch.swap(pending);
        }
        if (stream != nullptr)
        {
            for (size_t index = 0; index < batch.size(); ++index)
            {
                const auto& event = batch[index];
                juce::String line;
                line << juce::String(event.timestamp, 6) << ',' << pointerText(event.thread) << ',' << event.phase.data() << ','
                    << pointerText(event.editor) << ',' << pointerText(event.hwnd) << ',' << pointerText(event.context) << ','
                    << juce::String(event.sequence) << ',' << event.band << ',' << juce::String(event.x, 4) << ','
                    << juce::String(event.y, 4) << ',' << juce::String(event.frequency, 6) << ','
                    << juce::String(event.gain, 6) << ',' << juce::String(event.quality, 6) << ','
                    << juce::String(event.detail, 6) << ',' << event.label.data() << '\n';
                if (writtenBytes + line.getNumBytesAsUTF8() > maximumBytes - footerReserve)
                {
                    limited.store(true, std::memory_order_release);
                    deactivate();
                }
                if (limitReached() || ioFailed || !write(line))
                {
                    dropped.fetch_add(static_cast<juce::uint64>(batch.size() - index), std::memory_order_relaxed);
                    discardPending();
                    break;
                }
            }
            stream->flush();
            if (stream->getStatus().failed()) { ioFailed = true; deactivate(); discardPending(); }
        }
        batch.clear();
        if (limitReached() || ioFailed) finish();
    }

    static constexpr size_t capacity = 8192;
    static constexpr juce::uint64 footerReserve = 512;
    std::mutex mutex;
    std::vector<TimingEvent> pending, batch;
    std::atomic<juce::uint64> dropped { 0 };
    const juce::uint64 initialRegistryDrops = registryDrops.load();
    const juce::uint64 maximumBytes = timingByteLimit();
    const bool componentDetail = juce::SystemStats::getEnvironmentVariable("ADI_Q_UI_COMPONENT_TIMING", "") == "1";
    juce::File file;
    std::unique_ptr<juce::FileOutputStream> stream;
    std::atomic<bool> active { false }, limited { false };
    juce::uint64 writtenBytes = 0;
    bool ioFailed = false, finished = false;
};

UiTiming::UiTiming()
{
    if (juce::SystemStats::getEnvironmentVariable("ADI_Q_UI_TIMING", "") != "1") return;
    const std::lock_guard lock(registryMutex);
    recorder = registry.lock();
    if (recorder == nullptr) { recorder = std::make_shared<UiTimingRecorder>(); registry = recorder; }
}

UiTiming::~UiTiming() = default;
bool UiTiming::enabled() const noexcept { return recorder != nullptr && recorder->enabled(); }
bool UiTiming::limitReached() const noexcept { return recorder != nullptr && recorder->limitReached(); }
juce::String UiTiming::path() const { return recorder != nullptr ? recorder->path() : juce::String(); }

void UiTiming::mark(const char* phase, const juce::Component& editor, juce::uint64 sequence,
                    int band, juce::Point<float> position, float frequency, float gain,
                    float quality, double detail) const noexcept
{
    if (!enabled()) return;
    TimingEvent event;
    copyCsvText(event.phase, phase);
    event.editor = address(&editor);
    if (auto* peer = editor.getPeer()) event.hwnd = address(peer->getNativeHandle());
    event.sequence = sequence;
    event.band = band;
    event.x = position.x;
    event.y = position.y;
    event.frequency = frequency;
    event.gain = gain;
    event.quality = quality;
    event.detail = detail;
    recorder->record(event);
}

void recordNativeUiTiming(const char* phase, const void* context, double detail) noexcept
{
    if (activeRecorders.load(std::memory_order_acquire) == 0) return;
    std::shared_ptr<UiTimingRecorder> recorder;
    {
        const std::unique_lock lock(registryMutex, std::try_to_lock);
        if (!lock.owns_lock()) { registryDrops.fetch_add(1, std::memory_order_relaxed); return; }
        recorder = registry.lock();
    }
    if (recorder == nullptr) return;
    TimingEvent event;
    copyCsvText(event.phase, phase);
    event.context = address(context);
    event.hwnd = event.context;
    event.detail = detail;
    recorder->record(event);
}

void recordComponentUiTiming(const char* phase, const void* component, const void* hwnd, const char* label, int depth) noexcept
{
    if (activeComponentRecorders.load(std::memory_order_acquire) == 0) return;
    std::shared_ptr<UiTimingRecorder> recorder;
    {
        const std::unique_lock lock(registryMutex, std::try_to_lock);
        if (!lock.owns_lock()) { registryDrops.fetch_add(1, std::memory_order_relaxed); return; }
        recorder = registry.lock();
    }
    if (recorder == nullptr || !recorder->componentsEnabled()) return;
    TimingEvent event;
    copyCsvText(event.phase, phase);
    copyCsvText(event.label, label);
    event.context = address(component);
    event.hwnd = address(hwnd);
    event.detail = static_cast<double>(depth);
    recorder->record(event);
}
}

namespace juce
{
void adiQRecordNativeUiTiming(const char* phase, const void* context, double detail) noexcept
{
    adiq::recordNativeUiTiming(phase, context, detail);
}
bool adiQComponentUiTimingEnabled() noexcept
{
    return adiq::activeComponentRecorders.load(std::memory_order_acquire) > 0;
}
void adiQRecordComponentUiTiming(const char* phase, const void* component, const void* hwnd,
                                const char* label, int depth) noexcept
{
    adiq::recordComponentUiTiming(phase, component, hwnd, label, depth);
}
}
#else
namespace adiq
{
UiTiming::UiTiming() = default;
UiTiming::~UiTiming() = default;
bool UiTiming::enabled() const noexcept { return false; }
bool UiTiming::limitReached() const noexcept { return false; }
juce::String UiTiming::path() const { return {}; }
void UiTiming::mark(const char*, const juce::Component&, juce::uint64, int, juce::Point<float>, float, float, float, double) const noexcept {}
}
#endif
