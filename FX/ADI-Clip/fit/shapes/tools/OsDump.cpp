// Dumps the impulse responses of the stock JUCE oversampler, built exactly as
// ADI-Clip's Engine builds it (Source/Engine.cpp, Bank::prepare), so that the
// fitting scripts can model the plug-in's up/down path in numpy.
//
// usage: OsDump <outdir>
// writes <outdir>/os_<exp>_<rt|off>.txt with lines:
//   latency <samples>
//   up <n> v0 v1 ...          (oversampled-rate output for a unit host impulse at host sample 0)
//   up1 <n> ...               (same for an impulse at host sample 1, to check time invariance)
//   down<r> <n> ...           (host-rate output for a unit impulse at oversampled sample r)
#include <juce_dsp/juce_dsp.h>
#include <cstdio>
#include <memory>

static juce::String num(double v)
{
    char b[40];
    std::snprintf(b, sizeof b, "%.9e", v);
    return b;
}

using Oversampler = juce::dsp::Oversampling<float>;

static std::unique_ptr<Oversampler> make(int exponent, bool offline)
{
    const int stockStages = juce::jmin(exponent, 4);
    auto os = std::make_unique<Oversampler>((size_t)1, (size_t)stockStages, Oversampler::filterHalfBandFIREquiripple,
                                            offline, true);
    for (int stage = stockStages; stage < exponent; ++stage)
    {
        const auto n = static_cast<float>(stage);
        os->addOversamplingStage(Oversampler::filterHalfBandFIREquiripple, offline ? .10f : .12f,
                                 (offline ? -90.f : -70.f) + (offline ? 10.f : 8.f) * n, offline ? .12f : .15f,
                                 (offline ? -75.f : -60.f) + (offline ? 10.f : 8.f) * n);
    }
    os->initProcessing(512);
    return os;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    const juce::String dir(argv[1]);
    const int blocks = 8, block = 512;
    for (int exponent = 0; exponent <= 5; ++exponent)
        for (int offline = 0; offline < 2; ++offline)
        {
            const int F = 1 << exponent;
            juce::String text;
            {
                auto os = make(exponent, offline != 0);
                text << "latency " << juce::String(os->getLatencyInSamples(), 6) << "\n";
            }
            for (int which = 0; which < 2; ++which)
            {
                auto os = make(exponent, offline != 0);
                os->reset();
                juce::String line = which == 0 ? "up " : "up1 ";
                juce::Array<float> out;
                juce::AudioBuffer<float> buf(1, block);
                for (int b = 0; b < blocks; ++b)
                {
                    buf.clear();
                    if (b == 0)
                        buf.setSample(0, which, 1.f);
                    juce::dsp::AudioBlock<float> blk(buf);
                    auto up = os->processSamplesUp(blk);
                    for (size_t i = 0; i < up.getNumSamples(); ++i)
                        out.add(up.getSample(0, (int)i));
                    os->processSamplesDown(blk);
                }
                line << out.size();
                for (auto v : out)
                    line << " " << num(v);
                text << line << "\n";
            }
            for (int r = 0; r < F; ++r)
            {
                auto os = make(exponent, offline != 0);
                os->reset();
                juce::Array<float> out;
                juce::AudioBuffer<float> buf(1, block);
                for (int b = 0; b < blocks; ++b)
                {
                    buf.clear();
                    juce::dsp::AudioBlock<float> blk(buf);
                    auto up = os->processSamplesUp(blk);
                    up.clear();
                    if (b == 0)
                        up.setSample(0, r, 1.f);
                    os->processSamplesDown(blk);
                    for (int i = 0; i < block; ++i)
                        out.add(buf.getSample(0, i));
                }
                juce::String line = "down" + juce::String(r) + " " + juce::String(out.size());
                for (auto v : out)
                    line << " " << num(v);
                text << line << "\n";
            }
            juce::File(dir).getChildFile("os_" + juce::String(exponent) + (offline ? "_off" : "_rt") + ".txt")
                .replaceWithText(text);
            std::printf("exp %d offline %d done\n", exponent, offline);
        }
    return 0;
}
