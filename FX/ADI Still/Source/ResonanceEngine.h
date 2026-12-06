#pragma once

#include "ControlUpdateScheduler.h"

#include <array>
#include <atomic>
#include <complex>
#include <memory>

namespace still
{
struct SensitivityBand
{
    bool enabled = true;
    float frequency = 1000.0f;
    float sensitivityDb = 0.0f;
    float quality = 1.0f;
    int type = 0;
    float balance = 0.0f;
};

struct Parameters
{
    float depth = 3.0f;
    float sharpness = 4.6f;
    float selectivity = 3.6f;
    float attack = 1.0f;
    float release = 0.0f;
    float lowHz = 450.0f;
    float highHz = 16000.0f;
    float mix = 100.0f;
    float trimDb = 0.0f;
    bool bypass = false;
    bool delta = false;
    bool hard = false;
    int stereoMode = 0;
    float stereoLink = 100.0f;
    float balance = 0.0f;
    bool sidechain = false;
    float inputTrimDb = 0.0f;
    bool lowEnabled = true;
    bool highEnabled = true;
    int lowSlope = 1;
    int highSlope = 1;
    float lowQ = 0.707f;
    float highQ = 0.707f;
    int resolution = 1;
    int oversampling = 0;
    std::array<SensitivityBand, 4> bands {{
        { true, 1000.0f, 0.0f, 1.0f, 0, 0.0f },
        { true, 2500.0f, 0.0f, 1.0f, 0, 0.0f },
        { true, 5000.0f, 6.0f, 1.0f, 0, 0.0f },
        { true, 8000.0f, 0.0f, 1.0f, 0, 0.0f }
    }};
};

class ResonanceEngine
{
public:
    static constexpr int fftSize = 2048;
    static constexpr int hopSize = 512;
    static constexpr int binCount = fftSize / 2 + 1;
    static constexpr int displaySize = 128;
    static constexpr int maximumFrameSize = fftSize * 16;
    static constexpr int maximumTailSamples = maximumFrameSize * 9;

    ResonanceEngine();
    ~ResonanceEngine();
    void prepare(double newSampleRate);
    void prepare(double newSampleRate, const Parameters& initialSettings);
    void reset() noexcept;
    void process(float* const* channels, int channelCount, int sampleCount,
                 const Parameters& parameters, const float* const* sidechainChannels = nullptr,
                 int sidechainChannelCount = 0, bool updateDisplay = true) noexcept;
    static float sensitivityAt(float frequency, const Parameters& parameters, int channel = 0,
                               double sampleRate = 48000.0) noexcept;
    float getSpectrum(int index) const noexcept;
    float getReduction(int index) const noexcept;
    float getMaximumReduction() const noexcept;
    float getPeak() const noexcept;
    double getSampleRate() const noexcept;
    int getLatencySamples() const noexcept;
    int getTailSamples() const noexcept;

private:
    static constexpr int maximumTransformSize = maximumFrameSize * 8;
    static constexpr int maximumBinCount = maximumTransformSize / 2 + 1;
    struct SpectralStorage;
    void setGeometry(int oversampling, int resolution, bool midSide) noexcept;
    void resetAnalysis() noexcept;
    void updateDisplayBins() noexcept;
    void updateEnvelopeCoefficients(const Parameters& parameters) noexcept;
    void advanceCoefficientTables(int frames, int framesUntilHop) noexcept;
    void updateScheduledControls(const Parameters& parameters) noexcept;
    void serviceControlUpdates(const Parameters& parameters) noexcept;
    void processFrame(int channelCount, const Parameters& parameters, bool updateDisplay) noexcept;

    double sampleRate = 44100.0;
    int outputRingMask = 0;
    int ringPosition = 0;
    int outputPosition = 0;
    int hopPosition = 0;
    float windowSum = 0.0f;
    bool parametersInitialized = false;
    int frameSize = fftSize;
    int transformSize = fftSize * 2;
    int activeBinCount = fftSize + 1;
    int activeResolution = 1;
    std::unique_ptr<SpectralStorage> spectral;
    Parameters previousWeighting;
    bool weightingInitialized = false;
    int weightingChannels = 0;
    int sensitivityBinsRemaining = 0;
    bool sensitivityDirty = true;
    bool previousMidSide = false;
    float previousSharpness = -1.0f;
    float previousSelectivity = -1.0f;
    bool previousHard = false;
    ControlUpdateScheduler controlScheduler;
    Parameters previousControls;
    Parameters scheduledControls;
    bool controlsInitialized = false;
    bool exponentInitialized = false;
    float previousExponentSelectivity = -1.0f;
    std::array<int, displaySize> displayFirstBin {};
    std::array<int, displaySize> displayLastBin {};
    std::array<std::atomic<float>, displaySize> displaySpectrum {};
    std::array<std::atomic<float>, displaySize> displayReduction {};
    std::atomic<float> outputPeak { 0.0f };
    std::atomic<float> maximumReduction { 0.0f };
};
}
