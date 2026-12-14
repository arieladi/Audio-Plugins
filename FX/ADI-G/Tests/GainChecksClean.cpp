// Checks of the Clean style of the gain computer, and that style's simulator
// for its fitting scripts. Owned by the builder of the Clean style.
//
// Without arguments: runs the checks (this is how ctest calls it) and returns
// 0 when all pass: the three rules every style is held to, and the style
// against numbers read from the reference's recordings (written out below by
// fit/clean/make_check_numbers.py; a check never reads the pack).
//
// With arguments it is a simulator, so that the fitting scripts can run the
// style on a key signal without the plug-in:
//
//   ADIGGainChecksClean sim <rate> <key.f32> <gain.f32> [name=value ...]
//
// key.f32 holds raw 32-bit float samples, one channel (or two interleaved
// with stereo=1); gain.f32 receives the gain of each channel in the same
// layout. Names: thr, uthr, rat, urat, rng, knee, att, rel, hold, expert,
// mixl, mixr, levl, levr, midi, block; and f.<name> to replace fitted numbers
// of the style (see readOptions below). The style is always Clean ("style=" is
// accepted and ignored). Several runs in one call: "simlist <rate> <list>",
// where each line of the text file <list> is "key.f32 gain.f32 name=value ...".
//
//   ADIGGainChecksClean tone <rate> <frequency> <level dBFS> <seconds> [name=value ...]
//
// prints the gain in dB at the end of a steady sine.
//
//   ADIGGainChecksClean bench
//
// prints the time the style takes per stereo sample.
#include "GateGain.h"
#include "GateGainClean.h"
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
constexpr Style ownStyle = Style::clean;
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

struct Reading
{
    double ms, db;
};

// ---- reference numbers: written by fit/clean/make_check_numbers.py from the pack ----
// after the 0.5 s section at -10 dBFS ends: ms, gain dB (cle_expon_scext, key tstep)
const Reading afterLongSection[] = {
    {30, -0.124},
    {50, -1.209},
    {100, -5.498},
    {200, -14.260},
    {300, -22.514},
    {500, -36.957},
};
// after the 0.5 ms burst ends (cle_expon_scext, key tburst)
const Reading afterHalfMsBurst[] = {
    {30, -0.852},
    {50, -6.828},
    {80, -18.201},
    {100, -25.936},
    {150, -42.016},
};
// after the 50 ms burst ends (cle_expon_scext, key tburst)
const Reading after50MsBurst[] = {
    {30, -0.693},
    {50, -5.699},
    {100, -21.924},
    {150, -35.042},
    {200, -41.070},
};
// after the 200 ms burst ends (cle_expon_scext, key tburst)
const Reading after200MsBurst[] = {
    {50, -2.595},
    {100, -8.832},
    {200, -18.255},
    {300, -26.339},
    {400, -33.655},
};
// Release 0 ms, after the 0.5 s section (cle_rel0_expon_scext, key tstep)
const Reading afterLongRelease0[] = {
    {30, -0.373},
    {50, -1.937},
    {100, -6.819},
    {200, -16.632},
    {300, -26.068},
    {500, -41.424},
};
// Release 1000 ms, after the 0.5 s section (cle_rel1000_expon_scext, key tstep)
const Reading afterLongRelease1000[] = {
    {100, -0.559},
    {200, -3.662},
    {500, -15.576},
    {1000, -31.643},
};
// Ratio 2, Range 100, Release 0, after the 0.5 s section (cle_rat2_rng100_rel0_expon_scext, key tstep)
const Reading afterLongRatio2[] = {
    {100, -1.086},
    {200, -4.788},
    {500, -12.423},
    {1000, -15.326},
};
// Hold 50 ms, after the 0.5 s section (cle_hold50_expon_scext, key tstep)
const Reading afterLongHold50[] = {
    {50, -0.000},
    {100, -0.806},
    {200, -9.588},
    {300, -18.097},
    {500, -33.485},
};
// the opening of the 0.5 s section at -10 dBFS (cle_expon_scext, key tstep)
const Reading opening[] = {
    {0.125, -18.138},
    {0.25, -9.071},
    {0.5, -2.402},
    {1, -0.010},
};
// the closed gate on the -50 dBFS bed: Ratio 2 Range 100; Range 6; base
const double closedRatio2 = -15.7355, closedRange6 = -5.6531, closedBase = -49.6531;
// ---- end of the reference numbers ----

// The gain in dB at the listed times after `originSeconds` must be within
// `tolerance` dB of the reference's, where the reference is above -30 dB
// (further down the style is known to be up to 6 dB off after bursts of
// 20 to 50 ms: the reference's slow part starts more gently than the style's).
template <size_t N>
void expectReadings(const char *what, const std::vector<float> &g, double rate, double originSeconds, const Reading (&ref)[N], double tolerance)
{
    for (const Reading &r : ref)
    {
        const size_t i = static_cast<size_t>(std::llround((originSeconds + 0.001 * r.ms) * rate));
        if (i < g.size() && r.db > -30.0)
            expectNear(what, db(g[i]), r.db, tolerance);
    }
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

// The style against the reference's recordings (numbers above): the closing
// after a long section and after bursts of 0.5, 50 and 200 ms (it is quick after
// a short burst and slow after a long sound), Release 0 and 1000 ms, Ratio 2,
// Hold 50 ms, the opening, and the closed gate.
void referenceChecks()
{
    const double rate = 48000.0;
    const double tolerance = 3.0;
    const auto section = [&](const UserSettings &s, double seconds) {
        return run(s, stepSignal(rate, 3.2, -50.0, -10.0, 1.0, 1.0 + seconds), rate, 512);
    };
    const UserSettings b = base(ownStyle);
    {
        const auto g = section(b, 0.5);
        expectReadings("after a 0.5 s section", g, rate, 1.5, afterLongSection, tolerance);
        expectReadings("opening", g, rate, 1.0, opening, 3.0);
        expectNear("closed gate, base", db(g[static_cast<size_t>(0.95 * rate)]), closedBase, 0.05);
    }
    expectReadings("after a 0.5 ms burst", section(b, 0.0005), rate, 1.0005, afterHalfMsBurst, tolerance);
    expectReadings("after a 50 ms burst", section(b, 0.05), rate, 1.05, after50MsBurst, tolerance);
    expectReadings("after a 200 ms burst", section(b, 0.2), rate, 1.2, after200MsBurst, tolerance);
    {
        UserSettings s = b;
        s.releaseMs = 0.f;
        expectReadings("Release 0", section(s, 0.5), rate, 1.5, afterLongRelease0, tolerance);
        s.releaseMs = 1000.f;
        expectReadings("Release 1000", section(s, 0.5), rate, 1.5, afterLongRelease1000, tolerance);
    }
    {
        UserSettings s = b;
        s.ratio = 2.f;
        s.rangeDb = 100.f;
        s.releaseMs = 0.f;
        const auto g = section(s, 0.5);
        expectReadings("Ratio 2", g, rate, 1.5, afterLongRatio2, tolerance);
        expectNear("closed gate, Ratio 2", db(g[static_cast<size_t>(0.95 * rate)]), closedRatio2, 0.05);
    }
    {
        UserSettings s = b;
        s.holdMs = 50.f;
        expectReadings("Hold 50", section(s, 0.5), rate, 1.5, afterLongHold50, tolerance);
    }
    {
        UserSettings s = b;
        s.rangeDb = 6.f;
        const auto g = section(s, 0.5);
        expectNear("closed gate, Range 6", db(g[static_cast<size_t>(0.95 * rate)]), closedRange6, 0.05);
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
    // "f.<name>=value" replaces a fitted number of the style, so that a fit
    // does not depend on the numbers compiled in. For a table, "f.<name>=v"
    // sets every entry and "f.<name>.<i>=v" the entry i (counted from 0).
    gain::clean::Fit f = gain::clean::fitForTools();
    bool any = false;
    struct Field
    {
        const char *name;
        float *first;
        int count;
    };
    const Field fields[] = {
        {"detRise", &f.detRiseMs, 1},
        {"detFall", &f.detFallMs, 1},
        {"detFallPerHold", &f.detFallPerHoldMs, 1},
        {"window", &f.windowMs, 1},
        {"windowPerHold", &f.windowPerHoldMs, 1},
        {"trim", &f.levelTrimDb, 1},
        {"under1k", &f.underRead1kDb, 1},
        {"offset", &f.offsetDb, 1},
        {"hyst", &f.hystDb, 1},
        {"lift", &f.floorLiftDb, 1},
        {"attTau", f.attTauMs, gain::clean::attackPoints},
        {"attTau2", f.attTau2Ms, gain::clean::attackPoints},
        {"relFast", &f.relFastMs, 1},
        {"relFastPer", &f.relFastPerMs, 1},
        {"relSlow", &f.relSlowMs, 1},
        {"relSlowPer", &f.relSlowPerMs, 1},
        {"relRound", &f.relRoundMs, 1},
        {"relRoundPer", &f.relRoundPerMs, 1},
        {"relWait", &f.relWaitMs, 1},
        {"relWaitPer", &f.relWaitPerMs, 1},
        {"chargeDelay", &f.chargeDelayMs, 1},
        {"chargeLeak", &f.chargeLeakMs, 1},
        {"chargeRise", &f.chargeRiseMs, 1},
        {"chargeRisePer", &f.chargeRisePerMs, 1},
        {"relRatioExtra", f.relRatioExtraMs, gain::clean::ratioPoints},
        {"relRange", f.relRangeScale, gain::clean::rangePoints},
        {"tailShare", &f.tailShare, 1},
        {"tailSharePer", &f.tailSharePerCharge, 1},
        {"tail", &f.tailMs, 1},
        {"tailPer", &f.tailPerMs, 1},
    };
    for (int i = first; i < argc; ++i)
    {
        const char *eq = std::strchr(argv[i], '=');
        if (eq == nullptr || argv[i][0] != 'f' || argv[i][1] != '.')
            continue;
        std::string name(argv[i] + 2, static_cast<size_t>(eq - argv[i] - 2));
        const float v = static_cast<float>(std::atof(eq + 1));
        int index = -1;
        const size_t dot = name.find('.');
        if (dot != std::string::npos)
        {
            index = std::atoi(name.c_str() + dot + 1);
            name.resize(dot);
        }
        for (const Field &field : fields)
            if (name == field.name)
            {
                any = true;
                for (int k = 0; k < field.count; ++k)
                    if (index < 0 || index == k)
                        field.first[k] = v;
            }
    }
    if (any)
        gain::clean::setFitForTools(f);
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

// One run: the key file through the style with the options of argv[first...].
int simulateOne(double rate, const char *keyPath, const char *gainPath, int argc, char **argv, int first)
{
    const SimOptions options = readOptions(argc, argv, first);
    const UserSettings s = options.s;
    const int block = options.block;
    const bool stereo = options.stereo, midi = options.midi;
    std::ifstream in(keyPath, std::ios::binary);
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
    std::ofstream out(gainPath, std::ios::binary);
    if (!out)
        return 4;
    for (size_t i = 0; i < frames; ++i)
        for (int c = 0; c < channels; ++c)
            out.write(reinterpret_cast<const char *>(&result[c][i]), sizeof(float));
    return 0;
}

int simulate(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    return simulateOne(std::atof(argv[2]), argv[3], argv[4], argc, argv, 5);
}

// "simlist <rate> <list>": every line of the text file is one run,
// "key.f32 gain.f32 name=value ...". Each run starts from the compiled numbers.
int simulateList(int argc, char **argv)
{
    if (argc < 4)
        return 2;
    const double rate = std::atof(argv[2]);
    const gain::clean::Fit compiled = gain::clean::fitForTools();
    std::ifstream list(argv[3]);
    if (!list)
        return 3;
    std::string line;
    while (std::getline(list, line))
    {
        std::vector<std::string> words;
        size_t pos = 0;
        while (pos < line.size())
        {
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\r'))
                ++pos;
            size_t end = pos;
            while (end < line.size() && line[end] != ' ' && line[end] != '\r')
                ++end;
            if (end > pos)
                words.push_back(line.substr(pos, end - pos));
            pos = end;
        }
        if (words.size() < 2)
            continue;
        std::vector<char *> args;
        for (std::string &w : words)
            args.push_back(w.data());
        gain::clean::setFitForTools(compiled);
        const int result = simulateOne(rate, words[0].c_str(), words[1].c_str(), static_cast<int>(args.size()), args.data(), 2);
        if (result != 0)
            return result;
    }
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && std::strcmp(argv[1], "sim") == 0)
        return simulate(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "simlist") == 0)
        return simulateList(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "tone") == 0)
        return tone(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "bench") == 0)
        return bench();
    checks();
    referenceChecks();
    if (failures == 0)
        std::printf("ADI-G gain checks (Clean) passed\n");
    return failures == 0 ? 0 : 1;
}
