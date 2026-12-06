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
inline constexpr std::uint32_t sumScopeDemand=1u<<17, differenceScopeDemand=1u<<18, configuredScopeDemand=1u<<19, filteredAnalysisDemand=1u<<20;
struct DisplayFrame
{
    std::map<std::string,std::shared_ptr<const ClassicPicture>> classic;
    std::vector<LayerPicture> layers;
    std::map<AnalysisBand,std::vector<LayerPicture>> bandPictures;
    std::map<ScopeAcquisition,std::vector<LayerPicture>> scopeCaptures;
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
    std::atomic<std::shared_ptr<const DisplayFrame>> displayed;
    std::atomic<std::shared_ptr<const ClassicRequests>> classic;
    std::atomic<std::shared_ptr<const ScopeRequests>> scopes;
    std::atomic<std::shared_ptr<const BandRequests>> bands;
    std::atomic<std::uint64_t> alignmentSource {};
    std::atomic<unsigned> alignmentRequest {};
    std::thread thread;
};
}
