// Checks of the Guitar style of the gain computer, and that style's simulator
// for its fitting scripts. Owned by the builder of the Guitar style.
//
// Without arguments: runs the checks (this is how ctest calls it) and returns
// 0 when all pass: the three rules every style is held to, then the style
// against numbers read from the reference's recordings (written out in
// packChecks with the recording they come from; a check never reads the pack).
//
// With arguments it is a simulator, so that the fitting scripts can run the
// style on a key signal without the plug-in:
//
//   ADIGGainChecksGuitar sim <rate> <key.f32> <gain.f32> [name=value ...]
//
// key.f32 holds raw 32-bit float samples, one channel (or two interleaved
// with stereo=1); gain.f32 receives the gain of each channel in the same
// layout. Names: thr, uthr, rat, urat, rng, knee, att, rel, hold, expert,
// mixl, mixr, levl, levr, midi, block; and f.<name> to replace fitted numbers
// of the style (the names of GateGainGuitarFitted.inc). The style is always Guitar ("style=" is
// accepted and ignored).
//
//   ADIGGainChecksGuitar tone <rate> <frequency> <level dBFS> <seconds> [name=value ...]
//
// prints the gain in dB at the end of a steady sine.
//
//   ADIGGainChecksGuitar bench
//
// prints the time the style takes per stereo sample.
#include "GateGain.h"
#include "GateGainGuitar.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace adig;

namespace
{
constexpr Style ownStyle = Style::guitar;
constexpr double pi = 3.14159265358979323846;
int failures = 0;

void expectNear(const char *what, double got, double want, double tolerance)
{
    if (!(std::fabs(got - want) <= tolerance))
    {
        std::printf("FAIL %s: got %.5f, want %.5f (tolerance %.5f)\n", what, got, want, tolerance);
        ++failures;
    }
}

double db(double x) { return 20.0 * std::log10(std::max(x, 1.0e-30)); }

// Runs the gain computer over a mono trigger in blocks of `block` samples.
std::vector<float> run(const UserSettings &s, const std::vector<float> &trigger, double rate, int block, bool notes = false)
{
    gain::GainState state;
    gain::prepare(state, rate, block);
    std::vector<float> out(trigger.size(), 0.f);
    for (size_t pos = 0; pos < trigger.size(); pos += static_cast<size_t>(block))
    {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), trigger.size() - pos));
        const float *in[1] = {trigger.data() + pos};
        float *o[1] = {out.data() + pos};
        gain::process(state, s, in, o, 1, n, notes);
    }
    return out;
}

// A 1 kHz sine at `bedDb`, with a section at `onDb` from onStart to onEnd (seconds).
std::vector<float> stepSignal(double rate, double seconds, double bedDb, double onDb, double onStart, double onEnd)
{
    std::vector<float> x(static_cast<size_t>(rate * seconds));
    const double bed = std::pow(10.0, bedDb / 20.0), on = std::pow(10.0, onDb / 20.0);
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = static_cast<double>(i) / rate;
        const double a = (t >= onStart && t < onEnd) ? on : bed;
        x[i] = static_cast<float>(a * std::sin(2.0 * pi * 1000.0 * t));
    }
    return x;
}

UserSettings base(Style style)
{
    UserSettings s;
    s.thresholdDb = -30.f;
    s.upwardThresholdDb = -20.f;
    s.ratio = 10.f;
    s.upwardRatio = 1.5f;
    s.rangeDb = 50.f;
    s.style = style;
    s.attackMs = 1.f;
    s.releaseMs = 100.f;
    s.holdMs = 2.f;
    return s;
}

void checks()
{
    // The same in seconds and decibels at every rate: a section at -10 dBFS,
    // compared with 48 kHz at fixed times.
    {
        const UserSettings s = base(ownStyle);
        const double times[] = {0.25, 0.31, 0.45, 0.52, 0.6, 0.8, 1.4}; // not inside the fast opening
        std::vector<double> at48;
        for (double rate : {48000.0, 44100.0, 96000.0, 192000.0})
        {
            const auto g = run(s, stepSignal(rate, 1.5, -50.0, -10.0, 0.3, 0.5), rate, 512);
            for (int i = 0; i < 7; ++i)
            {
                const double v = db(g[static_cast<size_t>(times[i] * rate)]);
                if (rate == 48000.0)
                    at48.push_back(v);
                else
                    expectNear("same at every rate", v, at48[static_cast<size_t>(i)], 0.6);
            }
        }
    }

    // The gain does not depend on how the signal is cut into calls.
    {
        const auto x = stepSignal(48000.0, 1.0, -50.0, -10.0, 0.2, 0.5);
        const auto a = run(base(ownStyle), x, 48000.0, 4096);
        const auto b = run(base(ownStyle), x, 48000.0, 17);
        double worst = 0.0;
        for (size_t i = 0; i < a.size(); ++i)
            worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
        expectNear("same result for any cut", worst, 0.0, 0.0);
    }

    // Range 0 dB changes nothing (the pack's "no gain change" group: the
    // output is the input bit for bit).
    {
        UserSettings s = base(ownStyle);
        s.rangeDb = 0.f;
        const auto x = stepSignal(48000.0, 0.5, -50.0, 0.0, 0.1, 0.3);
        for (float v : run(s, x, 48000.0, 512))
            if (v != 1.f)
            {
                expectNear("range 0 leaves the audio alone", v, 1.0, 0.0);
                break;
            }
    }
}

// Checks against the reference's recordings. Every number is the gain in dB
// read from the recording named beside it (48 kHz; "timing.csv" is the pack's
// table of gains at fixed times around a section, method "probe").
void packChecks()
{
    const double rate = 48000.0;
    const auto at = [rate](const std::vector<float> &g, double seconds) { return db(g[static_cast<size_t>(std::llround(seconds * rate))]); };

    // Base setting, the 0.5 s section at -10 dBFS over the -50 dBFS bed
    // (timing.csv: gui_expon_scext, probe_quad__key-tstep, section 2).
    {
        const auto g = run(base(ownStyle), stepSignal(rate, 2.6, -50.0, -10.0, 1.0, 1.5), rate, 512);
        expectNear("base, 1 ms after the start", at(g, 1.001), -29.792, 0.01);
        expectNear("base, 2 ms after the start", at(g, 1.002), -1.743, 0.01);
        expectNear("base, 100 ms after the end", at(g, 1.6), 0.0, 0.001);
        expectNear("base, 200 ms after the end", at(g, 1.7), -29.057, 0.01);
        expectNear("base, 300 ms after the end", at(g, 1.8), -47.663, 0.01);
        expectNear("base, 500 ms after the end", at(g, 2.0), -49.971, 0.01);
    }

    // Base setting, a burst of 5 ms (timing.csv: gui_expon_scext,
    // probe_quad__key-tburst, section 3): the level goes on rising while the
    // peak is held, and falls slowly from where it got to.
    {
        const auto g = run(base(ownStyle), stepSignal(rate, 1.6, -50.0, -10.0, 1.0, 1.005), rate, 512);
        expectNear("5 ms burst, 100 ms after the end", at(g, 1.105), -0.99405, 0.01);
        expectNear("5 ms burst, 200 ms after the end", at(g, 1.205), -42.753, 0.01);
    }

    // Hold 250 ms at Ratio 2:1, Range 100 dB, the section at 0 dBFS
    // (timing.csv: gui_rat2_rng100_hold250_expon_scext, probe_quad__key-tstep, section 3).
    {
        UserSettings s = base(ownStyle);
        s.ratio = 2.f;
        s.rangeDb = 100.f;
        s.holdMs = 250.f;
        const auto g = run(s, stepSignal(rate, 3.0, -50.0, 0.0, 1.5, 2.0), rate, 512);
        expectNear("Hold 250, 0.5 ms after the start", at(g, 1.5005), -7.7954, 0.01);
        expectNear("Hold 250, 1 ms after the start", at(g, 1.501), -1.8486, 0.01);
        expectNear("Hold 250, 300 ms after the end", at(g, 2.3), 0.0, 0.001);
        expectNear("Hold 250, 500 ms after the end", at(g, 2.5), -8.2472, 0.01);
        expectNear("Hold 250, 1 s after the end", at(g, 3.0 - 1.0 / rate), -19.995, 0.01);
    }

    // A slow envelope: Attack 100 ms, Release 1 s, Hold 100 ms, the section at 0 dBFS
    // (timing.csv: gui_att100_rel1000_hold100_expon_scext, probe_quad__key-tstep, section 3).
    // In that key the section follows three others; the bed before it is as long here.
    {
        UserSettings s = base(ownStyle);
        s.attackMs = 100.f;
        s.releaseMs = 1000.f;
        s.holdMs = 100.f;
        std::vector<float> x = stepSignal(rate, 9.0, -50.0, -27.0, 1.0, 1.5);
        const std::vector<float> second = stepSignal(rate, 9.0, -50.0, -20.0, 3.0, 3.5), third = stepSignal(rate, 9.0, -50.0, -10.0, 5.0, 5.5),
                                 fourth = stepSignal(rate, 9.0, -50.0, 0.0, 7.0, 7.5);
        for (size_t i = 0; i < x.size(); ++i)
        {
            const double t = static_cast<double>(i) / rate;
            if (t >= 3.0 && t < 3.5)
                x[i] = second[i];
            else if (t >= 5.0 && t < 5.5)
                x[i] = third[i];
            else if (t >= 7.0 && t < 7.5)
                x[i] = fourth[i];
        }
        const auto g = run(s, x, rate, 512);
        expectNear("slow envelope, 1 ms after the start", at(g, 7.001), -47.677, 0.01);
        expectNear("slow envelope, 300 ms after the end", at(g, 7.8), -6.3095, 0.01);
        expectNear("slow envelope, 500 ms after the end", at(g, 8.0), -22.373, 0.01);
        expectNear("slow envelope, 1 s after the end", at(g, 8.5), -41.216, 0.01);
    }

    // A low tone reads lower than its crest: 50 Hz rising at 8 dB/s from -72 dBFS
    // after half a second of silence, base setting; where the crest is at
    // -31.08 dBFS the gain is -36.85 dB with a ripple of 0.4 dB, so the level
    // is 3.1 dB under the crest (gui_expon_scext, probe_quad__key-rampq_f50, 5.615 s).
    {
        std::vector<float> x(static_cast<size_t>(rate * 6.0), 0.f);
        for (size_t i = static_cast<size_t>(rate * 0.5); i < x.size(); ++i)
        {
            const double t = static_cast<double>(i) / rate - 0.5;
            x[i] = static_cast<float>(std::pow(10.0, (-72.0 + 8.0 * t) / 20.0) * std::sin(2.0 * pi * 50.0 * t));
        }
        const auto g = run(base(ownStyle), x, rate, 512);
        expectNear("50 Hz, level under the crest", at(g, 5.615), -36.85, 1.0);
    }

    // Digital silence: at Ratio 1.5:1 and Range 100 dB the closed gate stands at
    // -75.0 dB, not at -100 (gui_rat1.5_rng100, rampq: the first samples of the ramp).
    {
        UserSettings s = base(ownStyle);
        s.ratio = 1.5f;
        s.rangeDb = 100.f;
        const auto g = run(s, std::vector<float>(4800, 0.f), rate, 512);
        expectNear("closed gate in digital silence, 1.5:1", db(g.back()), -75.0, 0.01);
    }

    // A held MIDI note opens the gate with the opening pole from the note's own
    // sample, and the gate closes with the closing pole after it
    // (gui_thr0_uthr0_notes, probe_quad: a steady -12 dBFS tone under a 0 dB threshold;
    // -47.09 dB at the note's first sample, -25.85 ten samples on; 48 and 240
    // samples after the note's end -1.11 and -5.21).
    {
        UserSettings s = base(ownStyle);
        s.thresholdDb = 0.f;
        s.midiTrigger = true;
        const std::vector<float> x = stepSignal(rate, 2.0, -12.0, -12.0, 0.0, 0.0);
        gain::GainState state;
        gain::prepare(state, rate, 512);
        std::vector<float> g(x.size());
        const size_t on = 48000, off = 72000;
        for (size_t pos = 0; pos < x.size();)
        {
            size_t n = std::min<size_t>(512, x.size() - pos);
            if (pos < on)
                n = std::min(n, on - pos);
            else if (pos < off)
                n = std::min(n, off - pos);
            const float *in[1] = {x.data() + pos};
            float *o[1] = {g.data() + pos};
            gain::process(state, s, in, o, 1, static_cast<int>(n), pos >= on && pos < off);
            pos += n;
        }
        expectNear("just before the note", db(g[on - 1]), -50.0, 0.001);
        expectNear("the note's first sample", db(g[on]), -47.09, 0.01);
        expectNear("ten samples into the note", db(g[on + 10]), -25.85, 0.01);
        expectNear("48 samples after the note", db(g[off + 48]), -1.11, 0.01);
        expectNear("240 samples after the note", db(g[off + 240]), -5.21, 0.01);
    }

    // Key Level moves the level the law sees, per channel, and not what the
    // detector is fed (gui_expon_scLlev12_scRlev-12, tstep, both channels the same
    // signal, Left Key Level +12 dB, Right -12 dB): 200 ms after the 0 dBFS
    // section the left channel is still open and the right one is at -34.3 dB.
    {
        UserSettings s = base(ownStyle);
        s.expertMode = true;
        s.keyLevelLeftDb = 12.f;
        s.keyLevelRightDb = -12.f;
        const std::vector<float> x = stepSignal(rate, 2.0, -50.0, 0.0, 1.0, 1.5);
        gain::GainState state;
        gain::prepare(state, rate, 512);
        std::vector<float> gl(x.size()), gr(x.size());
        for (size_t pos = 0; pos < x.size(); pos += 512)
        {
            const int n = static_cast<int>(std::min<size_t>(512, x.size() - pos));
            const float *in[2] = {x.data() + pos, x.data() + pos};
            float *o[2] = {gl.data() + pos, gr.data() + pos};
            gain::process(state, s, in, o, 2, n, false);
        }
        expectNear("Key Level +12 dB, 200 ms after the end", at(gl, 1.7), 0.0, 0.05);
        expectNear("Key Level -12 dB, 200 ms after the end", at(gr, 1.7), -34.3, 0.3);
        expectNear("Key Level +12 dB, 300 ms after the end", at(gl, 1.8), -0.1, 0.3);
    }
}

// Reads "name=value" arguments (from index `first`) into the settings and,
// for names starting with "f.", into the fitted numbers of the style.
struct SimOptions
{
    UserSettings s = base(ownStyle);
    int block = 512;
    bool stereo = false, midi = false;
};

SimOptions readOptions(int argc, char **argv, int first)
{
    SimOptions o;
    UserSettings &s = o.s;
    for (int i = first; i < argc; ++i)
    {
        const char *eq = std::strchr(argv[i], '=');
        if (eq == nullptr)
            continue;
        const std::string name(argv[i], static_cast<size_t>(eq - argv[i]));
        const float v = static_cast<float>(std::atof(eq + 1));
        if (name == "thr") s.thresholdDb = v;
        else if (name == "uthr") s.upwardThresholdDb = v;
        else if (name == "rat") s.ratio = v;
        else if (name == "urat") s.upwardRatio = v;
        else if (name == "rng") s.rangeDb = v;
        else if (name == "knee") s.kneeDb = v;
        else if (name == "att") s.attackMs = v;
        else if (name == "rel") s.releaseMs = v;
        else if (name == "hold") s.holdMs = v;
        else if (name == "expert") s.expertMode = v != 0.f;
        else if (name == "mixl") s.keyMixLeft = v;
        else if (name == "mixr") s.keyMixRight = v;
        else if (name == "levl") s.keyLevelLeftDb = v;
        else if (name == "levr") s.keyLevelRightDb = v;
        else if (name == "midi") o.midi = v != 0.f;
        else if (name == "stereo") o.stereo = v != 0.f;
        else if (name == "block") o.block = std::max(1, static_cast<int>(v));
    }
    // "f.<name>=value" replaces a fitted number of the style (the names are
    // those of GateGainGuitarFitted.inc), so that a fit does not depend on the
    // numbers compiled in.
    for (int i = first; i < argc; ++i)
    {
        const char *eq = std::strchr(argv[i], '=');
        if (eq == nullptr || argv[i][0] != 'f' || argv[i][1] != '.')
            continue;
        const std::string name(argv[i] + 2, static_cast<size_t>(eq - argv[i] - 2));
        if (!gain::guitar::setToolParameter(name.c_str(), std::atof(eq + 1)))
            std::fprintf(stderr, "unknown number %s\n", name.c_str());
    }
    return o;
}

// "tone <rate> <frequency> <level dBFS> <seconds> [name=value ...]": prints
// the gain in dB at the end of a steady sine.
int tone(int argc, char **argv)
{
    if (argc < 6)
        return 2;
    const double rate = std::atof(argv[2]), freq = std::atof(argv[3]), level = std::atof(argv[4]), seconds = std::atof(argv[5]);
    const SimOptions o = readOptions(argc, argv, 6);
    std::vector<float> x(static_cast<size_t>(rate * seconds));
    const double a = std::pow(10.0, level / 20.0);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(a * std::sin(2.0 * pi * freq * static_cast<double>(i) / rate));
    const auto g = run(o.s, x, rate, o.block, o.midi);
    std::printf("%.7f\n", db(g.back()));
    return 0;
}

// "bench": the time the style takes per stereo sample on a signal that keeps
// the gate moving (bursts of a noisy tone), 48 kHz.
int bench()
{
    const double rate = 48000.0;
    const size_t frames = static_cast<size_t>(rate * 20.0);
    std::vector<float> left(frames), right(frames), gl(frames), gr(frames);
    unsigned seed = 12345u;
    for (size_t i = 0; i < frames; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        const double noise = (static_cast<double>(seed >> 8) / 8388608.0 - 1.0) * 0.02;
        const double t = static_cast<double>(i) / rate;
        const double level = std::fmod(t, 0.5) < 0.2 ? 0.3 : 0.003;
        left[i] = static_cast<float>(level * std::sin(2.0 * pi * 440.0 * t) + level * noise);
        right[i] = static_cast<float>(level * std::sin(2.0 * pi * 660.0 * t) - level * noise);
    }
    {
        const int style = static_cast<int>(ownStyle);
        const UserSettings s = base(ownStyle);
        gain::GainState state;
        gain::prepare(state, rate, 512);
        const auto start = std::chrono::steady_clock::now();
        for (int pass = 0; pass < 3; ++pass)
            for (size_t pos = 0; pos < frames; pos += 512)
            {
                const int n = static_cast<int>(std::min<size_t>(512, frames - pos));
                const float *in[2] = {left.data() + pos, right.data() + pos};
                float *o[2] = {gl.data() + pos, gr.data() + pos};
                gain::process(state, s, in, o, 2, n, false);
            }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("style %d: %.1f ns per stereo sample (%.3f %% of one core at 48 kHz)\n", style,
                    seconds * 1.0e9 / (3.0 * static_cast<double>(frames)), 100.0 * seconds / 60.0);
    }
    return 0;
}

int simulate(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    const double rate = std::atof(argv[2]);
    const SimOptions options = readOptions(argc, argv, 5);
    const UserSettings s = options.s;
    const int block = options.block;
    const bool stereo = options.stereo, midi = options.midi;
    std::ifstream in(argv[3], std::ios::binary);
    if (!in)
        return 3;
    std::vector<float> data;
    float buffer[4096];
    while (in)
    {
        in.read(reinterpret_cast<char *>(buffer), sizeof(buffer));
        const size_t n = static_cast<size_t>(in.gcount()) / sizeof(float);
        data.insert(data.end(), buffer, buffer + n);
    }
    const int channels = stereo ? 2 : 1;
    const size_t frames = data.size() / static_cast<size_t>(channels);
    std::vector<float> plane[2], result[2];
    for (int c = 0; c < channels; ++c)
    {
        plane[c].resize(frames);
        result[c].resize(frames);
        for (size_t i = 0; i < frames; ++i)
            plane[c][i] = data[i * static_cast<size_t>(channels) + static_cast<size_t>(c)];
    }
    gain::GainState state;
    gain::prepare(state, rate, block);
    for (size_t pos = 0; pos < frames; pos += static_cast<size_t>(block))
    {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), frames - pos));
        const float *i2[2] = {plane[0].data() + pos, channels > 1 ? plane[1].data() + pos : nullptr};
        float *o2[2] = {result[0].data() + pos, channels > 1 ? result[1].data() + pos : nullptr};
        gain::process(state, s, i2, o2, channels, n, midi);
    }
    std::ofstream out(argv[4], std::ios::binary);
    if (!out)
        return 4;
    for (size_t i = 0; i < frames; ++i)
        for (int c = 0; c < channels; ++c)
            out.write(reinterpret_cast<const char *>(&result[c][i]), sizeof(float));
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && std::strcmp(argv[1], "sim") == 0)
        return simulate(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "tone") == 0)
        return tone(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "bench") == 0)
        return bench();
    checks();
    packChecks();
    if (failures == 0)
        std::printf("ADI-G gain checks (Guitar) passed\n");
    return failures == 0 ? 0 : 1;
}
