#include "ReferenceSync.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <pffft.h>
#include <span>
#include <thread>
#include <vector>

namespace adi::view
{
namespace
{
constexpr int featureRate = 2000;
constexpr int listenSeconds = 10;
constexpr int signatureSize = featureRate * listenSeconds;
struct Feature
{
    float wave{}, energy{};
};

// Both streams use the same time grid even when the file and the project have different rates.
struct FeatureSampler
{
    explicit FeatureSampler(double hz) : rate(hz), boundary(endOf(1)) {}
    const double rate;
    std::int64_t frames{}, bins{}, first{};
    std::int64_t endOf(std::int64_t index) const noexcept
    {
        return static_cast<std::int64_t>(std::llround(index * (rate / featureRate)));
    }
    std::int64_t boundary;
    double wave{}, energy{};
    template <class Sink> void consume(const float *l, const float *r, int n, Sink &&emit)
    {
        int i = 0;
        while (i < n)
        {
            const int take = static_cast<int>(std::min<std::int64_t>(n - i, boundary - frames));
            for (int k = 0; k < take; ++k)
            {
                const float left = l[i + k], right = r[i + k];
                wave += static_cast<double>(left) + right;
                energy += static_cast<double>(left) * left + static_cast<double>(right) * right;
            }
            frames += take;
            i += take;
            if (frames == boundary)
            {
                const double scale = .5 / static_cast<double>(frames - first);
                const Feature f{static_cast<float>(wave * scale), static_cast<float>(energy * scale)};
                first = frames;
                boundary = endOf(++bins + 1);
                wave = energy = 0.;
                if (!emit(f))
                    break;
            }
        }
    }
};
struct Peak
{
    double score{};
    std::int64_t index{};
};
struct Candidates
{
    std::array<Peak, 5> peaks{};
    void consider(double score, std::int64_t index)
    {
        if (score <= peaks.back().score)
            return;
        for (auto &peak : peaks)
            if (peak.score > 0. && std::abs(index - peak.index) < featureRate / 10)
            {
                if (peak.score >= score)
                    return;
                peak = {score, index};
                sort();
                return;
            }
        peaks.back() = {score, index};
        sort();
    }
    void sort()
    {
        std::sort(peaks.begin(), peaks.end(), [](Peak a, Peak b) { return a.score > b.score; });
    }
    bool distinct(double floor, double ratio) const
    {
        return peaks[0].score >= floor && peaks[1].score < peaks[0].score * ratio;
    }
};
struct Correlator
{
    using Buf = std::unique_ptr<float, decltype(&pffft_aligned_free)>;
    explicit Correlator(std::span<const float> query, int size)
        : n(size), q(static_cast<int>(query.size())),
          fft(pffft_new_setup(n, PFFFT_REAL), pffft_destroy_setup), a(allocate()), b(allocate()),
          scratch(allocate())
    {
        if (!good())
            return;
        double mean = 0.;
        for (float x : query)
            mean += x;
        mean /= q;
        for (int i = 0; i < q; ++i)
        {
            const auto x = static_cast<float>(query[static_cast<size_t>(i)] - mean);
            a.get()[i] = x;
            power += static_cast<double>(x) * x;
        }
        std::fill(a.get() + q, a.get() + n, 0.f);
        pffft_transform_ordered(fft.get(), a.get(), a.get(), scratch.get(), PFFFT_FORWARD);
    }
    bool good() const { return fft && a && b && scratch; }
    void scan(std::span<const float> chunk, std::int64_t first, int indexStep, Candidates &result)
    {
        if (!good() || !std::isfinite(power) || power < 1e-12 || chunk.size() < static_cast<size_t>(q))
            return;
        const int m = static_cast<int>(chunk.size());
        std::copy(chunk.begin(), chunk.end(), b.get());
        std::fill(b.get() + m, b.get() + n, 0.f);
        pffft_transform_ordered(fft.get(), b.get(), b.get(), scratch.get(), PFFFT_FORWARD);
        b.get()[0] *= a.get()[0];
        b.get()[1] *= a.get()[1];
        for (int i = 2; i < n; i += 2)
        {
            const float re = b.get()[i], im = b.get()[i + 1];
            b.get()[i] = re * a.get()[i] + im * a.get()[i + 1];
            b.get()[i + 1] = im * a.get()[i] - re * a.get()[i + 1];
        }
        pffft_transform_ordered(fft.get(), b.get(), b.get(), scratch.get(), PFFFT_BACKWARD);
        double sum = 0., sq = 0.;
        for (int i = 0; i < q; ++i)
        {
            const double v = chunk[static_cast<size_t>(i)];
            sum += v;
            sq += v * v;
        }
        for (int i = 0; i <= m - q; ++i)
        {
            const double variance = sq - sum * sum / q;
            if (variance > 1e-12)
                result.consider(std::abs(b.get()[i]) / (n * std::sqrt(power * variance)),
                                first + i * indexStep);
            if (i < m - q)
            {
                const double old = chunk[static_cast<size_t>(i)], next = chunk[static_cast<size_t>(i + q)];
                sum += next - old;
                sq += next * next - old * old;
            }
        }
    }
    int n, q;
    std::unique_ptr<PFFFT_Setup, decltype(&pffft_destroy_setup)> fft;
    Buf allocate() const
    {
        return {static_cast<float *>(pffft_aligned_malloc(sizeof(float) * n)), pffft_aligned_free};
    }
    Buf a, b, scratch;
    double power{};
};
void unpack(std::span<const Feature> data, std::vector<float> &wave, std::vector<float> &envelope)
{
    wave.resize(data.size());
    envelope.resize(data.size() / 20);
    double energy = 0.;
    for (size_t i = 0; i < data.size(); ++i)
    {
        wave[i] = data[i].wave;
        energy += data[i].energy;
        if (i % 20 == 19)
        {
            envelope[i / 20] = static_cast<float>(std::log(std::max(1e-8, energy / 20.)));
            energy = 0.;
        }
    }
}
} // namespace
struct ReferenceSync::Search
{
    Search(juce::String path, double hz)
        : filePath(std::move(path)), sampler(hz), query(signatureSize), worker([this] { run(); })
    {
    }
    ~Search()
    {
        state.store(State::interrupted, std::memory_order_release);
        wakeWorker();
        worker.join();
    }
    const juce::String filePath;
    FeatureSampler sampler;
    std::vector<Feature> query;
    std::atomic<std::size_t> progress{};
    std::atomic<State> state{State::listening};
    std::int64_t firstFrame{};
    std::optional<std::int64_t> expected;
    std::chrono::steady_clock::time_point lastProgress = std::chrono::steady_clock::now();
    size_t lastCount{};
    double offset{};
    std::mutex wakeMutex;
    std::condition_variable wakeCv;
    std::thread worker;
    // Control thread only.
    void wakeWorker()
    {
        { const std::lock_guard lock(wakeMutex); }
        wakeCv.notify_one();
    }
    void markInterrupted() noexcept
    {
        auto listening = State::listening;
        state.compare_exchange_strong(listening, State::interrupted, std::memory_order_release);
    }
    void add(const juce::AudioBuffer<float> &a, double hz, std::optional<std::int64_t> position) noexcept
    {
        if (state.load(std::memory_order_acquire) != State::listening)
            return;
        if (!position || hz != sampler.rate ||
            (expected && std::abs(static_cast<double>(*position) - *expected) > 64.))
        {
            markInterrupted();
            return;
        }
        if (!expected)
            firstFrame = *position;
        if (*position > INT64_MAX - a.getNumSamples())
        {
            markInterrupted();
            return;
        }
        expected = *position + a.getNumSamples();
        auto count = progress.load(std::memory_order_relaxed);
        sampler.consume(a.getReadPointer(0), a.getReadPointer(a.getNumChannels() > 1 ? 1 : 0),
                        a.getNumSamples(),
                        [&](Feature x)
                        {
                            query[count++] = x;
                            return count < query.size();
                        });
        progress.store(count, std::memory_order_release);
        if (count == query.size())
        {
            auto listening = State::listening;
            state.compare_exchange_strong(listening, State::searching, std::memory_order_release);
        }
    }
    State poll()
    {
        auto current = state.load(std::memory_order_acquire);
        if (current == State::listening)
        {
            const auto count = progress.load(std::memory_order_acquire);
            const auto now = std::chrono::steady_clock::now();
            if (count != lastCount)
            {
                lastCount = count;
                lastProgress = now;
            }
            else if (now - lastProgress > std::chrono::seconds(2))
            {
                markInterrupted();
                wakeWorker();
            }
            current = state.load(std::memory_order_acquire);
        }
        if (current != State::listening)
            wakeWorker();
        return current;
    }
    void finish(State s)
    {
        auto searching = State::searching;
        state.compare_exchange_strong(searching, s, std::memory_order_release);
    }
    void run()
    {
        {
            std::unique_lock lock(wakeMutex);
            while (state.load(std::memory_order_acquire) == State::listening)
                wakeCv.wait_for(lock, std::chrono::milliseconds(5), [&] {
                    return state.load(std::memory_order_acquire) != State::listening;
                });
        }
        if (state.load(std::memory_order_acquire) != State::searching)
            return;
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> file(formats.createReaderFor(juce::File(filePath)));
        if (!file || !std::isfinite(file->sampleRate) || file->sampleRate < featureRate ||
            file->sampleRate > 768000. || !file->numChannels)
        {
            finish(State::unreadable);
            return;
        }
        if (file->lengthInSamples < static_cast<std::int64_t>(std::llround(file->sampleRate * listenSeconds)))
        {
            finish(State::noMatch);
            return;
        }
        std::vector<float> wave, envelope;
        unpack(query, wave, envelope);
        Correlator waveform(wave, 65536), energy(envelope, 4096);
        if (!waveform.good() || !energy.good())
        {
            finish(State::unreadable);
            return;
        }
        if (!(waveform.power > 1e-9 || energy.power > .25))
        {
            finish(State::noMatch);
            return;
        }
        Candidates wavePeaks, energyPeaks;
        constexpr size_t advance = 40000;
        std::vector<Feature> chunk;
        chunk.reserve(signatureSize + advance);
        std::int64_t base = 0;
        const auto scan = [&]
        {
            unpack(chunk, wave, envelope);
            waveform.scan(wave, base, 1, wavePeaks);
            energy.scan(envelope, base, 20, energyPeaks);
        };
        FeatureSampler fileSampler(file->sampleRate);
        juce::AudioBuffer<float> block(2, 8192);
        for (std::int64_t at = 0; at < file->lengthInSamples && state.load() == State::searching;)
        {
            const int n =
                static_cast<int>(std::min<std::int64_t>(block.getNumSamples(), file->lengthInSamples - at));
            if (!file->read(&block, 0, n, at, true, true))
            {
                finish(State::unreadable);
                return;
            }
            fileSampler.consume(block.getReadPointer(0), block.getReadPointer(file->numChannels > 1 ? 1 : 0),
                                n,
                                [&](Feature f)
                                {
                                    chunk.push_back(f);
                                    if (chunk.size() == signatureSize + advance)
                                    {
                                        scan();
                                        chunk.erase(chunk.begin(), chunk.begin() + advance);
                                        base += advance;
                                    }
                                    return true;
                                });
            at += n;
        }
        if (state.load() != State::searching)
            return;
        if (chunk.size() >= signatureSize)
            scan();
        const bool useWave = wavePeaks.distinct(.35, .91);
        if (!useWave && !energyPeaks.distinct(.80, .88))
        {
            finish(State::noMatch);
            return;
        }
        const auto index = (useWave ? wavePeaks : energyPeaks).peaks.front().index;
        offset = static_cast<double>(index) / featureRate - static_cast<double>(firstFrame) / sampler.rate;
        finish(State::matched);
    }
};
ReferenceSync::ReferenceSync() = default;
ReferenceSync::~ReferenceSync() { cancel(); }
void ReferenceSync::cancel()
{
    auto *old = published.exchange(nullptr);
    while (old && reading.load() == old)
        std::this_thread::yield();
    owner.reset();
}
void ReferenceSync::start(const juce::String &path, double rate)
{
    cancel();
    if (!juce::File::isAbsolutePath(path) || !std::isfinite(rate) || rate < featureRate || rate > 768000.)
        return;
    startedAt = generation.load(std::memory_order_relaxed);
    owner = std::make_unique<Search>(path, rate);
    published.store(owner.get());
}
void ReferenceSync::capture(const juce::AudioBuffer<float> &a, double rate,
                            std::optional<std::int64_t> playingSample) noexcept
{
    auto *ptr = published.load();
    if (!ptr)
        return;
    reading.store(ptr);
    if (published.load() == ptr && a.getNumChannels() > 0)
        ptr->add(a, rate, playingSample);
    reading.store(nullptr);
}
ReferenceSync::Result ReferenceSync::poll()
{
    if (!owner)
        return {};
    if (startedAt != generation.load(std::memory_order_relaxed))
        return {State::interrupted, {}};
    const auto state = owner->poll();
    return {state, state == State::matched ? owner->offset : 0.};
}
} // namespace adi::view
