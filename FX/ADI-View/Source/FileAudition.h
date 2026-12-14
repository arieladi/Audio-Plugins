#pragma once

#include "FileProfile.h"
#include "ReferenceSync.h"
#include <juce_data_structures/juce_data_structures.h>
#include <atomic>
#include <memory>
#include <utility>

namespace adi::view
{
// Source-frame coordinates. End is exclusive. An empty range plays the whole file once.
struct FileLoop
{
    juce::int64 begin{}, end{};
    bool valid() const noexcept { return begin >= 0 && end > begin; }
    bool operator==(const FileLoop &) const = default;
    static FileLoop read(const juce::ValueTree &, int slot, int letter);
    static void write(juce::ValueTree &, int slot, int letter, FileLoop);
    static int selected(const juce::ValueTree &, int slot);
    static void select(juce::ValueTree &, int slot, int letter);
    static void clearSlot(juce::ValueTree &, int slot);
};

class FileAudition
{
  public:
    FileAudition();
    ~FileAudition();
    // Control thread only. One reader for the selected slot, created on explicit demand.
    void configure(const juce::String &path, double hostRate, FileLoop, bool hearFile, bool keepRunning,
                   std::optional<double> syncOffset = {});
    ReferenceSync sync;
    bool needsTransport() const noexcept { return sync.armed() || timeline.load(std::memory_order_relaxed); }
    static std::optional<double> slotOffset(const juce::ValueTree &, int slot);
    static void setSlotOffset(juce::ValueTree &, int slot, std::optional<double>);
    enum class MatchState { idle, measuring, matched, belowGate, tooShort, interrupted };
    struct MatchResult { MatchState state{}; float gainDb{}; };
    void startMatch(const juce::String &path, double hostRate, FileLoop, bool hearFile, bool keepRunning,
                    std::optional<double> syncOffset = {});
    MatchResult matchResult() const noexcept;
    void cancelMatch();
    static float slotGain(const juce::ValueTree &, int slot);
    static void setSlotGain(juce::ValueTree &, int slot, double db);
    void setGain(double db) noexcept;
    void close();
    struct Curve
    {
        std::uint64_t endFrame{};
        std::array<float, FileProfile::points> db{};
    };
    void showLiveCurve(bool);
    std::shared_ptr<const Curve> liveCurve() const;
    bool ready() const noexcept;
    std::size_t bufferedFrames() const noexcept;
    juce::String error() const;
    bool hearing() const noexcept;
    bool hasSession() const noexcept { return command.load() == generation.load(); }
    // Host state, rate and lifecycle changes invalidate a monitor command without waiting for I/O.
    void reset() noexcept;
    // Audio thread only. Clears transient crossfade/transition tails on host reset or bypass.
    void resetAudio() noexcept;
    // Audio thread only. The original input is preserved on the analysis tap and in offline exports.
    void process(juce::AudioBuffer<float> &, double hostRate, bool offline,
                 std::optional<std::int64_t> playingSample = {}) noexcept;

  private:
    struct Stream;
    struct Match;
    std::unique_ptr<Match> match;
    std::atomic<Match *> publishedMatch{}, readingMatch{};
    std::atomic<float> requestedGain{1.f};
    double gain{1.}, gainDestination{1.}, gainIncrement{};
    int gainSteps{};
    void detachMatch();
    std::unique_ptr<Stream> owner;
    std::atomic<Stream *> current{}, reading{};
    std::atomic<unsigned> generation{1}, command{};
    std::atomic<bool> hear{}, keep{}, active{}, timeline{};
    std::optional<std::int64_t> expectedSong;
    unsigned serial{}, lastSerial{};
    double mix{}, previous[2]{}, transition[2]{}, transitionMix{};
    bool fadingDry{};
    void replace(std::unique_ptr<Stream>);
};
} // namespace adi::view
