#pragma once

#include "SpectralShelfPlan.h"
#include "../ThirdParty/ZLEqualizer/zldsp_fft/src/zldsp_fft_rfft.hpp"
#include <hwy/aligned_allocator.h>

#include <bit>
#include <complex>
#include <memory>

namespace adi_q::spectral_internal
{
// Stereo shelf corrections share a detector clock and a partitioned
// convolution. The caller delays the dry path and adds the returned change.
class SpectralShelfFIR
{
    using Complex = std::complex<float>;
    template<class T> using Aligned = std::vector<T, hwy::AlignedAllocator<T>>;

public:
    struct BandSettings
    {
        SpectralDynamics::Band band;
        float attack = 0.0f, release = 0.0f;
        int id = 0;
    };
    SpectralShelfFIR(double hostRate, double workingRate, SpectralDynamics::Resolution resolution,
                     int bandCapacity = 1, bool quarterClock = false);
    void setBand(const SpectralDynamics::Band&, float attack, float release) noexcept;
    bool setBands(std::span<const BandSettings> settings) noexcept;
    void reset() noexcept;
    std::array<float, 2> process(const std::array<float, 2>& input,
                                 const std::array<float, 2>& key) noexcept;
    int delay() const noexcept { return impulseSize / 2 + hop + workFrames; }
    std::uint64_t displayRevision() const noexcept { return publishedFrames; }
    void addDisplay(std::array<float, SpectralDynamics::displayBinCount>& curve,
                    std::array<float, SpectralDynamics::bandCount>& peaks) const noexcept;

private:
    enum class Job { idle, key, envelope, curve, inverse, taper, partition, input, sum, output, publish };
    void startPartition() noexcept;
    void runJob() noexcept;
    void transformKeyChannel() noexcept;
    void windowImpulse() noexcept;
    void transformPartition() noexcept;
    void sumPartition() noexcept;
    void finishOutput() noexcept;

    const double hostRate, workingRate;
    const int hop, workFrames, partitionBins, keySize, keyPeriod, impulseSize, partitions, keyRingSize;
    const int scheduleMask, jobsPerTick;
    zldsp::fft::RFFT<float> keyFFT, designFFT, partitionFFT;
    struct BandSlot
    {
        SpectralShelfPlan plan;
        BandSettings current;
        bool active = false;
    };
    std::vector<BandSlot> bands;
    std::vector<float> endpointDb, baseDb;
    std::array<BandSlot*, SpectralDynamics::bandCount> activeSlots {};
    int activeBands = 0;
    std::array<Aligned<float>, 2> inputRing, keyRing, keyFrame, sourceFrame, result, previousResult, future;
    std::array<std::vector<Aligned<Complex>>, 2> sources;
    std::vector<Aligned<Complex>> filters, previousFilters;
    Aligned<float> keyWindow, keyPower, buffer, impulse, taper;
    Aligned<Complex> keyBins, response, sum;
    std::int64_t clock = 0;
    std::uint64_t publishedFrames = 0;
    std::array<int, SpectralDynamics::displayBinCount> displayBins {};
    int write = 0, keyWrite = 0, cursor = 0, publishAt = 0;
    int channel = 0, part = 0, section = 0;
    bool oldFilter = false, needsDetection = false, ramp = false, dirty = true;
    Job job = Job::idle;
};
}
