// Checks of the Upward style of the gain computer, and that style's simulator
// for its fitting scripts. Owned by the builder of the Upward style.
//
// Without arguments: runs the checks (this is how ctest calls it) and returns
// 0 when all pass. Add checks that compare the style with numbers read from
// the reference's recordings (written out here with the recording they come
// from; a check never reads the pack).
//
// With arguments it is a simulator, so that the fitting scripts can run the
// style on a key signal without the plug-in:
//
//   ADIGGainChecksUpward sim <rate> <key.f32> <gain.f32> [name=value ...]
//
// key.f32 holds raw 32-bit float samples, one channel (or two interleaved
// with stereo=1); gain.f32 receives the gain of each channel in the same
// layout. Names: thr, uthr, rat, urat, rng, knee, att, rel, hold, expert,
// mixl, mixr, levl, levr, midi, block; and f.<name> to replace fitted numbers
// of the style (see readOptions below). Several runs in one call:
//
//   ADIGGainChecksUpward batch <list.txt>
//
// where every line of the list is "<rate> <key.f32> <gain.f32> [name=value ...]". The style is always Upward ("style=" is
// accepted and ignored).
//
//   ADIGGainChecksUpward tone <rate> <frequency> <level dBFS> <seconds> [name=value ...]
//
// prints the gain in dB at the end of a steady sine.
//
//   ADIGGainChecksUpward bench
//
// prints the time the style takes per stereo sample.
#include "GateGain.h"
#include "GateGainUpward.h"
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
constexpr Style ownStyle = Style::upward;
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

    // The base setting against the reference, sample by sample: the gain in
    // dB read from the pack's probe recording of the base setting keyed by
    // `tstep` (48 kHz), at fixed times after the 0.5 s section at -10 dBFS
    // (1 kHz, on a -50 dBFS bed) starts and after it ends. The two rows of
    // numbers are printed by fit/upward/check_numbers.py.
    {
        const double rate = 48000.0, start = 0.3, end = 0.8;
        const auto g = run(base(ownStyle), stepSignal(rate, 2.0, -50.0, -10.0, start, end), rate, 512);
        const double onMs[] = {0.25, 0.5, 1.0, 2.0, 5.0, 20.0, 100.0, 400.0};
        const double onDb[] = {1.5010, 3.0048, 4.2887, 4.8992, 4.9997, 5.0000, 5.0000, 5.0000};
        const double offMs[] = {1.0, 5.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0};
        const double offDb[] = {5.0000, 4.9992, 4.9822, 4.8965, 4.6564, 4.0275, 2.2943, 0.7921};
        for (int i = 0; i < 8; ++i)
        {
            expectNear("base setting, after the start", db(g[static_cast<size_t>(std::llround((start + 0.001 * onMs[i]) * rate))]), onDb[i], 0.002);
            expectNear("base setting, after the end", db(g[static_cast<size_t>(std::llround((end + 0.001 * offMs[i]) * rate))]), offDb[i], 0.002);
        }
    }

    // The opening is one pole on the gain as a factor: per sample the distance
    // to the aim shrinks by 10^(-1 / ((Attack + 0.2 ms) x rate)) (read from
    // the probe recordings at Attack 0 to 100 ms: fit/upward/pipeline.py,
    // step 1). A key that jumps to -10 dBFS and stays there (aim +5 dB) at
    // Attack 10 ms.
    {
        UserSettings s = base(ownStyle);
        s.attackMs = 10.f;
        const double rate = 48000.0;
        std::vector<float> x(4800, 0.31622777f);
        const auto g = run(s, x, rate, 512);
        const double aim = std::pow(10.0, 5.0 / 20.0);
        for (int n : {48, 480, 2400})
        {
            const double want = aim + (1.0 - aim) * std::pow(10.0, -static_cast<double>(n) / (10.2 * 48.0));
            expectNear("one-pole opening", db(g[static_cast<size_t>(n - 1)]), db(want), 0.002);
        }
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
    // "f.<name>=value" replaces a fitted number of the style (the names of
    // GateGainUpwardNumbers.h), so that a fit does not depend on the numbers
    // compiled in.
    gain::upward::Fit f = gain::upward::fitForTools();
    bool any = false;
    for (int i = first; i < argc; ++i)
    {
        const char *eq = std::strchr(argv[i], '=');
        if (eq == nullptr || argv[i][0] != 'f' || argv[i][1] != '.')
            continue;
        const std::string name(argv[i] + 2, static_cast<size_t>(eq - argv[i] - 2));
        bool known = false;
        for (int k = 0; k < gain::upward::fitNumberCount(); ++k)
            if (name == gain::upward::fitNumberName(k))
            {
                gain::upward::fitNumber(f, k) = static_cast<float>(std::atof(eq + 1));
                known = any = true;
            }
        if (!known)
        {
            std::fprintf(stderr, "unknown number %s\n", name.c_str());
            std::exit(5);
        }
    }
    if (any)
        gain::upward::setFitForTools(f);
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

// "batch <list.txt>": one simulation per line of the list.
int batch(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    std::ifstream list(argv[2]);
    if (!list)
        return 3;
    const gain::upward::Fit compiled = gain::upward::fitForTools();
    std::string line;
    int worst = 0;
    while (std::getline(list, line))
    {
        std::vector<std::string> words{"", "sim"};
        size_t pos = 0;
        while (pos < line.size())
        {
            const size_t end = line.find(' ', pos);
            const std::string word = line.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            if (!word.empty())
                words.push_back(word);
            if (end == std::string::npos)
                break;
            pos = end + 1;
        }
        if (words.size() < 5)
            continue;
        std::vector<char *> args;
        for (auto &w : words)
            args.push_back(w.data());
        gain::upward::setFitForTools(compiled);
        worst = std::max(worst, simulate(static_cast<int>(args.size()), args.data()));
    }
    return worst;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && std::strcmp(argv[1], "sim") == 0)
        return simulate(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "numbers") == 0)
    {
        gain::upward::Fit f = gain::upward::fitForTools();
        for (int k = 0; k < gain::upward::fitNumberCount(); ++k)
            std::printf("%s=%.9g\n", gain::upward::fitNumberName(k), static_cast<double>(gain::upward::fitNumber(f, k)));
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "batch") == 0)
        return batch(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "tone") == 0)
        return tone(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "bench") == 0)
        return bench();
    checks();
    if (failures == 0)
        std::printf("ADI-G gain checks (Upward) passed\n");
    return failures == 0 ? 0 : 1;
}
