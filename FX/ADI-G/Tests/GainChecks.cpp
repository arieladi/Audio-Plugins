// Checks of the gain computer's behaviour, and a small simulator for the
// fitting scripts.
//
// Without arguments: runs the checks (this is how ctest calls it) and returns
// 0 when all pass. The numbers the checks compare with were read from the
// reference's recordings (fit/make_check_numbers.py prints them) and are
// written out below with the recording they come from.
//
// With arguments it is a simulator, so that the fitting scripts can run the
// gain computer on a key signal without the plug-in:
//
//   ADIGGainChecks sim <rate> <key.f32> <gain.f32> [name=value ...]
//
// key.f32 holds raw 32-bit float samples, one channel (or two interleaved
// with stereo=1); gain.f32 receives the gain of each channel in the same
// layout. Names: style (0..5), thr, uthr, rat, urat, rng, knee, att, rel,
// hold, expert, mixl, mixr, levl, levr, midi, block; and f.<name> to replace
// fitted numbers (see readOptions below).
//
// Round 2: this file is frozen. It runs every style, but f.<name> reaches the
// numbers of Classic and Ducking only: Clean, Vocal, Guitar and Upward each
// have a check program and simulator of their own (GainChecksClean.cpp and
// so on) that their builder owns.
//
//   ADIGGainChecks tone <rate> <frequency> <level dBFS> <seconds> [name=value ...]
//
// prints the gain in dB at the end of a steady sine.
#include "GateGain.h"
#include "GateGainFit.h"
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

// Runs the gain computer over a stereo trigger; returns the gain of both channels.
void runStereo(const UserSettings &s, const std::vector<float> &left, const std::vector<float> &right, double rate,
               std::vector<float> &gainLeft, std::vector<float> &gainRight)
{
    gain::GainState state;
    gain::prepare(state, rate, 512);
    gainLeft.assign(left.size(), 0.f);
    gainRight.assign(left.size(), 0.f);
    for (size_t pos = 0; pos < left.size(); pos += 512)
    {
        const int n = static_cast<int>(std::min<size_t>(512, left.size() - pos));
        const float *in[2] = {left.data() + pos, right.data() + pos};
        float *o[2] = {gainLeft.data() + pos, gainRight.data() + pos};
        gain::process(state, s, in, o, 2, n, false);
    }
}

// The gain in dB at the end of two seconds of a steady 1 kHz tone.
double settled(const UserSettings &s, double levelDb, double rate = 48000.0, bool notes = false)
{
    const auto x = stepSignal(rate, 2.0, levelDb, levelDb, 0.0, 0.0);
    return db(run(s, x, rate, 512, notes).back());
}

void checks()
{
    const double rates[] = {44100.0, 48000.0, 96000.0, 192000.0};

    // Classic, base setting, the 0.5 s section at 0 dBFS on a -50 dBFS bed.
    // Reference (probe recording cla_expon_scext, key tstep, 48 kHz; the same
    // times at 44.1 and 96 kHz agree within 0.01 dB): closed at -50.00 dB
    // before; 0.00 dB 1 ms after the start; -24.71 dB 100 ms and -48.56 dB
    // 300 ms after the end.
    for (double rate : rates)
    {
        const auto x = stepSignal(rate, 2.0, -50.0, 0.0, 0.5, 1.0);
        const auto g = run(base(Style::classic), x, rate, 512);
        const auto at = [&](double t) { return db(g[static_cast<size_t>(t * rate)]); };
        expectNear("classic closed", at(0.49), -50.0, 0.01);
        expectNear("classic open after 1 ms", at(0.501), 0.0, 0.01);
        expectNear("classic open", at(0.9), 0.0, 0.001);
        expectNear("classic 100 ms after the end", at(1.1), -24.71, 0.25);
        expectNear("classic 300 ms after the end", at(1.3), -48.56, 0.1);
    }

    // The static law of Classic at 1 kHz (probe recording cla_expon_scext, key
    // steps1k): -46.95 dB at -36 dBFS, -28.95 at -34, -10.95 at -32, 0 at -30;
    // coming down from a loud passage the gate is still open at -36 dBFS and
    // closed again at -38 (the falling half of the same recording).
    {
        const UserSettings s = base(Style::classic);
        const double levels[] = {-36.0, -34.0, -32.0, -30.0};
        const double gains[] = {-46.95, -28.95, -10.95, 0.0};
        for (int i = 0; i < 4; ++i)
        {
            expectNear("classic static (display)", gain::staticGainDb(s, static_cast<float>(levels[i]), false), gains[i], 0.02);
            expectNear("classic static (process)", settled(s, levels[i]), gains[i], 0.02);
        }
        expectNear("classic stays open", gain::staticGainDb(s, -36.f, true), 0.0, 0.001);
        expectNear("classic lets go", gain::staticGainDb(s, -38.f, true), -50.0, 0.001);
    }

    // Ratio 2:1, Range 100: the -50 dBFS bed stands at -12.105 dB; with Knee
    // 12 dB (Range 20) at -7.234 dB (probe recordings cla_rat2_rng100_att0 and
    // cla_rat2_rng20_knee12, key tstep).
    {
        UserSettings s = base(Style::classic);
        s.ratio = 2.f;
        s.rangeDb = 100.f;
        expectNear("classic 2:1 bed", settled(s, -50.0), -12.105, 0.01);
        s.rangeDb = 20.f;
        s.kneeDb = 12.f;
        expectNear("classic 2:1 knee 12 bed", settled(s, -50.0), -7.234, 0.01);
    }

    // Ducking: a 1 kHz key at -27 dBFS at 2:1 lowers the gain by 2.894 dB
    // (probe recording duck_rat2_rng100_att0, key tstep). A held MIDI note
    // lowers it by 9.000 dB at Threshold 0 dB and Ratio 10:1 while the audio
    // is far below the threshold (recording duck_thr0_uthr0_notes).
    {
        UserSettings s = base(Style::ducking);
        s.ratio = 2.f;
        s.rangeDb = 100.f;
        expectNear("ducking 2:1 at -27 dBFS", settled(s, -27.0), -2.894, 0.01);
        UserSettings n = base(Style::ducking);
        n.thresholdDb = 0.f;
        expectNear("ducking with a held note", settled(n, -12.0, 48000.0, true), -9.0, 0.01);
        n.midiTrigger = false;
        expectNear("ducking, MIDI Trigger off", settled(n, -12.0, 48000.0, true), 0.0, 0.01);
        // Upward does not react to notes (recording upw_thr0_uthr0_notes).
        UserSettings u = base(Style::upward);
        u.upwardThresholdDb = 0.f;
        expectNear("upward with a held note", settled(u, -12.0, 48000.0, true), 0.0, 0.01);
    }

    // Two channels (the pack's linkstep recordings, Classic, Expert Mode on):
    // left 1 kHz at -32 dBFS, right at -38 dBFS. Fully linked (mixes 0) both
    // channels follow the louder one: -10.95 dB. With the mixes at -0.25 and
    // +0.25 the right channel hears the left one 2.5 dB lower: -33.44 dB.
    // With Expert Mode off the mixes do nothing.
    {
        UserSettings s = base(Style::classic);
        s.expertMode = true;
        const auto left = stepSignal(48000.0, 2.0, -32.0, -32.0, 0.0, 0.0);
        const auto right = stepSignal(48000.0, 2.0, -38.0, -38.0, 0.0, 0.0);
        std::vector<float> gl, gr;
        runStereo(s, left, right, 48000.0, gl, gr);
        expectNear("linked, left", db(gl.back()), -10.95, 0.02);
        expectNear("linked, right", db(gr.back()), -10.95, 0.02);
        s.keyMixLeft = -0.25f;
        s.keyMixRight = 0.25f;
        runStereo(s, left, right, 48000.0, gl, gr);
        expectNear("quarter unlinked, left", db(gl.back()), -10.95, 0.02);
        expectNear("quarter unlinked, right", db(gr.back()), -33.44, 0.05);
        s.keyMixLeft = -1.f;
        s.keyMixRight = 1.f;
        runStereo(s, left, right, 48000.0, gl, gr);
        expectNear("unlinked, right", db(gr.back()), -50.0, 0.01);
        s.expertMode = false;
        runStereo(s, left, right, 48000.0, gl, gr);
        expectNear("Expert Mode off, right", db(gr.back()), -10.95, 0.02);
    }

    // The same in seconds and decibels at every rate: all styles, a section at
    // -10 dBFS, compared with 48 kHz at fixed times.
    for (int style = 0; style < styleCount; ++style)
    {
        const UserSettings s = base(static_cast<Style>(style));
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
    for (int style = 0; style < styleCount; ++style)
    {
        const auto x = stepSignal(48000.0, 1.0, -50.0, -10.0, 0.2, 0.5);
        const auto a = run(base(static_cast<Style>(style)), x, 48000.0, 4096);
        const auto b = run(base(static_cast<Style>(style)), x, 48000.0, 17);
        double worst = 0.0;
        for (size_t i = 0; i < a.size(); ++i)
            worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
        expectNear("same result for any cut", worst, 0.0, 0.0);
    }

    // Range 0 dB changes nothing, in every style (the pack's "no gain change"
    // group: the output is the input bit for bit).
    for (int style = 0; style < styleCount; ++style)
    {
        UserSettings s = base(static_cast<Style>(style));
        s.rangeDb = 0.f;
        const auto x = stepSignal(48000.0, 0.5, -50.0, 0.0, 0.1, 0.3);
        for (float v : run(s, x, 48000.0, 512))
            if (v != 1.f)
            {
                expectNear("range 0 leaves the audio alone", v, 1.0, 0.0);
                break;
            }
    }

    // A held MIDI note opens a gate whose key stays below the threshold, and
    // does nothing with MIDI Trigger off (the pack's MIDI group, Classic).
    {
        UserSettings s = base(Style::classic);
        s.thresholdDb = 0.f;
        expectNear("note opens", settled(s, -12.0, 48000.0, true), 0.0, 0.01);
        s.midiTrigger = false;
        expectNear("note ignored", settled(s, -12.0, 48000.0, true), -50.0, 0.01);
    }
}

// Reads "name=value" arguments (from index `first`) into the settings and,
// for names starting with "f.", into the fitted numbers of the chosen style.
struct SimOptions
{
    UserSettings s = base(Style::classic);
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
        if (name == "style") s.style = static_cast<Style>(static_cast<int>(v));
        else if (name == "thr") s.thresholdDb = v;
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
    // "f.<name>=value" replaces fitted numbers of the chosen style, so that a
    // fit does not depend on the numbers compiled in. Table entries are all set
    // to the one value given (the scale tables to 1, the extra window to 0).
    gain::StyleFit f = gain::styleFit(s.style);
    bool any = false;
    const auto fill = [](auto &table, float v) {
        for (float &x : table)
            x = v;
    };
    for (int i = first; i < argc; ++i)
    {
        const char *eq = std::strchr(argv[i], '=');
        if (eq == nullptr || argv[i][0] != 'f' || argv[i][1] != '.')
            continue;
        const std::string name(argv[i] + 2, static_cast<size_t>(eq - argv[i] - 2));
        const float v = static_cast<float>(std::atof(eq + 1));
        any = true;
        if (name == "detRise") f.detAttackMs = v;
        else if (name == "detFall") { f.detReleaseMs = v; fill(f.holdDetFallScale, 1.f); }
        else if (name == "trim") f.levelTrimDb = v;
        else if (name == "under1k") f.underRead1kDb = v;
        else if (name == "weightGain") f.weightGainDb = v;
        else if (name == "weightHz") f.weightHz = v;
        else if (name == "linear") f.linearTiming = v;
        else if (name == "midiLevel") f.midiLevelDb = v;
        else if (name == "offset") f.offsetDb = v;
        else if (name == "hyst") f.hystDb = v;
        else if (name == "lift") f.floorLiftDb = v;
        else if (name == "kneeGain") f.kneeGain = v;
        else if (name == "kneeMax") f.kneeMaxSlope = v;
        else if (name == "kneeLead") f.kneeLead = v;
        else if (name == "attDelay") fill(f.attDelayMs, v);
        else if (name == "attTau") fill(f.attTauMs, v);
        else if (name == "attOver") fill(f.attOverDb, v);
        else if (name == "levelRise") fill(f.attLevelRiseMs, v);
        else if (name == "attTau2") fill(f.attTau2Ms, v);
        else if (name == "window") { fill(f.relWindowMs, v); fill(f.holdWindowExtraMs, 0.f); }
        else if (name == "tauA") { fill(f.relTauAMs, v); fill(f.holdTauAScale, 1.f); }
        else if (name == "tauB") { fill(f.relTauBMs, v); fill(f.holdTauBScale, 1.f); }
        else if (name == "tauS") { fill(f.relTauSlowMs, v); fill(f.holdTauSlowExtraMs, 0.f); }
        else if (name == "zone") { fill(f.relSlowZoneDb, v); fill(f.holdSlowZoneScale, 1.f); }
    }
    if (any && s.style != Style::classic && s.style != Style::ducking)
    {
        std::fprintf(stderr, "f.<name> reaches Classic and Ducking only here; use the style's own simulator\n");
        std::exit(2);
    }
    if (any)
        gain::setStyleFitForTools(s.style, f);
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

// "bench": the time the gain computer takes per stereo sample, per style, on
// a signal that keeps the gate moving (bursts of a noisy tone), 48 kHz.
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
    for (int style = 0; style < styleCount; ++style)
    {
        const UserSettings s = base(static_cast<Style>(style));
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
    if (failures == 0)
        std::printf("ADI-G gain checks passed\n");
    return failures == 0 ? 0 : 1;
}
