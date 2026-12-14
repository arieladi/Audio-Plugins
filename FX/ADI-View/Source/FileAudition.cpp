#include "FileAudition.h"
#include "../Analysis/AtomicSharedPtr.h"
#include "adi/dsp/loudness.hpp"
#include "../Analysis/upstream/adi/dsp/spectrum.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <numbers>
#include <numeric>
#include <thread>
#include <vector>

namespace adi::view
{
namespace
{
juce::Identifier loopKey(int slot, int letter, const char *field)
{
    return "fileLoop" + juce::String(slot + 1) +
           (letter < 0 ? juce::String{} : juce::String::charToString("ABCD"[letter])) + field;
}
struct Stereo
{
    float l{}, r{};
};

// Only the producer touches the decoder, source clock, and anti-alias filter.
class FileCursor
{
  public:
    FileCursor(juce::AudioFormatReader &file, FileLoop bounds, double hostRate)
        : decoder(file), region(bounds.valid() ? bounds : FileLoop{0, file.lengthInSamples}),
          repeat(bounds.valid()), source(static_cast<std::uint64_t>(std::llround(file.sampleRate * 1000.))),
          destination(static_cast<std::uint64_t>(std::llround(hostRate * 1000.))), position(region.begin)
    {
        const auto divisor = std::gcd(source, destination);
        source /= divisor;
        destination /= divisor;
        step = source / destination;
        remainder = source % destination;
        if (source == destination)
            return;
        // An exact phase index lookup avoids integer division in common rational converters.
        if (destination <= 4096)
        {
            phaseIndex.resize(static_cast<size_t>(destination));
            for (size_t i = 0; i < phaseIndex.size(); ++i)
                phaseIndex[i] = static_cast<unsigned>((i * phases + destination / 2) / destination);
        }
        const double cutoff = std::min(1., static_cast<double>(destination) / static_cast<double>(source));
        radius = static_cast<int>(std::ceil(16. / cutoff));
        const size_t width = static_cast<size_t>(2 * radius);
        weights.resize((phases + 1u) * width);
        edgeLeft.resize(width);
        edgeRight.resize(width);
        for (size_t phase = 0; phase <= phases; ++phase)
        {
            auto *row = weights.data() + phase * width;
            double total = 0.;
            for (int k = 0; k < 2 * radius; ++k)
            {
                const double x = k + 1. - radius - static_cast<double>(phase) / phases;
                const double angle = std::numbers::pi * x;
                const double window = .42 + .5 * std::cos(angle / radius) + .08 * std::cos(2. * angle / radius);
                const double v = (x == 0. ? cutoff : std::sin(angle * cutoff) / angle) * window;
                row[k] = static_cast<float>(v);
                total += v;
            }
            for (size_t k = 0; k < width; ++k)
                row[k] = static_cast<float>(row[k] / total);
        }
    }
    void seek(std::int64_t hostFrame)
    {
        const auto frame=static_cast<std::uint64_t>(std::max<std::int64_t>(0,hostFrame));
        if (static_cast<double>(frame)*(static_cast<double>(source)/destination)>=region.end)
        {position=region.end;fraction=0;return;}
        const auto part=(frame%destination)*source;
        position=static_cast<int64_t>((frame/destination)*source+part/destination);
        fraction=part%destination;
    }
    bool next(Stereo &out)
    {
        if (position >= region.end || failed)
            return false;
        if (source == destination)
            out = sample(position);
        else
        {
            const size_t phase = phaseIndex.empty()
                ? static_cast<size_t>((fraction * phases + destination / 2u) / destination)
                : phaseIndex[static_cast<size_t>(fraction)];
            const int width = 2 * radius;
            const auto* row = weights.data() + phase * static_cast<size_t>(width);
            if (cachedPosition != position)
            {
                const auto first = position + 1 - radius;
                const auto pageStart = first - first % pageSize;
                const auto offset = static_cast<int>(first - pageStart);
                if (first >= region.begin && first <= region.end - width && offset <= pageSize - width)
                {
                    const auto& page = readPage(pageStart);
                    kernelLeft = page.getReadPointer(0, offset);
                    kernelRight = page.getReadPointer(decoder.numChannels > 1 ? 1 : 0, offset);
                }
                else
                {
                    for (int k = 0; k < width; ++k)
                    {
                        const auto value = sample(first + k);
                        edgeLeft[static_cast<size_t>(k)] = value.l;
                        edgeRight[static_cast<size_t>(k)] = value.r;
                    }
                    kernelLeft = edgeLeft.data();
                    kernelRight = edgeRight.data();
                }
                if (failed) return false;
                cachedPosition = position;
            }
            double left = 0., right = 0.;
            for (int k = 0; k < width; ++k)
            {
                left += static_cast<double>(kernelLeft[k]) * row[k];
                right += static_cast<double>(kernelRight[k]) * row[k];
            }
            out = {static_cast<float>(left), static_cast<float>(right)};
        }
        fraction += remainder;
        position += static_cast<juce::int64>(step);
        if (fraction >= destination)
        {
            fraction -= destination;
            ++position;
        }
        if (repeat && position >= region.end)
            position = region.begin + (position - region.begin) % (region.end - region.begin);
        return !failed;
    }
    bool failed{};

  private:
    static constexpr unsigned phases = 256;
    static constexpr int pageSize = 4096;
    struct Page
    {
        juce::int64 start = -1;
        juce::AudioBuffer<float> data{2, pageSize};
    };
    juce::AudioFormatReader &decoder;
    const FileLoop region;
    const bool repeat;
    std::uint64_t source, destination, fraction{}, step{}, remainder{};
    juce::int64 cachedPosition = -1;
    std::vector<unsigned> phaseIndex;
    std::vector<float> edgeLeft, edgeRight;
    const float* kernelLeft{};
    const float* kernelRight{};
    juce::int64 position;
    std::array<Page, 3> pages;
    size_t recent{};
    int radius{};
    std::vector<float> weights;
    const juce::AudioBuffer<float>& readPage(juce::int64 start)
    {
        if (pages[recent].start != start)
        {
            size_t other = (recent + 1) % pages.size();
            if (pages[other].start != start)
            {
                const auto last = (other + 1) % pages.size();
                if (pages[last].start == start)
                    other = last;
                else
                {
                    auto &page = pages[other];
                    if (!decoder.read(&page.data, 0, pageSize, start, true, true))
                    {
                        failed = true;
                        return page.data;
                    }
                    page.start = start;
                }
            }
            recent = other;
        }
        return pages[recent].data;
    }
    Stereo sample(juce::int64 index)
    {
        if (index < region.begin || index >= region.end)
        {
            if (!repeat)
                index = std::clamp(index, region.begin, region.end - 1);
            else
            {
                const auto length = region.end - region.begin;
                const auto delta = (index - region.begin) % length;
                index = region.begin + (delta < 0 ? delta + length : delta);
            }
        }
        const auto start = index - index % pageSize;
        const auto& data = readPage(start);
        if (failed) return {};
        const auto offset = static_cast<int>(index - start);
        return {data.getSample(0, offset), data.getSample(decoder.numChannels > 1 ? 1 : 0, offset)};
    }
};
} // namespace
FileLoop FileLoop::read(const juce::ValueTree &node, int slot, int letter)
{
    if (slot < 0 || slot >= 8 || letter < 0 || letter >= 4)
        return {};
    return {static_cast<juce::int64>(node.getProperty(loopKey(slot, letter, "Start"), 0)),
            static_cast<juce::int64>(node.getProperty(loopKey(slot, letter, "End"), 0))};
}
void FileLoop::write(juce::ValueTree &node, int slot, int letter, FileLoop range)
{
    if (slot < 0 || slot >= 8 || letter < 0 || letter >= 4)
        return;
    if (range.valid())
    {
        node.setProperty(loopKey(slot, letter, "Start"), range.begin, nullptr);
        node.setProperty(loopKey(slot, letter, "End"), range.end, nullptr);
    }
    else
    {
        if (selected(node, slot) == letter)
            select(node, slot, -1);
        node.removeProperty(loopKey(slot, letter, "Start"), nullptr);
        node.removeProperty(loopKey(slot, letter, "End"), nullptr);
    }
}
int FileLoop::selected(const juce::ValueTree &node, int slot)
{
    const int letter = node.getProperty(loopKey(slot, -1, "Selected"), -1);
    return read(node, slot, letter).valid() ? letter : -1;
}
void FileLoop::select(juce::ValueTree &node, int slot, int letter)
{
    if (read(node, slot, letter).valid())
    {
        FileAudition::setSlotOffset(node,slot,{});
        node.setProperty(loopKey(slot, -1, "Selected"), letter, nullptr);
    }
    else
        node.removeProperty(loopKey(slot, -1, "Selected"), nullptr);
}
void FileLoop::clearSlot(juce::ValueTree &node, int slot)
{
    for (int k = 0; k < 4; ++k)
        write(node, slot, k, {});
    select(node, slot, -1);
    node.removeProperty(loopKey(slot, -1, "GainDb"), nullptr);
    FileAudition::setSlotOffset(node,slot,{});
}
struct FileAudition::Stream
{
    Stream(const juce::String &sourcePath, double hz, FileLoop section, unsigned token,
           const std::atomic<unsigned> &gen, unsigned expected, std::optional<double> offset)
        : path(sourcePath), rate(hz), loop(section), id(token), generation(gen), startedAt(expected), syncOffset(offset),
          capacity(std::bit_ceil(static_cast<size_t>(std::max(4096., std::ceil(hz * .125))))),
          frames(2 * capacity), mask(frames.size() - 1), thread([this] { produce(); })
    {
    }
    ~Stream()
    {
        stop.store(true, std::memory_order_release);
        seekRevision.fetch_add(1, std::memory_order_release);
        running.store(true, std::memory_order_release);
        notifyProducer();
        if (thread.joinable())
            thread.join();
    }
    const juce::String path;
    const double rate;
    const FileLoop loop;
    const unsigned id;
    const std::atomic<unsigned> &generation;
    const unsigned startedAt;
    const std::optional<double> syncOffset;
    std::atomic<unsigned> seekRevision{}, readyRevision{};
    std::atomic<std::int64_t> seekTo{}, originTime{};
    std::atomic<std::uint64_t> originSequence{};
    const size_t capacity;
    std::vector<Stereo> frames;
    std::atomic<bool> wantCurve{};
    adiview::AtomicSharedPtr<const Curve> published;
    struct Analyser
    {
        explicit Analyser(double rate)
            : n(1 << std::clamp(int(std::lround(std::log2(rate * 4096. / 48000.))), 5, 16)), fft(n),
              bins(rate, n, fft.bins()), input(static_cast<size_t>(n)), magnitude(static_cast<size_t>(fft.bins()))
        {
        }
        int n;
        adi::dsp::Spectrum fft;
        ReferenceBins bins;
        std::vector<float> input, magnitude;
        std::uint64_t last{};
    };
    const size_t mask;
    alignas(64) std::atomic<std::uint64_t> read{}, written{};
    std::atomic<bool> stop{}, running{true}, primed{}, ended{};
    std::atomic<int> failure{};
    std::mutex wakeMutex;
    std::condition_variable wakeCv;
    std::thread thread;
    // Control thread only.
    void notifyProducer()
    {
        { const std::lock_guard lock(wakeMutex); }
        wakeCv.notify_one();
    }
    template <class Predicate>
    void waitProducer(std::chrono::milliseconds timeout, Predicate &&ready)
    {
        std::unique_lock lock(wakeMutex);
        wakeCv.wait_for(lock, timeout, std::forward<Predicate>(ready));
    }
    // Control thread only.
    void enable(bool value)
    {
        running.store(value, std::memory_order_release);
        if (value)
            notifyProducer();
    }
    void publishCurve(std::unique_ptr<Analyser> &analyser, std::uint64_t consumed)
    {
        if (!wantCurve.load())
        {
            if (analyser)
            {
                analyser.reset();
                published.store({});
            }
            return;
        }
        if (!analyser)
            analyser = std::make_unique<Analyser>(rate);
        const auto size = static_cast<size_t>(analyser->n);
        if (consumed < size || consumed - analyser->last < static_cast<std::uint64_t>(rate / 30.))
            return;
        auto result = std::make_shared<Curve>();
        result->endFrame = consumed;
        std::array<double, FileProfile::points> power{};
        for (int ch = 0; ch < 2; ++ch)
        {
            for (size_t i = 0; i < size; ++i)
            {
                const auto frame = frames[(static_cast<size_t>(consumed) - size + i) & mask];
                analyser->input[i] = ch == 0 ? frame.l : frame.r;
            }
            analyser->fft.analyse(analyser->input, analyser->magnitude);
            for (size_t i = 0; i < analyser->bins.count; ++i)
            {
                const auto [lo, hi] = analyser->bins.bounds[i];
                const auto v =
                    *std::max_element(analyser->magnitude.begin() + lo, analyser->magnitude.begin() + hi);
                power[i] += .5 * static_cast<double>(v) * v;
            }
        }
        for (size_t i = 0; i < power.size(); ++i)
            result->db[i] = static_cast<float>(10. * std::log10(std::max(1e-20, power[i])));
        published.store(std::move(result));
        analyser->last = consumed;
    }
    void produce()
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> file(formats.createReaderFor(juce::File(path)));
        if (!file || !std::isfinite(file->sampleRate) || file->sampleRate < 1000. || file->sampleRate > 768000. ||
            file->lengthInSamples <= 0 || file->numChannels == 0)
        {
            failure.store(1);
            ended.store(true);
            return;
        }
        if (loop.valid() && loop.end > file->lengthInSamples)
        {
            failure.store(2);
            ended.store(true);
            return;
        }
        FileCursor cursor(*file, loop, rate);
        std::uint64_t pos = 0;
        const auto prefill = static_cast<size_t>(std::ceil(rate * .04));
        std::unique_ptr<Analyser> analyser;
        bool eof = false;
        unsigned preparedRevision{};
        std::int64_t silentLead{};
        while (!stop.load(std::memory_order_relaxed) && generation.load() == startedAt)
        {
            if (!running.load(std::memory_order_acquire))
            {
                waitProducer(std::chrono::milliseconds(2), [&] {
                    return stop.load(std::memory_order_acquire) || generation.load() != startedAt ||
                           running.load(std::memory_order_acquire);
                });
                continue;
            }
            if (syncOffset)
            {
                const auto requested=seekRevision.load(std::memory_order_acquire);
                if(stop.load(std::memory_order_acquire)) return;
                if(!requested)
                {
                    waitProducer(std::chrono::milliseconds(2), [&] {
                        return stop.load(std::memory_order_acquire) || generation.load() != startedAt ||
                               seekRevision.load(std::memory_order_acquire) != 0u;
                    });
                    continue;
                }
                if(preparedRevision!=requested)
                {
                    const auto start=seekTo.load(std::memory_order_relaxed);
                    cursor.seek(start);
                    silentLead=start<0?-start:0;
                    originTime.store(start,std::memory_order_relaxed);
                    originSequence.store(pos,std::memory_order_relaxed);
                    primed.store(false);
                    ended.store(false);
                    eof=false;
                    preparedRevision=requested;
                }
            }
            const auto consumed = read.load(std::memory_order_acquire);
            publishCurve(analyser, consumed);
            if (eof && consumed == pos)
            {
                if (!syncOffset) return;
                waitProducer(std::chrono::milliseconds(2), [&] {
                    return stop.load(std::memory_order_acquire) || generation.load() != startedAt ||
                           seekRevision.load(std::memory_order_acquire) != preparedRevision;
                });
                continue;
            }
            const auto available = eof ? 0 : capacity - static_cast<size_t>(pos - consumed);
            if (!available)
            {
                waitProducer(std::chrono::milliseconds(8), [&] {
                    return stop.load(std::memory_order_acquire) || generation.load() != startedAt ||
                           (syncOffset && seekRevision.load(std::memory_order_acquire) != preparedRevision);
                });
                continue;
            }
            const auto n = std::min(available, size_t(512));
            const auto leading = static_cast<size_t>(std::min<std::int64_t>(silentLead, static_cast<std::int64_t>(n)));
            for (size_t j = 0; j < leading; ++j) frames[static_cast<size_t>(pos++) & mask] = {};
            silentLead -= static_cast<std::int64_t>(leading);
            for (size_t j = leading; j < n; ++j)
            {
                if (!cursor.next(frames[static_cast<size_t>(pos) & mask]))
                {
                    written.store(pos, std::memory_order_release);
                    if (cursor.failed)
                        failure.store(3);
                    ended.store(true);
                    primed.store(pos != 0);
                    eof = true;
                    break;
                }
                ++pos;
            }
            written.store(pos, std::memory_order_release);
            if (syncOffset)
            {
                if (pos-originSequence.load(std::memory_order_relaxed)>=prefill || eof)
                {
                    primed.store(true);
                    readyRevision.store(preparedRevision,std::memory_order_release);
                }
            }
            else if (pos >= prefill)
                primed.store(true);
        }
    }
};
// A and the pre-trim B are measured over the same five seconds of host time.
// The audio thread only copies frames into a bounded SPSC ring while armed.
struct FileAudition::Match
{
    struct Pair { Stereo a, b; };
    explicit Match(double hz, unsigned streamId) : rate(hz), id(streamId),
        total(static_cast<size_t>(std::llround(5. * hz))),
        ring(std::bit_ceil(static_cast<size_t>(std::max(8192., std::ceil(.25 * hz))))),
        worker([this] { analyse(); }) {}
    ~Match()
    {
        stopping.store(true, std::memory_order_release);
        wakeWorker();
        worker.join();
    }
    const double rate;
    const unsigned id;
    const size_t total;
    std::vector<Pair> ring;
    alignas(64) std::atomic<size_t> written{}, consumed{};
    std::atomic<int> channels{2};
    std::atomic<bool> stopping{};
    std::mutex wakeMutex;
    std::condition_variable wakeCv;
    // Control thread only.
    void wakeWorker()
    {
        { const std::lock_guard lock(wakeMutex); }
        wakeCv.notify_one();
    }
    std::atomic<MatchState> state{MatchState::measuring};
    float resultDb{};
    // This watchdog is polled by the control thread even if the host suspends audio.
    size_t lastWritten{};
    std::chrono::steady_clock::time_point lastProgress = std::chrono::steady_clock::now();
    MatchState poll()
    {
        const auto status = state.load(std::memory_order_acquire);
        if (status != MatchState::measuring)
            return status;
        const auto current = written.load(std::memory_order_acquire);
        const auto now = std::chrono::steady_clock::now();
        if (current != lastWritten)
        {
            lastWritten = current;
            lastProgress = now;
            wakeWorker();
        }
        else if (now - lastProgress >= std::chrono::seconds(2))
            finish(MatchState::interrupted);
        return state.load(std::memory_order_acquire);
    }
    std::thread worker;
    void setFinished(MatchState result) noexcept
    {
        auto expected = MatchState::measuring;
        state.compare_exchange_strong(expected, result, std::memory_order_release);
    }
    // Control thread only.
    void finish(MatchState result)
    {
        setFinished(result);
        wakeWorker();
    }
    void capture(const juce::AudioBuffer<float>& a, const Stream& stream,
                 std::uint64_t rd, std::uint64_t limit, bool ended) noexcept
    {
        const size_t pos = written.load(std::memory_order_relaxed);
        if (pos == total || state.load(std::memory_order_acquire) != MatchState::measuring) return;
        const auto available = static_cast<size_t>(limit - rd);
        if (available == 0 && !ended && pos == 0) return;
        const size_t wanted = std::min(total - pos, static_cast<size_t>(a.getNumSamples()));
        if (available < wanted || wanted > ring.size() - (pos - consumed.load(std::memory_order_acquire)))
        {
            setFinished(available < wanted && ended ? MatchState::tooShort : MatchState::interrupted);
            return;
        }
        const auto* left = a.getReadPointer(0);
        const auto* right = a.getNumChannels() > 1 ? a.getReadPointer(1) : nullptr;
        if (!pos) channels.store(right ? 2 : 1, std::memory_order_relaxed);
        for (size_t i = 0; i < wanted; ++i)
        {
            const auto b = stream.frames[(static_cast<size_t>(rd) + i) & stream.mask];
            if (right)
                ring[(pos + i) & (ring.size() - 1)] = {{left[i], right[i]}, b};
            else
                ring[(pos + i) & (ring.size() - 1)] = {{left[i], 0.f}, {.5f * (b.l + b.r), 0.f}};
        }
        written.store(pos + wanted, std::memory_order_release);
    }
    void analyse()
    {
        const std::array weights{1.,1.};
        std::array<adi::dsp::LoudnessMeter,2> meters;
        std::array<std::array<float,512>,4> planes;
        std::array<const float*,4> ptrs{planes[0].data(),planes[1].data(),planes[2].data(),planes[3].data()};
        size_t pos = 0;
        while (!stopping.load(std::memory_order_acquire) && state.load(std::memory_order_acquire) == MatchState::measuring)
        {
            const size_t available = written.load(std::memory_order_acquire) - pos;
            if (!available)
            {
                std::unique_lock lock(wakeMutex);
                wakeCv.wait_for(lock, std::chrono::milliseconds(4), [&] {
                    return stopping.load(std::memory_order_acquire) ||
                           state.load(std::memory_order_acquire) != MatchState::measuring ||
                           written.load(std::memory_order_acquire) != pos;
                });
                continue;
            }
            if (!pos)
                for (auto& meter : meters)
                    meter.prepare(rate, std::span(weights).first(static_cast<size_t>(channels.load())), false);
            const size_t n = std::min(planes[0].size(), available);
            for (size_t i = 0; i < n; ++i)
            {
                const auto f = ring[(pos + i) & (ring.size() - 1)];
                planes[0][i]=f.a.l; planes[1][i]=f.a.r; planes[2][i]=f.b.l; planes[3][i]=f.b.r;
            }
            pos += n;
            consumed.store(pos,std::memory_order_release);
            meters[0].process(ptrs.data(),static_cast<int>(n));
            meters[1].process(ptrs.data()+2,static_cast<int>(n));
            if (pos == total)
            {
                const double diff = meters[0].readings().integrated - meters[1].readings().integrated;
                if (std::isfinite(diff))
                {
                    resultDb = static_cast<float>(std::round(std::clamp(diff, -24., 6.) * 10.) / 10.);
                    setFinished(MatchState::matched);
                }
                else setFinished(MatchState::belowGate);
                return;
            }
        }
    }
};
FileAudition::FileAudition() = default;
FileAudition::~FileAudition() { close(); }
void FileAudition::replace(std::unique_ptr<Stream> replacement)
{
    detachMatch();
    auto *old = current.exchange(replacement.get());
    while (old && reading.load() == old)
        std::this_thread::yield();
    owner = std::move(replacement);
}
void FileAudition::configure(const juce::String &path, double hz, FileLoop bounds, bool hearFile,
                             bool keepRunning, std::optional<double> syncOffset)
{
    if (!juce::File::isAbsolutePath(path) || !std::isfinite(hz) || hz < 1000. || hz > 768000. ||
        juce::File(path).hasFileExtension("adiguide"))
    {
        close();
        return;
    }
    const auto gen = generation.load();
    if(syncOffset && !std::isfinite(*syncOffset))syncOffset.reset();
    if(syncOffset)bounds={};
    const bool replay = owner && !syncOffset && hearFile && owner->ended.load() && owner->read.load() == owner->written.load();
    if (!owner || owner->path != path || owner->rate != hz || owner->loop != bounds || owner->startedAt != gen ||
        owner->syncOffset != syncOffset || replay)
    {
        if (!hearFile && !keepRunning)
        {
            close();
            return;
        }
        replace(std::make_unique<Stream>(path, hz, bounds, ++serial, generation, gen,syncOffset));
    }
    owner->enable(hearFile || keepRunning || match != nullptr);
    hear.store(hearFile);
    keep.store(keepRunning);
    command.store(gen);
    timeline.store(syncOffset.has_value() && (hearFile || keepRunning));
    if (hearFile || keepRunning || match != nullptr)
        active.store(true);
}
std::optional<double> FileAudition::slotOffset(const juce::ValueTree& node,int slot)
{
    const auto property=loopKey(slot,-1,"SyncSeconds");
    if(!node.hasProperty(property))return {};
    const double value=node[property];
    return std::isfinite(value) && std::abs(value)<1.e9 ? std::optional(value) : std::nullopt;
}
void FileAudition::setSlotOffset(juce::ValueTree& node,int slot,std::optional<double> value)
{
    if(slot<0 || slot>=8)return;
    const auto property=loopKey(slot,-1,"SyncSeconds");
    if(value && std::isfinite(*value) && std::abs(*value)<1.e9)
    {
        FileLoop::select(node,slot,-1);
        node.setProperty(property,*value,nullptr);
    }
    else node.removeProperty(property,nullptr);
}
float FileAudition::slotGain(const juce::ValueTree &node, int slot)
{
    const double db = node.getProperty(loopKey(slot,-1,"GainDb"), 0.);
    return std::isfinite(db) ? static_cast<float>(std::clamp(db,-24.,6.)) : 0.f;
}
void FileAudition::setSlotGain(juce::ValueTree &node, int slot, double db)
{
    if (slot >= 0 && slot < 8 && std::isfinite(db))
        node.setProperty(loopKey(slot,-1,"GainDb"), std::round(std::clamp(db,-24.,6.)*10.)/10., nullptr);
}
void FileAudition::setGain(double db) noexcept
{
    const auto linear = static_cast<float>(std::pow(10., (std::isfinite(db) ? std::clamp(db,-24.,6.) : 0.) / 20.));
    requestedGain.store(linear,std::memory_order_relaxed);
}
void FileAudition::detachMatch()
{
    auto *previousMatch = publishedMatch.exchange(nullptr);
    while (previousMatch && readingMatch.load() == previousMatch) std::this_thread::yield();
    match.reset();
}
void FileAudition::cancelMatch()
{
    if (!match) return;
    detachMatch();
    if (owner)
    {
        const bool running = hear.load() || keep.load();
        timeline.store(owner->syncOffset.has_value() && running);
        owner->enable(running);
    }
}
void FileAudition::startMatch(const juce::String &path, double hz, FileLoop loop, bool hearFile, bool keepRunning,
                              std::optional<double> syncOffset)
{
    // Prime a fresh reader if necessary without ever switching the monitor to B.
    configure(path, hz, loop, hearFile, true,syncOffset);
    if (!owner) return;
    if (owner->ended.load() && owner->read.load() == owner->written.load())
    {
        close();
        configure(path, hz, loop, hearFile, true,syncOffset);
        if (!owner) return;
    }
    detachMatch();
    match = std::make_unique<Match>(hz, owner->id);
    publishedMatch.store(match.get());
    keep.store(keepRunning);
    active.store(true);
}
FileAudition::MatchResult FileAudition::matchResult() const noexcept
{
    if (!match || !owner || owner->startedAt != generation.load()) return {};
    const auto state = match->poll();
    return {state, state == MatchState::matched ? match->resultDb : 0.f};
}
void FileAudition::close()
{
    reset();
    replace(nullptr);
}
void FileAudition::reset() noexcept
{
    generation.fetch_add(1);
    sync.invalidate();
    timeline.store(false);
    hear.store(false);
    keep.store(false);
}
void FileAudition::showLiveCurve(bool value)
{
    if (owner)
        owner->wantCurve.store(value);
}
std::shared_ptr<const FileAudition::Curve> FileAudition::liveCurve() const
{
    return owner ? owner->published.load() : nullptr;
}
bool FileAudition::ready() const noexcept { return owner && owner->primed.load(); }
size_t FileAudition::bufferedFrames() const noexcept
{
    if (!owner)
        return 0;
    const auto rd = owner->read.load();
    return static_cast<size_t>(owner->written.load() - rd);
}
bool FileAudition::hearing() const noexcept
{
    return owner && hear.load() && command.load() == generation.load() &&
           (owner->syncOffset || !owner->ended.load() || owner->read.load() != owner->written.load());
}
juce::String FileAudition::error() const
{
    if (!owner)
        return {};
    switch (owner->failure.load())
    {
    case 1:
        return "Cannot read this reference audio";
    case 2:
        return "Loop exceeds the reference length";
    case 3:
        return "Reference audio read failed";
    default:
        return {};
    }
}
void FileAudition::resetAudio() noexcept
{
    mix = transitionMix = 0.;
    previous[0] = previous[1] = 0.;
    transition[0] = transition[1] = 0.;
    fadingDry = false;
    gainSteps = 0;
    expectedSong.reset();
}
void FileAudition::process(juce::AudioBuffer<float> &audio, double hz, bool offline,
                           std::optional<std::int64_t> playingSample) noexcept
{
    juce::ScopedNoDenormals noDenormals;
    if(sync.armed())sync.capture(audio,hz,offline?std::nullopt:playingSample);
    if (!active.load(std::memory_order_acquire) && mix == 0. && transitionMix == 0.)
        return;
    if (offline)
    {
        mix = transitionMix = 0.;
        previous[0] = previous[1] = 0.;
        return;
    }
    auto *stream = current.load();
    reading.store(stream);
    if (stream != current.load())
        stream = nullptr;
    const bool valid = stream && stream->rate == hz && generation.load() == command.load();
    bool wanted = valid && hear.load();
    bool follow = valid && (keep.load() || publishedMatch.load());
    const auto streamId = stream ? stream->id : 0;
    if (streamId != lastSerial)
    {
        transition[0] = previous[0];
        transition[1] = previous[1];
        transitionMix = (previous[0] != 0. || previous[1] != 0.) ? 1. : 0.;
        mix = 0.;
        gain = gainDestination = requestedGain.load(std::memory_order_relaxed);
        gainSteps = 0;
        lastSerial = streamId;
        expectedSong.reset();
    }
    std::uint64_t rd = valid ? stream->read.load(std::memory_order_relaxed) : 0;
    auto limit = valid && stream->primed.load() ? stream->written.load(std::memory_order_acquire) : rd;
    const bool ended = valid && stream->ended.load();
    if(valid && stream->syncOffset)
    {
        if(!playingSample || std::abs(static_cast<double>(*playingSample))>1.e15)
        {
            expectedSong.reset();
            wanted=follow=false;
            limit=rd;
            stream->running.store(false,std::memory_order_relaxed);
        }
        else if(wanted || follow)
        {
            const auto target=*playingSample+static_cast<std::int64_t>(std::llround(*stream->syncOffset*hz));
            if(!expectedSong || *expectedSong!=*playingSample)
            {
                rd=stream->written.load(std::memory_order_acquire);
                stream->seekTo.store(target,std::memory_order_relaxed);
                stream->seekRevision.fetch_add(1,std::memory_order_release);
                stream->running.store(true,std::memory_order_release);
            }
            expectedSong=*playingSample+audio.getNumSamples();
            if(stream->readyRevision.load(std::memory_order_acquire)!=stream->seekRevision.load())
                limit=rd;
            else
            {
                limit=stream->written.load(std::memory_order_acquire);
                const auto delta=static_cast<std::uint64_t>(std::max<std::int64_t>(0,target-stream->originTime.load()));
                rd=std::clamp(stream->originSequence.load()+delta,rd,limit);
            }
        }
    }
    auto *capture = valid ? publishedMatch.load() : nullptr;
    if (capture)
    {
        readingMatch.store(capture);
        if (capture == publishedMatch.load() && capture->id == stream->id &&
            capture->state.load() == MatchState::measuring)
        {
            capture->capture(audio,*stream,rd,limit,ended);
            follow = true;
        }
        readingMatch.store(nullptr);
    }
    const auto ramp = 1. / std::max(1., std::round(.035 * hz));
    if (follow && !wanted && mix == 0. && transitionMix == 0.)
    {
        rd += std::min(static_cast<std::uint64_t>(audio.getNumSamples()), limit - rd);
        stream->read.store(rd, std::memory_order_release);
        reading.store(nullptr);
        return;
    }
    const double targetGain = requestedGain.load(std::memory_order_relaxed);
    if (targetGain != gainDestination)
    {
        gainDestination = targetGain;
        gainSteps = std::max(1, static_cast<int>(std::lround(.020 * hz)));
        gainIncrement = (gainDestination - gain) / gainSteps;
    }
    auto *left = audio.getWritePointer(0);
    auto *right = audio.getNumChannels() > 1 ? audio.getWritePointer(1) : nullptr;
    for (int n = 0; n < audio.getNumSamples(); ++n)
    {
        const bool use = rd < limit && (wanted || follow || mix > 0.);
        Stereo b{};
        if (use)
            b = stream->frames[static_cast<size_t>(rd++) & stream->mask];
        const double target =
            use && wanted ? (ended ? std::min(1., static_cast<double>(limit - rd) * ramp) : 1.) : 0.;
        if (!use && mix > 0. && !fadingDry)
        {
            transition[0] = previous[0];
            transition[1] = previous[1];
            transitionMix = 1.;
            mix = 0.;
        }
        fadingDry = !use;
        mix += std::clamp(target - mix, -ramp, ramp);
        transitionMix = std::max(0., transitionMix - ramp);
        if (gainSteps > 0)
            gain = --gainSteps == 0 ? gainDestination : gain + gainIncrement;
        const auto a = left[n];
        previous[0] =
            mix * (gain * (right ? b.l : .5 * (static_cast<double>(b.l) + b.r)) - a) + transition[0] * transitionMix;
        if (mix > 0. || transitionMix > 0.)
            left[n] = static_cast<float>(a + previous[0]);
        if (right)
        {
            previous[1] = mix * (gain * b.r - right[n]) + transition[1] * transitionMix;
            if (mix > 0. || transitionMix > 0.)
                right[n] = static_cast<float>(right[n] + previous[1]);
        }
        if (!use && mix == 0. && transitionMix == 0.)
            break;
    }
    if (valid)
        stream->read.store(rd, std::memory_order_release);
    if (!wanted && !follow && mix == 0. && transitionMix == 0.)
    {
        active.store(false);
        if (hear.load() || keep.load() || publishedMatch.load())
            active.store(true);
    }
    if (ended && !stream->syncOffset && rd == limit && mix == 0. && transitionMix == 0. && current.load() == stream)
    {
        active.store(false);
        if (current.load() != stream)
            active.store(true);
    }
    reading.store(nullptr);
}
} // namespace adi::view
