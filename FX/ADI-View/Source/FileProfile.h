#pragma once
#include "../Analysis/AtomicSharedPtr.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_data_structures/juce_data_structures.h>
#include <array>
#include <atomic>
#include <thread>

namespace adi::view
{
// Fixed frequencies let a file keep its native rate. The graph aligns its
// curve to a host running on a different clock.
struct FileProfile
{
    static constexpr size_t points=240;
    std::array<float,points> average {},low {},high {};
    double sampleRate {},seconds {};
    juce::int64 sourceFrames {};
    juce::String name,error;
    std::uint64_t windows {};
    static double frequency(size_t index) noexcept;
    bool usable() const noexcept { return windows!=0 && error.isEmpty(); }
    bool saveGuide(const juce::File&) const;
    static FileProfile readGuide(const juce::File&);
};
struct ReferenceBins
{
    ReferenceBins(double rate,int samples,int binCount);
    std::array<std::pair<int,int>,FileProfile::points> bounds {};
    size_t count {};
};
class ProfileReader
{
public:
    explicit ProfileReader(juce::File);
    ~ProfileReader();
    std::atomic<double> sourceRate {};
    std::atomic<juce::int64> sourceLength {};
    std::shared_ptr<const FileProfile> get() const { return result.load(); }
private:
    std::atomic<bool> cancelled {};
    adiview::AtomicSharedPtr<const FileProfile> result;
    std::thread thread;
};

class ReferenceBank
{
public:
    static constexpr int capacity = 8;
    static int selected(const juce::ValueTree&);
    static juce::Identifier pathKey(int index);
    void select(int index, const juce::String& path);
    bool poll();
    std::pair<juce::int64,double> metadata() const
    {
        if(reader) return {reader->sourceLength.load(),reader->sourceRate.load()};
        const auto& profile=entries[active].profile;
        return profile ? std::pair{profile->sourceFrames,profile->sampleRate} : std::pair<juce::int64,double>{};
    }
    bool loading() const noexcept { return reader != nullptr; }
    std::shared_ptr<const FileProfile> picture() const { return entries[active].profile; }

private:
    struct Entry
    {
        juce::String path;
        juce::Time modified;
        juce::int64 size {};
        std::shared_ptr<const FileProfile> profile;
    };
    std::array<Entry, capacity> entries;
    size_t active {};
    std::unique_ptr<ProfileReader> reader;
};
}
