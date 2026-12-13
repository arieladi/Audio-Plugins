#include "../Source/Processor.h"
#include "../Source/Worker.h"
#include "../Source/LocalMapping.h"
#include "../Source/SendRing.h"
#include "../Source/SpectrumDisplay.h"
#include "../Source/SpectrumSnapshot.h"
#include "../Source/SpectrogramImage.h"
#include "../Source/ScopeWaveAssets.h"
#include "../Source/Layout.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <thread>

namespace {
using namespace adi::view;

bool check(bool ok, const char* message) {
    if (!ok) std::cerr << "FAIL: " << message << '\n';
    return ok;
}

bool waitAuditionReady(const FileAudition& monitor, int hz) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while ((!monitor.ready() || monitor.bufferedFrames() < static_cast<size_t>(hz * .04))
           && monitor.error().isEmpty() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return monitor.ready();
}

bool resetAndBypassClearFilterTails(int hz) {
    auto view = std::make_unique<Processor>(false);
    view->prepareToPlay(hz, 256);
    juce::MidiBuffer midi;

    auto verifyMode = [&](const char* label, auto activate) -> bool {
        // 1. Verify reset() clears filter tails without leaking into subsequent silence.
        view->prepareToPlay(hz, 256);
        activate(*view);

        juce::AudioBuffer<float> warm(2, 256);
        warm.clear();
        for (int i = 0; i < 64; ++i) {
            const float s = (i == 0) ? 1.0f : ((i % 4 == 0) ? 0.5f : -0.5f);
            warm.setSample(0, i, s);
            warm.setSample(1, i, -s);
        }
        view->processBlock(warm, midi);

        // Confirm the filter actually has a non-zero tail before reset.
        juce::AudioBuffer<float> tailCheck(2, 64);
        tailCheck.clear();
        view->processBlock(tailCheck, midi);
        if (tailCheck.getMagnitude(0, 64) <= 1.e-6f) {
            std::cerr << "Test setup did not excite filter tail for " << label << '\n';
            return false;
        }

        // Re-excite, then call reset().
        for (int i = 0; i < 64; ++i) {
            const float s = (i == 0) ? 1.0f : ((i % 4 == 0) ? 0.5f : -0.5f);
            warm.setSample(0, i, s);
            warm.setSample(1, i, -s);
        }
        view->processBlock(warm, midi);
        view->reset();

        juce::AudioBuffer<float> afterReset(2, 256);
        afterReset.clear();
        view->processBlock(afterReset, midi);
        if (afterReset.getMagnitude(0, 256) != 0.0f) {
            std::cerr << "Filter tail leaked through reset() for " << label
                      << " (mag=" << afterReset.getMagnitude(0, 256) << ")\n";
            return false;
        }

        // 2. Verify processBlockBypassed() passes audio untouched and flushes filter tails.
        view->prepareToPlay(hz, 256);
        activate(*view);
        for (int i = 0; i < 64; ++i) {
            const float s = (i == 0) ? 1.0f : ((i % 4 == 0) ? 0.5f : -0.5f);
            warm.setSample(0, i, s);
            warm.setSample(1, i, -s);
        }
        view->processBlock(warm, midi);

        juce::AudioBuffer<float> bypassed(2, 128);
        for (int i = 0; i < 128; ++i) {
            bypassed.setSample(0, i, 0.25f * static_cast<float>((i % 7) - 3));
            bypassed.setSample(1, i, -0.125f * static_cast<float>((i % 5) - 2));
        }
        juce::AudioBuffer<float> expected;
        expected.makeCopyOf(bypassed);
        midi.clear();
        midi.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0);
        view->processBlockBypassed(bypassed, midi);
        for (int ch = 0; ch < 2; ++ch) {
            if (std::memcmp(bypassed.getReadPointer(ch), expected.getReadPointer(ch),
                            128 * sizeof(float)) != 0) {
                std::cerr << "processBlockBypassed modified audio for " << label << '\n';
                return false;
            }
        }
        if (!midi.isEmpty()) {
            std::cerr << "processBlockBypassed did not clear MIDI for " << label << '\n';
            return false;
        }

        juce::AudioBuffer<float> afterBypass(2, 256);
        afterBypass.clear();
        view->processBlock(afterBypass, midi);
        if (afterBypass.getMagnitude(0, 256) != 0.0f) {
            std::cerr << "Filter tail leaked through processBlockBypassed() for " << label
                      << " (mag=" << afterBypass.getMagnitude(0, 256) << ")\n";
            return false;
        }
        return true;
    };

    if (!verifyMode("Band listen", [](Processor& p) {
            MonitorOptions opts;
            opts.band = true;
            opts.low = 1000;
            opts.high = 4000;
            p.referenceMonitor.configure(opts);
        }))
        return false;

    if (!verifyMode("Filter listen (A)", [](Processor& p) {
            p.referenceMonitor.setMeterListen(MeterSolo::stereo, 1);
        }))
        return false;

    if (!verifyMode("Spectrum listen", [](Processor& p) {
            p.referenceMonitor.listenTo(1000, 100);
        }))
        return false;

    return true;
}

class DenormalProbePlayHead final : public juce::AudioPlayHead {
public:
    bool called = false;
    bool flushed = false;
    juce::Optional<PositionInfo> getPosition() const override {
        auto* self = const_cast<DenormalProbePlayHead*>(this);
        self->called = true;
        volatile float subnormal = std::numeric_limits<float>::min() * 0.25f;
        volatile float product = subnormal * 1.0f;
        self->flushed = (product == 0.0f);
        PositionInfo info;
        info.setIsPlaying(true);
        info.setTimeInSamples(0);
        return info;
    }
};

bool scopedNoDenormalsActive() {
    // 1. Processor::processBlock must establish ScopedNoDenormals.
    constexpr double hz = 48000.0;
    auto view = std::make_unique<Processor>(false);
    view->prepareToPlay(hz, 64);
    auto storage = LocalMapping::create("denormal-probe-" + std::to_string(view->liveId),
                                        SendRing::bytesFor(hz), MappingScope::module);
    if (!check(SendRing::initialise(storage.memory(), hz), "ring init for denormal probe"))
        return false;
    SendRing tap(storage.memory());
    tap.listen(true);
    view->attachLocal(&tap);

    DenormalProbePlayHead playHead;
    view->setPlayHead(&playHead);
    juce::AudioBuffer<float> audio(2, 64);
    audio.clear();
    juce::MidiBuffer midi;
    view->processBlock(audio, midi);
    view->setPlayHead(nullptr);
    view->attachLocal(nullptr);
    bool allOk = true;
    if (!check(playHead.called, "DenormalProbePlayHead was not queried"))
        allOk = false;
    if (!check(playHead.flushed, "Processor::processBlock is missing ScopedNoDenormals"))
        allOk = false;

    // 2. FileAudition::process must establish ScopedNoDenormals.
    auto tempDir = juce::File::createTempFile("adiview-denormal-test");
    if (!check(tempDir.createDirectory().wasOk(), "create temp dir for denormal test"))
        return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};
    auto wavFile = tempDir.getChildFile("silent.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out = wavFile.createOutputStream();
        auto writer = wav.createWriterFor(
            out, juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
        if (!check(writer != nullptr, "create wav writer"))
            return false;
        juce::AudioBuffer<float> zeros(2, 9600);
        zeros.clear();
        if (!check(writer->writeFromAudioSampleBuffer(zeros, 0, zeros.getNumSamples()), "write silent wav"))
            return false;
    }
    FileAudition audition;
    audition.configure(wavFile.getFullPathName(), hz, {}, true, false);
    if (!check(waitAuditionReady(audition, 48000), "FileAudition failed to become ready"))
        return false;
    juce::AudioBuffer<float> subBuf(2, 32);
    const float subnormal = std::numeric_limits<float>::min() * 0.25f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 32; ++i)
            subBuf.setSample(ch, i, subnormal);
    audition.process(subBuf, hz, false);
    if (!check(subBuf.getSample(0, 0) == 0.0f && subBuf.getSample(1, 0) == 0.0f,
               "FileAudition::process is missing ScopedNoDenormals"))
        allOk = false;

    return allOk;
}

bool prepareClearsAllMonitorOptions(int hz) {
    ReferenceMonitor monitor;
    monitor.prepare(hz);
    MonitorOptions opts;
    opts.mode = MonitorOptions::Mode::side;
    opts.band = true;
    opts.low = 800;
    opts.high = 4000;
    monitor.configure(opts);
    monitor.listenTo(1500, 150);
    monitor.setMeterListen(MeterSolo::left, 2);

    monitor.prepare(hz);

    MonitorOptions after;
    monitor.readSelection(after);
    const auto sel = monitor.selection();
    if (!check(sel.bits == 0 && after.mode == MonitorOptions::Mode::stereo && !after.band
                   && sel.meterSolo() == MeterSolo::stereo && sel.filterListen() == -1,
               "ReferenceMonitor::prepare did not clear all options consistently"))
        return false;

    juce::AudioBuffer<float> audio(2, 128);
    for (int i = 0; i < 128; ++i) {
        audio.setSample(0, i, 0.5f);
        audio.setSample(1, i, -0.25f);
    }
    juce::AudioBuffer<float> expected;
    expected.makeCopyOf(audio);
    monitor.process(audio, false);
    for (int ch = 0; ch < 2; ++ch) {
        if (!check(std::memcmp(audio.getReadPointer(ch), expected.getReadPointer(ch),
                               128 * sizeof(float)) == 0,
                   "ReferenceMonitor::prepare left residual processing active"))
            return false;
    }
    return true;
}

bool monitorSwitchesCrossfadeWithoutClicks(int hz) {
    const int fade = std::max(1, static_cast<int>(std::lround(0.005 * hz)));
    const int blockLen = fade + 64;

    // 1. Meter Solo switches on constant stereo DC (+0.75, -0.25): step must be smoothed over ~5 ms.
    {
        ReferenceMonitor monitor;
        monitor.prepare(hz);
        float prevL = 0.75f, prevR = -0.25f;
        const std::array<MeterSolo, 6> seq{
            MeterSolo::left, MeterSolo::right, MeterSolo::mid,
            MeterSolo::side, MeterSolo::stereo, MeterSolo::left};
        for (const auto solo : seq) {
            monitor.setMeterSolo(solo);
            juce::AudioBuffer<float> buf(2, blockLen);
            std::fill_n(buf.getWritePointer(0), blockLen, 0.75f);
            std::fill_n(buf.getWritePointer(1), blockLen, -0.25f);
            monitor.process(buf, false);

            const float wantL = solo == MeterSolo::left ? 0.75f
                              : solo == MeterSolo::right ? -0.25f
                              : solo == MeterSolo::mid ? 0.25f
                              : solo == MeterSolo::side ? 0.5f : 0.75f;
            const float wantR = solo == MeterSolo::stereo ? -0.25f : wantL;

            const float maxStep = 2.0f / static_cast<float>(fade) + 1.e-4f;
            float worst = 0.0f;
            for (int i = 0; i < blockLen; ++i) {
                const float l = buf.getSample(0, i);
                const float r = buf.getSample(1, i);
                worst = std::max({worst, std::abs(l - prevL), std::abs(r - prevR)});
                prevL = l;
                prevR = r;
            }
            if (!check(worst <= maxStep, "Meter Solo switch clicked (excessive sample jump)"))
                return false;
            if (!check(std::abs(buf.getSample(0, blockLen - 1) - wantL) < 1.e-5f
                           && std::abs(buf.getSample(1, blockLen - 1) - wantR) < 1.e-5f,
                       "Meter Solo did not settle to target after ~5 ms crossfade"))
                return false;
        }
    }

    // 2. Filter listen switches (Off -> Flat -> A -> C -> K -> Off) on a 100 Hz stereo sine.
    {
        ReferenceMonitor monitor;
        monitor.prepare(hz);
        constexpr double freq = 100.0;
        const double maxSineStep = 2.0 * 3.14159265358979323846 * freq / hz;
        const double maxAllowedStep = maxSineStep + 2.5 / fade + 1.e-3;
        std::int64_t sampleIndex = 0;
        auto fillSine = [&](juce::AudioBuffer<float>& buf) {
            for (int i = 0; i < buf.getNumSamples(); ++i) {
                const float s = static_cast<float>(
                    0.8 * std::cos(2.0 * 3.14159265358979323846 * freq * static_cast<double>(sampleIndex++) / hz));
                buf.setSample(0, i, s);
                buf.setSample(1, i, -s);
            }
        };
        const int settleLen = std::max(blockLen, hz / 20);
        juce::AudioBuffer<float> warmup(2, settleLen);
        fillSine(warmup);
        monitor.process(warmup, false);
        float prevL = warmup.getSample(0, settleLen - 1);
        float prevR = warmup.getSample(1, settleLen - 1);

        for (int weight : {0, 1, 2, 3, -1, 1, -1}) {
            monitor.setMeterListen(MeterSolo::stereo, weight);
            juce::AudioBuffer<float> buf(2, settleLen);
            fillSine(buf);
            auto sel = monitor.selection();
            monitor.primeMeter(buf, false, sel);
            monitor.process(buf, false, sel);
            double worst = 0.0;
            for (int i = 0; i < settleLen; ++i) {
                const float l = buf.getSample(0, i);
                const float r = buf.getSample(1, i);
                worst = std::max({worst, static_cast<double>(std::abs(l - prevL)),
                                  static_cast<double>(std::abs(r - prevR))});
                prevL = l;
                prevR = r;
            }
            if (!check(worst <= maxAllowedStep, "Filter listen switch clicked"))
                return false;
        }
    }

    // 3. Band listen switches: on/off AND switching between Band listen and Meter Solo / Filter listen.
    {
        ReferenceMonitor monitor;
        monitor.prepare(hz);
        constexpr double freq = 100.0;
        const double maxSineStep = 2.0 * 3.14159265358979323846 * freq / hz;
        const double maxAllowedStep = maxSineStep + 2.5 / fade + 1.e-3;
        std::int64_t sampleIndex = 0;
        auto fillSine = [&](juce::AudioBuffer<float>& buf) {
            for (int i = 0; i < buf.getNumSamples(); ++i) {
                const float s = static_cast<float>(
                    0.8 * std::cos(2.0 * 3.14159265358979323846 * freq * static_cast<double>(sampleIndex++) / hz));
                buf.setSample(0, i, s);
                buf.setSample(1, i, -s);
            }
        };
        const int runLen = std::max(blockLen, hz / 20);
        juce::AudioBuffer<float> buf(2, runLen);
        fillSine(buf);
        monitor.process(buf, false);
        float prevL = buf.getSample(0, runLen - 1);
        float prevR = buf.getSample(1, runLen - 1);

        auto runAndCheck = [&](const char* what) -> bool {
            fillSine(buf);
            auto sel = monitor.selection();
            monitor.primeMeter(buf, false, sel);
            monitor.process(buf, false, sel);
            double worst = 0.0;
            for (int i = 0; i < runLen; ++i) {
                const float l = buf.getSample(0, i);
                const float r = buf.getSample(1, i);
                worst = std::max({worst, static_cast<double>(std::abs(l - prevL)),
                                  static_cast<double>(std::abs(r - prevR))});
                prevL = l;
                prevR = r;
            }
            return check(worst <= maxAllowedStep, what);
        };

        MonitorOptions bandOn;
        bandOn.band = true;
        bandOn.low = 2000;
        bandOn.high = 5000;
        monitor.configure(bandOn);
        if (!runAndCheck("Band listen engage clicked")) return false;

        // Switch directly from Band listen to Meter Solo (as Editor::chooseMeterSolo does).
        monitor.configure({});
        monitor.setMeterListen(MeterSolo::left, -1);
        if (!runAndCheck("Band listen to Meter Solo switch clicked")) return false;

        // Switch from Meter Solo back to Band listen.
        monitor.setMeterSolo(MeterSolo::stereo);
        monitor.configure(bandOn);
        if (!runAndCheck("Meter Solo to Band listen switch clicked")) return false;

        // Switch from Band listen to Filter listen (A-weighting).
        monitor.configure({});
        monitor.setMeterListen(MeterSolo::stereo, 1);
        if (!runAndCheck("Band listen to Filter listen switch clicked")) return false;

        // Switch from Filter listen back to Band listen, then Band listen off.
        monitor.setMeterSolo(MeterSolo::stereo);
        monitor.configure(bandOn);
        if (!runAndCheck("Filter listen to Band listen switch clicked")) return false;

        monitor.configure({});
        if (!runAndCheck("Band listen release clicked")) return false;
    }

    return true;
}

juce::String extractFunctionBody(const juce::String& source, const juce::String& signature) {
    const int pos = source.indexOf(signature);
    if (pos < 0) return {};
    const int open = source.indexOfChar(pos, '{');
    if (open < 0) return {};
    int depth = 0;
    for (int i = open; i < source.length(); ++i) {
        const auto ch = source[i];
        if (ch == '{') ++depth;
        else if (ch == '}') {
            if (--depth == 0) return source.substring(open, i + 1);
        }
    }
    return {};
}

bool noAtomicNotifyOnAudioThread() {
    const auto sourceDir = juce::File(__FILE__).getParentDirectory().getParentDirectory().getChildFile("Source");
    const auto fileAuditionSrc = sourceDir.getChildFile("FileAudition.cpp").loadFileAsString();
    const auto referenceSyncSrc = sourceDir.getChildFile("ReferenceSync.cpp").loadFileAsString();
    if (!check(fileAuditionSrc.isNotEmpty() && referenceSyncSrc.isNotEmpty(),
               "Could not read FileAudition.cpp / ReferenceSync.cpp for audio-thread check"))
        return false;

    bool allOk = true;
    const auto processBody = extractFunctionBody(fileAuditionSrc, "void FileAudition::process(");
    if (!check(processBody.isNotEmpty(), "Could not locate FileAudition::process body"))
        allOk = false;
    else {
        if (!check(!processBody.contains("notify_one") && !processBody.contains("notify_all")
                       && !processBody.contains("->enable("),
                   "FileAudition::process must not call notify_one/notify_all on the audio thread"))
            allOk = false;
    }

    const auto captureBody = extractFunctionBody(fileAuditionSrc, "void capture(const juce::AudioBuffer<float>&");
    if (!check(captureBody.isNotEmpty(), "Could not locate FileAudition::Match::capture body"))
        allOk = false;
    else {
        const auto finishBody = extractFunctionBody(fileAuditionSrc, "void finish(MatchState");
        const bool finishNotifies = finishBody.contains("notify_one") || finishBody.contains("notify_all")
                                    || finishBody.contains("wakeWorker(");
        if (!check(!captureBody.contains("notify_one") && !captureBody.contains("notify_all")
                       && !captureBody.contains("wakeWorker(")
                       && !(captureBody.contains("finish(") && finishNotifies),
                   "FileAudition::Match::capture must not call notify_one/notify_all on the audio thread"))
            allOk = false;
    }

    const auto addBody = extractFunctionBody(referenceSyncSrc, "void add(const juce::AudioBuffer<float>");
    if (!check(addBody.isNotEmpty(), "Could not locate ReferenceSync::Search::add body"))
        allOk = false;
    else {
        const auto interruptBody = extractFunctionBody(referenceSyncSrc, "void interrupt(");
        const bool interruptNotifies = interruptBody.contains("notify_one") || interruptBody.contains("notify_all");
        if (!check(!addBody.contains("notify_one") && !addBody.contains("notify_all")
                       && !(addBody.contains("interrupt(") && interruptNotifies),
                   "ReferenceSync::Search::add must not call notify_one/notify_all on the audio thread"))
            allOk = false;
    }

    // Functional check: synced FileAudition seek still wakes and fills promptly without audio-thread notify.
    auto tempDir = juce::File::createTempFile("adiview-notify-test");
    if (!check(tempDir.createDirectory().wasOk(), "create temp dir for notify test"))
        return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};
    auto wavFile = tempDir.getChildFile("tone.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out = wavFile.createOutputStream();
        auto writer = wav.createWriterFor(
            out, juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
        if (!check(writer != nullptr, "create wav writer for notify test"))
            return false;
        juce::AudioBuffer<float> buf(2, 48000);
        for (int i = 0; i < 48000; ++i) {
            const float s = 0.25f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        if (!check(writer->writeFromAudioSampleBuffer(buf, 0, 48000), "write tone wav"))
            return false;
    }

    FileAudition audition;
    audition.configure(wavFile.getFullPathName(), 48000.0, {}, true, false, 0.0);
    juce::AudioBuffer<float> block(2, 128);
    block.clear();
    audition.process(block, 48000.0, false, 4800);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (audition.bufferedFrames() < 1920 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!check(audition.bufferedFrames() >= 1920,
               "Synced FileAudition seek did not wake producer without audio-thread notify_one"))
        allOk = false;

    // Functional check: ReferenceSync interrupt from audio thread finishes cleanly without deadlock.
    ReferenceSync sync;
    sync.start(wavFile.getFullPathName(), 48000.0);
    sync.capture(block, 48000.0, 0);
    sync.capture(block, 48000.0, 5000);
    if (!check(sync.poll().state == ReferenceSync::State::interrupted,
               "ReferenceSync did not report interrupted after discontinuity"))
        allOk = false;
    sync.cancel();

    return allOk;
}

bool spectrumDisplayFeatures() {
    bool allOk = true;

    // 1. ValueTree option reading and defaults.
    auto node = pane("Spectrum");
    const auto defaults = SpectrumDisplay::read(node);
    if (!check(defaults.fftSize == 0 && defaults.averagingMs == 0 && defaults.smoothingOctave == 0
                   && !defaults.peakHold && defaults.channels == adiview::SpectrumChannelMode::Combined,
               "SpectrumDisplay defaults must preserve existing appearance"))
        allOk = false;

    node.setProperty("spectrumFftSize", 16384, nullptr);
    node.setProperty("spectrumAvgMs", 500, nullptr);
    node.setProperty("spectrumSmoothing", 6, nullptr);
    node.setProperty("spectrumPeakHold", true, nullptr);
    node.setProperty("spectrumChannels", static_cast<int>(adiview::SpectrumChannelMode::MidSide), nullptr);
    const auto recalled = SpectrumDisplay::read(juce::ValueTree::fromXml(*node.createXml()));
    if (!check(recalled.fftSize == 16384 && recalled.averagingMs == 500 && recalled.smoothingOctave == 6
                   && recalled.peakHold && recalled.channels == adiview::SpectrumChannelMode::MidSide,
               "SpectrumDisplay did not recall new options"))
        allOk = false;

    // 2. Octave smoothing (1/3, 1/6, 1/12).
    std::vector<float> flat(2049, -24.0f), scratch;
    for (int frac : {3, 6, 12}) {
        const auto s = smoothSpectrumOctave(flat, frac, scratch);
        if (!check(s.size() == flat.size() && std::abs(s[200] - (-24.0f)) < 1.e-4f,
                   "Octave smoothing distorted a flat spectrum"))
            allOk = false;
    }
    std::vector<float> impulse(2049, -120.0f);
    impulse[400] = 0.0f;
    std::vector<float> buf12, buf6, buf3;
    const auto s12 = smoothSpectrumOctave(impulse, 12, buf12);
    const auto s6 = smoothSpectrumOctave(impulse, 6, buf6);
    const auto s3 = smoothSpectrumOctave(impulse, 3, buf3);
    if (!check(s12[400] < -1.0f && s6[400] < s12[400] - 1.5f && s3[400] < s6[400] - 1.5f
                   && s3[425] > -40.0f && s12[425] < -100.0f,
               "Octave smoothing 1/12, 1/6, 1/3 did not smooth proportionally"))
        allOk = false;

    // 3. Second held-peak trace.
    SpectrumPeakHold hold;
    std::vector<float> frameA(129, -60.0f);
    frameA[30] = -6.0f;
    hold.update(0, 0, 48000.0, 100.0, frameA);
    std::vector<float> frameB(129, -80.0f);
    frameB[60] = -12.0f;
    hold.update(0, 0, 48000.0, 100.0, frameB);
    const auto held = hold.held(0, 0);
    if (!check(held.size() == 129 && held[30] == -6.0f && held[60] == -12.0f && held[10] == -60.0f,
               "SpectrumPeakHold did not retain bin-wise maximum"))
        allOk = false;
    // Secondary channel tracked independently.
    hold.update(0, 1, 48000.0, 100.0, frameB);
    const auto heldSec = hold.held(0, 1);
    if (!check(heldSec.size() == 129 && heldSec[30] == -80.0f && heldSec[60] == -12.0f,
               "SpectrumPeakHold did not track secondary channel independently"))
        allOk = false;
    // FFT bin spacing change resets peak hold cleanly.
    hold.update(0, 0, 48000.0, 50.0, frameB);
    const auto afterRebin = hold.held(0, 0);
    if (!check(afterRebin.size() == 129 && afterRebin[30] == -80.0f,
               "SpectrumPeakHold did not reset when FFT resolution changed"))
        allOk = false;
    hold.clear();
    if (!check(hold.held(0, 0).empty(), "SpectrumPeakHold::clear did not clear held peaks"))
        allOk = false;

    // 4. Note name and cents in spectrum cursor readout.
    if (!check(formatNoteAndCents(440.0) == "A4 0c", "440 Hz should format as A4 0c"))
        allOk = false;
    if (!check(formatNoteAndCents(261.625565) == "C4 0c", "261.63 Hz should format as C4 0c"))
        allOk = false;
    if (!check(formatNoteAndCents(440.0 * std::exp2(25.0 / 1200.0)) == "A4 +25c",
               "+25 cents above A4 should format as A4 +25c"))
        allOk = false;
    if (!check(formatNoteAndCents(440.0 * std::exp2(-18.0 / 1200.0)) == "A4 -18c",
               "-18 cents below A4 should format as A4 -18c"))
        allOk = false;
    if (!check(formatNoteAndCents(55.0) == "A1 0c", "55 Hz should format as A1 0c"))
        allOk = false;
    const auto cursorText = formatSpectrumCursor(440.0, -12.3);
    if (!check(cursorText.contains("440 Hz") && cursorText.contains("A4 0c") && cursorText.contains("-12.3 dB"),
               "Spectrum cursor readout missing note name and cents"))
        allOk = false;

    // 5. Split spectrum snapshot round-trip.
    auto splitSnap = std::make_shared<adiview::AnalysisSnapshot>();
    splitSnap->sampleRate = 48000.0;
    splitSnap->binHz = 48000.0 / 2048.0;
    splitSnap->spectrumChannels = adiview::SpectrumChannelMode::MidSide;
    splitSnap->spectrumDb = {-12.0f, -6.0f, -18.0f};
    splitSnap->spectrumSecondaryDb = {-24.0f, -30.0f, -15.0f};
    SpectrumLayers splitLayers{{0, 0xff69cdad, "Master", splitSnap}};
    const auto encoded = encodeSpectrum(splitLayers);
    const auto decoded = decodeSpectrum(encoded);
    if (!check(decoded && decoded->size() == 1
                   && decoded->front().picture->spectrumChannels == adiview::SpectrumChannelMode::MidSide
                   && decoded->front().picture->spectrumDb == splitSnap->spectrumDb
                   && decoded->front().picture->spectrumSecondaryDb == splitSnap->spectrumSecondaryDb,
               "Split spectrum snapshot did not round-trip secondary channel"))
        allOk = false;

    return allOk;
}

bool workerConfiguredSpectrum() {
    auto processor = std::make_unique<Processor>(false, juce::File::createTempFile("adiview-review-worker"));
    constexpr double hz = 48000.0;
    constexpr int blockSize = 512;
    processor->prepareToPlay(hz, blockSize);
    Worker worker(*processor);

    const SpectrumRequest req{{8192, 0.1, adiview::SpectrumChannelMode::MidSide}, {}, false};
    auto reqs = std::make_shared<SpectrumRequests>();
    reqs->insert(req);
    worker.setSpectra(reqs);
    worker.setDemand(configuredSpectrumDemand);

    juce::AudioBuffer<float> audio(2, blockSize);
    juce::MidiBuffer midi;
    std::int64_t sample = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::shared_ptr<const adiview::AnalysisSnapshot> snap;
    while (std::chrono::steady_clock::now() < deadline) {
        for (int b = 0; b < 4; ++b) {
            for (int i = 0; i < blockSize; ++i, ++sample) {
                const double t = static_cast<double>(sample) / hz;
                const float mid = 0.5f * std::sin(2.0f * 3.14159265358979323846f * 1000.0f * static_cast<float>(t));
                const float side = 0.25f * std::sin(2.0f * 3.14159265358979323846f * 3000.0f * static_cast<float>(t));
                audio.setSample(0, i, mid + side);
                audio.setSample(1, i, mid - side);
            }
            midi.clear();
            processor->processBlock(audio, midi);
        }
        if (const auto frame = worker.frame()) {
            const auto it = frame->spectrumCaptures.find(req);
            if (it != frame->spectrumCaptures.end() && !it->second.empty()
                && it->second.front().picture && it->second.front().picture->spectrumDb.size() > 100
                && it->second.front().picture->spectrumSecondaryDb.size() == it->second.front().picture->spectrumDb.size()) {
                snap = it->second.front().picture;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    if (!check(snap != nullptr, "Worker did not publish configured spectrum capture"))
        return false;
    const double expectedBinHz = hz / 8192.0;
    if (!check(std::abs(snap->binHz - expectedBinHz) < 1.e-6
                   && snap->spectrumChannels == adiview::SpectrumChannelMode::MidSide,
               "Worker configured spectrum had wrong FFT size or channel mode"))
        return false;
    const auto bin1k = static_cast<std::size_t>(std::llround(1000.0 / snap->binHz));
    const auto bin3k = static_cast<std::size_t>(std::llround(3000.0 / snap->binHz));
    if (!check(snap->spectrumDb[bin1k] > snap->spectrumDb[bin3k] + 20.0f
                   && snap->spectrumSecondaryDb[bin3k] > snap->spectrumSecondaryDb[bin1k] + 20.0f,
               "Worker Mid/Side configured spectrum did not separate Mid 1 kHz and Side 3 kHz"))
        return false;
    return true;
}

bool spectrogramDisplayAndFreeze() {
    bool allOk = true;

    // 1. ValueTree option reading and defaults.
    auto node = pane("Spectrogram");
    const auto defaults = SpectrogramDisplay::read(node);
    if (!check(defaults.lowHz == 20. && defaults.highHz == 20000. && defaults.floorDb == -96.
                   && defaults.ceilingDb == 0. && defaults.speed == 30,
               "SpectrogramDisplay defaults must preserve existing appearance"))
        allOk = false;

    node.setProperty("spectrogramLowHz", 120., nullptr);
    node.setProperty("spectrogramHighHz", 8000., nullptr);
    node.setProperty("spectrogramFloorDb", -110., nullptr);
    node.setProperty("spectrogramCeilingDb", -12., nullptr);
    node.setProperty("spectrogramSpeed", 60, nullptr);
    const auto recalled = SpectrogramDisplay::read(juce::ValueTree::fromXml(*node.createXml()));
    if (!check(recalled.lowHz == 120. && recalled.highHz == 8000. && recalled.floorDb == -110.
                   && recalled.ceilingDb == -12. && recalled.speed == 60,
               "SpectrogramDisplay did not recall custom range and speed"))
        allOk = false;

    // 2. Floor and ceiling dB control mapped pixel brightness.
    {
        adiview::AnalysisSnapshot snap;
        snap.sampleRate = 48000.0;
        for (int c = 0; c < 240; ++c) {
            auto col = std::make_shared<adiview::SpectrogramColumn>();
            col->endSample = static_cast<std::int64_t>(c + 1) * 1600;
            col->lowHz = 20.f;
            col->highHz = 20000.f;
            col->hasDb = true;
            col->db.fill(-60.0f);
            col->level.fill(96);
            snap.spectrogram.push_back(std::move(col));
        }

        auto renderBrightness = [&](double floorDb, double ceilingDb) -> float {
            SpectrogramImage img;
            SpectrogramDisplay cfg;
            cfg.floorDb = floorDb;
            cfg.ceilingDb = ceilingDb;
            cfg.ruler = false;
            juce::Image canvas(juce::Image::RGB, 240, 256, true, juce::SoftwareImageType{});
            juce::Graphics g(canvas);
            img.paint(g, canvas.getBounds(), snap, cfg, {-1, -1});
            return canvas.getPixelAt(120, 128).getPerceivedBrightness();
        };

        const float clampedDark = renderBrightness(-50., 0.);
        const float midMapped = renderBrightness(-70., -50.);
        const float saturatedBright = renderBrightness(-90., -60.);
        if (!check(clampedDark < midMapped - 0.1f && midMapped < saturatedBright - 0.1f,
                   "Spectrogram floor/ceiling dB did not remap brightness dynamically"))
            allOk = false;
    }

    // 3. Frozen spectrogram round-trip & document size budget.
    {
        adiview::AnalysisSnapshot snap;
        snap.sampleRate = 48000.0;
        for (int c = 0; c < 240; ++c) {
            auto col = std::make_shared<adiview::SpectrogramColumn>();
            col->endSample = static_cast<std::int64_t>(c + 1) * 1600;
            col->lowHz = 100.f;
            col->highHz = 8000.f;
            col->hasDb = true;
            col->db.fill(-115.25f);
            col->db[128] = -6.50f;
            snap.spectrogram.push_back(std::move(col));
        }
        const auto encoded = encodeSpectrogram(snap);
        if (!check(encoded.isNotEmpty(), "encodeSpectrogram returned empty string"))
            allOk = false;
        auto doc = initialState(false, 1);
        doc.getChild(0).getChild(0).setProperty("spectrogramFreeze", encoded, nullptr);
        if (!check(scopeDocumentFits(doc), "Full 240-column frozen spectrogram exceeded session document limit"))
            allOk = false;
        const auto decoded = decodeSpectrogram(encoded);
        if (!check(decoded && decoded->size() == 1 && decoded->front().picture
                       && decoded->front().picture->spectrogram.size() == 240
                       && std::abs(decoded->front().picture->sampleRate - 48000.0) < 1.e-6,
                   "decodeSpectrogram failed to restore 240 columns")) {
            allOk = false;
        } else {
            const auto& col = *decoded->front().picture->spectrogram.back();
            if (!check(col.hasDb && std::abs(col.lowHz - 100.f) < 0.5f && std::abs(col.highHz - 8000.f) < 0.5f
                           && std::abs(col.db[0] - (-115.25f)) < 0.02f
                           && std::abs(col.db[128] - (-6.50f)) < 0.02f
                           && col.endSample == 240 * 1600,
                       "decodeSpectrogram lost calibrated dB or frequency metadata"))
                allOk = false;
        }
    }

    // 4. Changing display low/high Hz remaps a frozen spectrogram vertically.
    {
        adiview::AnalysisSnapshot snap;
        snap.sampleRate = 48000.0;
        // Place a sharp 0 dBFS horizontal line at 1000 Hz in a 20..20000 Hz capture.
        // Band for 1000 Hz in [20, 20000]: 256 * log(1000/20)/log(20000/20) = 256 * 0.5663 = 145.
        const std::size_t band1k = static_cast<std::size_t>(std::floor(256.0 * std::log(1000.0 / 20.0) / std::log(20000.0 / 20.0)));
        for (int c = 0; c < 240; ++c) {
            auto col = std::make_shared<adiview::SpectrogramColumn>();
            col->endSample = static_cast<std::int64_t>(c + 1) * 1600;
            col->lowHz = 20.f;
            col->highHz = 20000.f;
            col->hasDb = true;
            col->db.fill(-120.0f);
            col->db[band1k] = 0.0f;
            col->level.fill(0);
            col->level[band1k] = 255;
            snap.spectrogram.push_back(std::move(col));
        }
        SpectrogramImage img;
        SpectrogramDisplay zoomed;
        zoomed.lowHz = 500.;
        zoomed.highHz = 2000.;
        zoomed.ruler = false;
        juce::Image canvas(juce::Image::RGB, 240, 256, true, juce::SoftwareImageType{});
        juce::Graphics g(canvas);
        img.paint(g, canvas.getBounds(), snap, zoomed, {-1, -1});
        // In [500, 2000] Hz, 1000 Hz is the exact geometric midpoint -> pixel y ~= 128!
        float maxCenter = 0.f, maxOldPos = 0.f;
        for (int y = 122; y <= 134; ++y)
            maxCenter = std::max(maxCenter, canvas.getPixelAt(120, y).getPerceivedBrightness());
        // Old y for band 145 was 255 - 145 = 110.
        for (int y = 104; y <= 116; ++y)
            maxOldPos = std::max(maxOldPos, canvas.getPixelAt(120, y).getPerceivedBrightness());
        if (!check(maxCenter > 0.7f && maxOldPos < 0.25f,
                   "SpectrogramImage did not remap frozen snapshot to new low/high Hz range"))
            allOk = false;
    }

    return allOk;
}

bool workerConfiguredSpectrogram() {
    auto processor = std::make_unique<Processor>(false, juce::File::createTempFile("adiview-review-sonogram"));
    constexpr double hz = 48000.0;
    constexpr int blockSize = 512;
    processor->prepareToPlay(hz, blockSize);
    Worker worker(*processor);

    const SpectrogramRequest req{{200., 4000., 60.}, {}};
    auto reqs = std::make_shared<SpectrogramRequests>();
    reqs->insert(req);
    worker.setSpectrograms(reqs);
    worker.setDemand(configuredSpectrogramDemand);

    juce::AudioBuffer<float> audio(2, blockSize);
    juce::MidiBuffer midi;
    std::int64_t sample = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::shared_ptr<const adiview::AnalysisSnapshot> snap;
    while (std::chrono::steady_clock::now() < deadline) {
        for (int b = 0; b < 4; ++b) {
            for (int i = 0; i < blockSize; ++i, ++sample) {
                const float s = 0.5f * std::sin(2.0f * 3.14159265358979323846f * 1000.0f * static_cast<float>(sample) / static_cast<float>(hz));
                audio.setSample(0, i, s);
                audio.setSample(1, i, s);
            }
            midi.clear();
            processor->processBlock(audio, midi);
        }
        if (const auto frame = worker.frame()) {
            const auto it = frame->spectrogramCaptures.find(req);
            if (it != frame->spectrogramCaptures.end() && !it->second.empty()
                && it->second.front().picture && it->second.front().picture->spectrogram.size() >= 10) {
                snap = it->second.front().picture;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    if (!check(snap != nullptr, "Worker did not publish configured spectrogram capture"))
        return false;
    const auto& cols = snap->spectrogram;
    const auto& lastCol = *cols.back();
    const auto dt = static_cast<double>(cols.back()->endSample - cols[cols.size() - 2]->endSample);
    if (!check(lastCol.hasDb && std::abs(lastCol.lowHz - 200.f) < 0.5f && std::abs(lastCol.highHz - 4000.f) < 0.5f
                   && std::abs(dt - hz / 60.0) <= 2.0,
               "Worker configured spectrogram had wrong frequency range or column cadence"))
        return false;
    return true;
}

} // namespace

int main() {
    bool ok = true;
    for (int hz : {48000, 96000}) {
        if (!resetAndBypassClearFilterTails(hz)) {
            std::cerr << "resetAndBypassClearFilterTails failed at " << hz << " Hz\n";
            ok = false;
        }
        if (!prepareClearsAllMonitorOptions(hz)) {
            std::cerr << "prepareClearsAllMonitorOptions failed at " << hz << " Hz\n";
            ok = false;
        }
        if (!monitorSwitchesCrossfadeWithoutClicks(hz)) {
            std::cerr << "monitorSwitchesCrossfadeWithoutClicks failed at " << hz << " Hz\n";
            ok = false;
        }
    }
    if (!scopedNoDenormalsActive()) {
        std::cerr << "scopedNoDenormalsActive failed\n";
        ok = false;
    }
    if (!noAtomicNotifyOnAudioThread()) {
        std::cerr << "noAtomicNotifyOnAudioThread failed\n";
        ok = false;
    }
    if (!spectrumDisplayFeatures()) {
        std::cerr << "spectrumDisplayFeatures failed\n";
        ok = false;
    }
    if (!workerConfiguredSpectrum()) {
        std::cerr << "workerConfiguredSpectrum failed\n";
        ok = false;
    }
    if (!spectrogramDisplayAndFreeze()) {
        std::cerr << "spectrogramDisplayAndFreeze failed\n";
        ok = false;
    }
    if (!workerConfiguredSpectrogram()) {
        std::cerr << "workerConfiguredSpectrogram failed\n";
        ok = false;
    }
    if (!ok) return 1;
    std::cout << "ADI-View review tests passed\n";
    return 0;
}
