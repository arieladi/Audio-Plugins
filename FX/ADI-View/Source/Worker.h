#pragma once
#include "Processor.h"
#include "SourceRows.h"
#include "ScopeAcquisition.h"
#include "BandAnalysis.h"
#include "../Classic/ClassicState.h"
#include "../Analysis/ViewAnalysis.h"
#include <condition_variable>
#include <map>
#include <thread>

namespace adi::view
{
inline constexpr std::uint32_t classicScopeDemand=1u<<16;
inline constexpr std::uint32_t sumScopeDemand=1u<<17, differenceScopeDemand=1u<<18, configuredScopeDemand=1u<<19, filteredAnalysisDemand=1u<<20, configuredSpectrumDemand=1u<<21, configuredSpectrogramDemand=1u<<22;
struct SpectrumRequest
{
    adiview::SpectrumSettings settings;
    AnalysisBand band;
    bool extended = false;
    bool operator==(const SpectrumRequest&) const = default;
    bool operator<(const SpectrumRequest& other) const noexcept
    {
        if (settings != other.settings) return settings < other.settings;
        if (band != other.band) return band < other.band;
        return extended < other.extended;
    }
};
using SpectrumRequests = std::set<SpectrumRequest>;
struct SpectrogramRequest
{
    adiview::SpectrogramSettings settings;
    AnalysisBand band;
    bool operator==(const SpectrogramRequest&) const = default;
    bool operator<(const SpectrogramRequest& other) const noexcept
    {
        if (settings != other.settings) return settings < other.settings;
        return band < other.band;
    }
};
using SpectrogramRequests = std::set<SpectrogramRequest>;
struct DisplayFrame
{
    std::map<std::string,std::shared_ptr<const ClassicPicture>> classic;
    std::vector<LayerPicture> layers;
    std::map<AnalysisBand,std::vector<LayerPicture>> bandPictures;
    std::map<ScopeAcquisition,std::vector<LayerPicture>> scopeCaptures;
    std::map<SpectrumRequest,std::vector<LayerPicture>> spectrumCaptures;
    std::map<SpectrogramRequest,std::vector<LayerPicture>> spectrogramCaptures;
    std::shared_ptr<const adiview::AnalysisSnapshot> sumScope, differenceScope;
    std::array<ScopeWaveLayer,2> combinedWave;
    std::vector<FoundEndpoint> sources;
    bool hasMusicalClock {};
    int scopeMidiNote=-1;
    std::map<std::optional<std::uint64_t>,double> detectedPitchHz,spectralPitchHz;
    double pitchHz(const ScopeAcquisition& request) const noexcept {
        const auto& levels=request.duration==ScopeDuration::spectral ? spectralPitchHz : detectedPitchHz;
        const auto it=levels.find(request.pitchSource);
        return it==levels.end() ? 0. : it->second;
    }
    unsigned alignmentRequest {};
    std::uint64_t alignedSource {};
    std::optional<int> measuredDelay;
};
// Owned only while a receiver editor is visible. All buffers, transforms and
// cross-process reads occur on this thread, away from the processing callback.
class Worker
{
public:
    explicit Worker(Processor&);
    ~Worker();
    void setDemand(std::uint32_t);
    void setBands(std::shared_ptr<const BandRequests> value) { bands.store(std::move(value)); }
    void setScopes(std::shared_ptr<const ScopeRequests> value) { scopes.store(std::move(value)); }
    void setSpectra(std::shared_ptr<const SpectrumRequests> value) { spectra.store(std::move(value)); }
    void setSpectrograms(std::shared_ptr<const SpectrogramRequests> value) { spectrograms.store(std::move(value)); }
    void align(std::uint64_t source) { alignmentSource.store(source); alignmentRequest.fetch_add(1); }
    void setClassic(std::shared_ptr<const ClassicRequests> requests) { classic.store(std::move(requests)); }
    std::shared_ptr<const DisplayFrame> frame() const { return displayed.load(); }
private:
    void run();
    Processor& processor;
    std::mutex sleepMutex;
    std::condition_variable cv;
    bool stopping {};
    std::atomic<std::uint32_t> demand {};
    adiview::AtomicSharedPtr<const DisplayFrame> displayed;
    adiview::AtomicSharedPtr<const ClassicRequests> classic;
    adiview::AtomicSharedPtr<const ScopeRequests> scopes;
    adiview::AtomicSharedPtr<const BandRequests> bands;
    adiview::AtomicSharedPtr<const SpectrumRequests> spectra;
    adiview::AtomicSharedPtr<const SpectrogramRequests> spectrograms;
    std::atomic<std::uint64_t> alignmentSource {};
    std::atomic<unsigned> alignmentRequest {};
    std::thread thread;
};
}
