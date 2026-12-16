#include <chrono>
#include "Editor.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include "ShapeChecks.h"
static void check(bool b, const char *message)
{
    if (!b)
        throw std::runtime_error(message);
}
#include "RoutingChecks.h"
struct Gestures : juce::AudioProcessorParameter::Listener
{
    int starts = 0, ends = 0;
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool begin) override { begin ? ++starts : ++ends; }
};

static void testLargeHostBlockHistory()
{
    for (const int hz:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
    {
        auto modelPtr = std::make_unique<ClipProcessor>();
        auto& model = *modelPtr;
        model.prepareToPlay(hz,32);
        model.displayTelemetry->enable(true);
        const int bucket=juce::roundToInt(hz*.002);
        juce::AudioBuffer<float> audio(2,bucket*4);
        for (int ch=0;ch<2;++ch) juce::FloatVectorOperations::fill(audio.getWritePointer(ch),.25f,audio.getNumSamples());
        juce::MidiBuffer midi;
        model.processBlock(audio,midi);
        adil::DisplayFrame frame;
        for (int i=1;i<=4;++i)
            check(model.displayTelemetry->pop(frame) && frame.sampleRate==hz &&
                  frame.samplePosition==static_cast<std::uint64_t>(i*bucket) && frame.samples==static_cast<unsigned>(bucket),
                  "oversized host block must preserve the 2 ms waveform clock");
    }
}

static void testShapeInterface()
{
    using namespace adiclip;
    check(shapes::modeCount == modes.size(), "one shape per mode name");
    for (int mode = 0; mode < shapes::modeCount; ++mode)
    {
        (void)shapes::needsOversampling(mode);
        for (float soften : {0.f, 50.f, 100.f})
            for (float thresholdDb : {-48.f, -12.f, 0.f})
                for (bool fourBand : {false, true})
                {
                    shapes::Settings settings;
                    settings.softenPercent = soften;
                    settings.thresholdDb = thresholdDb;
                    settings.thresholdGain = juce::Decibels::decibelsToGain(thresholdDb);
                    settings.fourBand = fourBand;
                    settings.sampleRate = 96000.;
                    for (float x : {-16.f, -1.f, -.5f, -0.f, 0.f, 1e-30f, .5f, 1.f, 16.f})
                        check(std::isfinite(shapes::shapeSample(mode, x, settings)), "shapeSample finite");
                    shapes::ShapeState state, other;
                    shapes::prepareState(state, settings.sampleRate, 2);
                    shapes::prepareState(other, settings.sampleRate * 2, 2);
                    juce::AudioBuffer<float> audio(2, 64);
                    for (int block = 0; block < 4; ++block)
                    {
                        for (int ch = 0; ch < 2; ++ch)
                            for (int i = 0; i < 64; ++i)
                                audio.setSample(ch, i, 4.f * std::sin(float(block * 64 + i) * (.07f + .01f * ch)));
                        shapes::shapeBlock(mode, audio.getArrayOfWritePointers(), 2, 64, settings, state);
                        for (int ch = 0; ch < 2; ++ch)
                            for (int i = 0; i < 64; ++i)
                                check(std::isfinite(audio.getSample(ch, i)), "shapeBlock finite");
                    }
                    shapes::carryHistory(state, other);
                    shapes::resetState(state);
                }
    }
}

static void testRoutingInterface()
{
    using namespace adiclip;
    constexpr int n = 64;
    for (const double rate : {44100., 48000., 96000., 1536000.})
        for (const int channels : {1, 2})
        {
            routing::RoutingState state, other;
            routing::prepare(state, rate, rate * 2, channels);
            routing::prepare(other, rate, rate * 4, channels);
            juce::AudioBuffer<float> input(2, n), dry(2, n), work(2, n);
            std::array<juce::AudioBuffer<float>, routing::bandCount> bands;
            std::array<std::array<float *, routing::maxChannels>, routing::bandCount> bandChannels{};
            std::array<float *const *, routing::bandCount> bandPointers{};
            for (size_t b = 0; b < bands.size(); ++b)
            {
                bands[b].setSize(2, n);
                for (int ch = 0; ch < 2; ++ch)
                    bandChannels[b][(size_t)ch] = bands[b].getWritePointer(ch);
                bandPointers[b] = bandChannels[b].data();
            }
            // Crossovers at the ends of their ranges, in and out of order.
            for (const auto &hz : {std::array<float, 3>{40.f, 100.f, 1000.f}, std::array<float, 3>{250.f, 6000.f, 16000.f},
                                   std::array<float, 3>{250.f, 100.f, 1000.f}, std::array<float, 3>{100.f, 1000.f, 10000.f}})
                for (int block = 0; block < 4; ++block)
                {
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < n; ++i)
                        {
                            const float x = 4.f * std::sin(float(block * n + i) * (.07f + .01f * ch));
                            input.setSample(ch, i, x);
                            dry.setSample(ch, i, .5f * x);
                        }
                    routing::setCrossovers(state, hz[0], hz[1], hz[2]);
                    routing::splitBands(input.getArrayOfReadPointers(), bandPointers.data(), channels, n, state);
                    for (const auto &band : bands)
                        for (int ch = 0; ch < channels; ++ch)
                            for (int i = 0; i < n; ++i)
                                check(std::isfinite(band.getSample(ch, i)), "splitBands finite");
                    for (int b = 0; b < routing::bandCount; ++b)
                        for (float bandMix : {0.f, 50.f, 100.f})
                        {
                            work.makeCopyOf(input);
                            routing::blendBand(b, bandMix, bands[(size_t)b].getArrayOfReadPointers(),
                                               work.getArrayOfWritePointers(), channels, n, state);
                        }
                    for (float midSide : {-100.f, 0.f, 100.f})
                        if (channels == 2)
                        {
                            work.makeCopyOf(input);
                            routing::stereoBeforeShaping(midSide, work.getWritePointer(0), work.getWritePointer(1), n, state);
                            routing::stereoAfterShaping(midSide, work.getWritePointer(0), work.getWritePointer(1), n, state);
                        }
                    for (bool delta : {false, true})
                        for (bool bypassed : {false, true})
                            for (bool guardOn : {false, true})
                                for (float mixPercent : {0.f, 50.f, 100.f})
                                    for (float ceilingDb : {-48.f, -6.f, 0.f})
                                    {
                                        routing::OutputSettings settings;
                                        settings.mixPercent = mixPercent;
                                        settings.delta = delta;
                                        settings.bypassed = bypassed;
                                        settings.guardOn = guardOn;
                                        settings.ceilingDb = ceilingDb;
                                        work.makeCopyOf(input);
                                        routing::afterShaping(settings, input.getArrayOfReadPointers(),
                                                              work.getArrayOfWritePointers(), channels, n, state);
                                        routing::finishOutput(settings, dry.getArrayOfReadPointers(),
                                                              work.getArrayOfWritePointers(), channels, n, state);
                                        for (int ch = 0; ch < channels; ++ch)
                                            for (int i = 0; i < n; ++i)
                                                check(std::isfinite(work.getSample(ch, i)), "finishOutput finite");
                                    }
                }
            routing::carryHistory(state, other);
            routing::reset(state);
        }
}

static void testPlaybackQuality()
{
    constexpr int rates[]{44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
    constexpr int four[]{32, 32, 8, 8, 4, 4, 2, 2, 1, 1};
    constexpr int single[]{32, 32, 32, 32, 16, 16, 8, 8, 4, 4};
    for (std::size_t i = 0; i < std::size(rates); ++i)
        for (int choice = 0; choice <= 5; ++choice)
        {
            for (const bool fourBands : {false, true})
            {
                const auto expected = juce::jmin(1 << choice, fourBands ? four[i] : single[i]);
                check((1 << adiclip::Engine::qualityIndex(rates[i], false, true, fourBands, choice)) == expected,
                      "high-rate playback ceiling");
                check(adiclip::Engine::qualityIndex(rates[i], true, true, fourBands, choice) == choice,
                      "export retains selected factor");
                check(adiclip::Engine::qualityIndex(rates[i], false, false, fourBands, choice) == choice,
                      "manual playback retains selected factor");
            }
        }
    auto cappedPtr = std::make_unique<ClipProcessor>();
    auto fixedPtr = std::make_unique<ClipProcessor>();
    auto& capped = *cappedPtr;
    auto& fixed = *fixedPtr;
    juce::MidiBuffer events;
    for (auto* p : {&capped, &fixed})
    {
        p->setValue(adiclip::multi, 1.f);
        p->setValue(adiclip::offline, 5.f);
        p->setValue(adiclip::online, p == &capped ? 5.f : 0.f);
        p->prepareToPlay(768000., 128);
    }
    for (const bool exportNow : {false, true, false})
    {
        capped.setNonRealtime(exportNow);
        fixed.setNonRealtime(exportNow);
        check(capped.getLatencySamples() == fixed.getLatencySamples(), "compensated latency before first callback");
        check(capped.effectiveFactor() == (exportNow ? 32 : 1), "displayed live/export factor");
        for (int block = 0; block < 16; ++block)
        {
            juce::AudioBuffer<float> original(2, 128), other;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 128; ++i)
                    original.setSample(ch, i, 1.1f * std::sin((block * 128 + i) * (.04f + .017f * ch)));
            other.makeCopyOf(original);
            capped.processBlock(original, events);
            fixed.processBlock(other, events);
            for (int ch = 0; ch < 2; ++ch)
                check(std::memcmp(original.getReadPointer(ch), other.getReadPointer(ch), 128 * sizeof(float)) == 0,
                      "effective factor matches manually selected PCM across live/export switches");
        }
    }
    capped.setPlaybackCeiling(false);
    juce::MemoryBlock saved;
    capped.getStateInformation(saved);
    check(fixed.restoreState(saved.getData(), static_cast<int>(saved.getSize())) && !fixed.automaticPlayback() &&
          fixed.effectiveFactor() == 32, "manual high-rate setting survives project restore");
    auto xml = juce::AudioProcessor::getXmlFromBinary(saved.getData(), static_cast<int>(saved.getSize()));
    xml->removeAttribute("automaticPlayback");
    juce::AudioProcessor::copyXmlToBinary(*xml, saved);
    capped.setPlaybackCeiling(true);
    check(capped.restoreState(saved.getData(), static_cast<int>(saved.getSize())) && !capped.automaticPlayback(),
          "older projects keep their original playback quality");
}

static void testCrossoverStrip()
{
    auto processorPtr = std::make_unique<ClipProcessor>();
    auto& processor = *processorPtr;
    processor.setValue(adiclip::multi, 1);
    processor.setValue(adiclip::mid, 200.f);
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    auto* strip = editor->findChildWithID("crossoverStrip");
    check(strip && strip->isVisible(), "four-band mode must show one crossover strip");
    const auto point = [strip](double hz) {
        return juce::Point<float>(static_cast<float>(strip->getWidth() * std::log(hz / 20.) / std::log(1000.)), 6.f);
    };
    const auto start = point(100.);
    const auto event = [&](juce::Point<float> position, bool moved) {
        const auto time = juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), position,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
            strip, strip, time, start, time, 1, moved);
    };
    Gestures gestures;
    auto& parameter = processor.parameter(adiclip::low);
    parameter.addListener(&gestures);
    strip->mouseDown(event(start, false));
    strip->mouseDrag(event(point(230.), true));
    strip->mouseUp(event(point(230.), true));
    parameter.removeListener(&gestures);
    check(gestures.starts == 1 && gestures.ends == 1, "one handle drag must balance one host gesture");
    check(processor.values()[adiclip::low] == 230.f && processor.values()[adiclip::mid] == 200.f,
          "overlapping ranges must let the low handle cross the mid handle without moving it");
    const auto lowBounds = editor->getChildComponent(adiclip::low)->getBounds();
    check(!lowBounds.intersects(editor->getChildComponent(adiclip::mid)->getBounds()),
          "crossed handles must keep independently editable number fields");
    check(processor.undo.undo() && processor.values()[adiclip::low] == 100.f, "one undo restores the crossover");
    const auto size = editor->getLocalBounds();
    processor.setValue(adiclip::multi, 0);
    editor->resized();
    check(!strip->isVisible() && editor->getLocalBounds() == size, "single band hides the strip at the same size");
}
int main(int argc, char **argv)
{
    try
    {
        juce::ScopedJuceInitialiser_GUI init;
        if(argc>1 && juce::String(argv[1])=="--meter-cpu")
        {
            for(int rate:{44100,48000})
            {
                double totals[2]{};unsigned long long samples[2]{};
                for(int pair=0;pair<4;++pair)for(int step=0;step<2;++step)
                {
                    const int on=(pair+step)%2;auto pPtr=std::make_unique<ClipProcessor>();auto& p=*pPtr;p.prepareToPlay(rate,256);p.displayTelemetry->enable(on!=0);
                    juce::AudioBuffer<float> audio(2,256);juce::MidiBuffer midi;
                    for(int block=0;block<rate*16/256;++block)
                    {
                        for(int c=0;c<2;++c)for(int i=0;i<256;++i)audio.setSample(c,i,1.4f*std::sin(float(block*256+i)*.1f));
                        auto start=std::chrono::steady_clock::now();p.processBlock(audio,midi);auto end=std::chrono::steady_clock::now();
                        if(block>rate/256){totals[on]+=std::chrono::duration<double>(end-start).count();samples[on]+=256;}
                        adil::DisplayFrame f;while(p.displayTelemetry->pop(f)){}
                    }
                }
                const auto off=100*totals[0]/(double(samples[0])/rate), on=100*totals[1]/(double(samples[1])/rate);
                std::cout<<rate<<" meter off core% "<<off<<" on core% "<<on<<" extra percentage points "<<on-off<<"\n";
            }
            return 0;
        }
        testPlaybackQuality();
        testLargeHostBlockHistory();
        testShapeInterface();
        shapechecks::run(check);
        testRoutingInterface();
        routingchecks::run();
        testCrossoverStrip();
        {
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            const auto initialSize = model.editorSize;
            model.setValue(adiclip::multi, 1);
            auto makeEditor = [&]
            { return std::unique_ptr<juce::AudioProcessorEditor>(model.createEditor()); };
            auto editor = makeEditor();
            check(editor->getPeer() == nullptr, "UI regression must stay peer-free");
            check(editor->getWidth() == initialSize.x && editor->getHeight() == initialSize.y,
                  "default size preserved during construction");
            check(editor->getChildComponent(adiclip::bandMode)->isVisible(), "four-band initial layout");
            check(!editor->getChildComponent(adiclip::mode)->isVisible(),
                  "single-band controls hidden on reopen");
            editor->setSize(1000, 600);
            editor.reset();
            editor = makeEditor();
            check(editor->getWidth() == 1000 && editor->getHeight() == 600, "remember size on reopen");
            juce::MemoryBlock saved;
            model.getStateInformation(saved);
            auto restoredPtr = std::make_unique<ClipProcessor>();
            auto& restored = *restoredPtr;
            restored.setStateInformation(saved.getData(), (int)saved.getSize());
            std::unique_ptr<juce::AudioProcessorEditor> restoredEditor(restored.createEditor());
            check(restoredEditor->getWidth() == 1000 && restoredEditor->getHeight() == 600,
                  "remember size after state load");
            check(restoredEditor->getChildComponent(adiclip::bandMode)->isVisible(),
                  "four-band state-load layout");
            model.setValue(adiclip::multi, 0);
            editor->resized();
            for (int index :
                 {adiclip::mode, adiclip::bandMode, adiclip::online, adiclip::offline, adiclip::target})
            {
                if (index == adiclip::bandMode)
                {
                    model.setValue(adiclip::multi, 1);
                    editor->resized();
                }
                auto *control = dynamic_cast<ClipControl *>(editor->getChildComponent(index));
                ClipChoice *choice = nullptr;
                for (auto *c : control->getChildren())
                    if (auto *v = dynamic_cast<ClipChoice *>(c))
                        choice = v;
                check(choice != nullptr, "choice exists");
                Gestures gestures;
                model.parameter(index).addListener(&gestures);
                // Reproduce the timer running between an async selection and its callback.
                const int wanted = choice->getSelectedId() == 2 ? 3 : 2;
                choice->setSelectedId(wanted, juce::sendNotificationAsync);
                control->sync();
                check(choice->getSelectedId() == wanted, "poll must preserve pending menu result");
                choice->onChange();
                check(model.values()[index] == wanted - (index == adiclip::target ? 0 : 1),
                      "commit picked id");
                const int before = gestures.starts;
                choice->onChange();
                check(gestures.starts == before, "unchanged choice emits no gesture");
                for (int item = 0; item < choice->getNumItems(); ++item)
                {
                    choice->showPopup();
                    juce::Component *popup = nullptr;
                    for (auto *child : editor->getChildren())
                        if (child->getComponentID() == "choicePopup" && child->isVisible())
                            popup = child;
                    check(popup != nullptr, "popup exists");
                    check(popup->getPeer() == nullptr, "popup must not create a native window in test");
                    for (auto *entry : popup->getChildren())
                        check(editor->getLocalBounds().contains(entry->getBounds()),
                              "menu item inside editor");
                    auto *button = dynamic_cast<juce::TextButton *>(popup->getChildComponent(item));
                    check(button != nullptr, "popup item is reachable");
                    button->onClick();
                    control->sync();
                    check(model.values()[index] == item + (index == adiclip::target ? 1 : 0),
                          "direct popup pick survives sync");
                }
                choice->setSelectedItemIndex(0, juce::sendNotificationSync);
                choice->showPopup();
                choice->keyPressed(juce::KeyPress(juce::KeyPress::downKey));
                choice->keyPressed(juce::KeyPress(juce::KeyPress::downKey));
                choice->keyPressed(juce::KeyPress(juce::KeyPress::upKey));
                choice->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
                check(choice->getSelectedItemIndex() == 1, "popup Up/Down/Enter navigation");
                const auto value = model.values()[index];
                const int count = gestures.starts;
                choice->showPopup();
                choice->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
                check(gestures.starts == count, "popup Enter unchanged is no-op");
                choice->showPopup();
                choice->keyPressed(juce::KeyPress(juce::KeyPress::downKey));
                choice->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                check(model.values()[index] == value, "popup Escape cancels");
                check(gestures.starts == gestures.ends, "popup gestures balanced");
                model.parameter(index).removeListener(&gestures);
            }
        }
        if (argc > 1 && juce::String(argv[1]) == "--profile-paint")
        {
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            model.prepareToPlay(48000,256);
            std::unique_ptr<juce::AudioProcessorEditor> editor(model.createEditor());
            check(editor->getPeer() == nullptr, "paint profile must not create a native window");
            editor->setSize(1080, 720);
            check(model.displayTelemetry->beginBlock(false),"paint profile subscription");
            for (int i=0;i<24000;++i)
            {
                const float peak=.1f+.8f*std::abs(std::sin(i*.13f));
                model.displayTelemetry->add(peak,peak*.8f,.2f,double(peak)*peak,-11.f,-11.f,-11.f);
            }
            juce::Image surface(juce::Image::RGB, 1080, 720, true);
            for (bool partial : {false, true})
            {
                const auto start = juce::Time::getMillisecondCounterHiRes();
                for (int i = 0; i < 100; ++i)
                {
                    juce::Graphics graphics(surface);
                    if (partial)
                    {
                        juce::RectangleList<int> clips;
                        clips.add({18, 76, 860, 402});
                        clips.add({882, 76, 190, 140});
                        clips.add({595, 656, 480, 64});
                        graphics.reduceClipRegion(clips);
                    }
                    editor->paintEntireComponent(graphics, true);
                }
                std::cout << (partial ? "animated regions" : "whole editor") << " software paint ms/frame: "
                          << (juce::Time::getMillisecondCounterHiRes() - start) / 100. << '\n';
            }
            return 0;
        }
        auto pPtr = std::make_unique<ClipProcessor>();
        auto& p = *pPtr;
        p.setValue(adiclip::online, 0);
        p.setValue(adiclip::guard, 0);
        p.prepareToPlay(48000, 256);
        juce::AudioBuffer<float> b(2, 256);
        juce::MidiBuffer midi;
        for (int m = 0; m < 8; ++m)
        {
            p.setValue(adiclip::mode, (float)m);
            for (int block = 0; block < 10; ++block)
            {
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < 256; ++i)
                        b.setSample(c, i, 2.f * std::sin((float)(i + block * 256) * .133f));
                p.processBlock(b, midi);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < 256; ++i)
                        check(std::isfinite(b.getSample(c, i)), "non-finite sample");
            }
        }
        const int expected[] = {0, 31, 38, 41, 43, 44};
        for (int q = 0; q < 6; ++q)
        {
            p.setValue(adiclip::online, (float)q);
            b.clear();
            p.processBlock(b, midi);
            check(p.getLatencySamples() == expected[q], "online latency");
        }
        const int offline[] = {0, 49, 61, 65, 67, 68};
        p.setNonRealtime(true);
        check(p.getLatencySamples() == offline[static_cast<int>(p.values()[adiclip::offline])], "offline mode reports latency before the next callback");
        p.prepareToPlay(48000, 256);
        for (int q = 0; q < 6; ++q)
        {
            p.setValue(adiclip::offline, (float)q);
            check(p.getLatencySamples() == offline[q], "export latency notification before processing");
            b.clear();
            p.processBlock(b, midi);
            check(p.getLatencySamples() == offline[q], "export latency");
        }
        b.setSample(0, 0, std::numeric_limits<float>::quiet_NaN());
        b.setSample(1, 1, std::numeric_limits<float>::infinity());
        p.processBlock(b, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 256; ++i)
                check(std::isfinite(b.getSample(c, i)), "invalid input containment");
        p.setValue(adiclip::input, 7.3f);
        juce::MemoryBlock state;
        p.getStateInformation(state);
        {
            auto restoredPtr = std::make_unique<ClipProcessor>();
            auto& restored = *restoredPtr;
            restored.setStateInformation(state.getData(), (int)state.getSize());
            check(std::abs(restored.values()[adiclip::input] - 7.3f) < .001f, "state gain restore");
        }
        p.setValue(adiclip::multi, 1);
        p.setValue(adiclip::bypass, 1);
        for (int block = 0; block < 30; ++block)
        {
            b.clear();
            p.processBlock(b, midi);
        }
        for (bool four : {false, true})
        {
            p.setValue(adiclip::multi, four ? 1.f : 0.f);
            std::unique_ptr<juce::AudioProcessorEditor> e(p.createEditor());
            check(e->getPeer() == nullptr, "component test must not create a native window");
            for (auto size :
                 {juce::Point<int>(780, 428), juce::Point<int>(1000, 600), juce::Point<int>(900, 720),
                  juce::Point<int>(1080, 720), juce::Point<int>(1600, 1000)})
            {
                e->setSize(size.x, size.y);
                for (int i = 0; i < adiclip::count; ++i)
                {
                    auto *a = e->getChildComponent(i);
                    if (!a->isVisible())
                        continue;
                    check(e->getLocalBounds().contains(a->getBounds()), "control outside editor");
                    for (int j = i + 1; j < adiclip::count; ++j)
                    {
                        auto *c = e->getChildComponent(j);
                        if (c->isVisible())
                            check(!a->getBounds().intersects(c->getBounds()), "controls overlap");
                    }
                }
            }
        }
        {
            // Re-prepare and in-place quality switching must carry identical histories.
            for (bool four : {false, true})
            {
                auto preparedPtr = std::make_unique<adiclip::Engine>();
                auto switchedPtr = std::make_unique<adiclip::Engine>();
                auto& prepared = *preparedPtr;
                auto& switched = *switchedPtr;
                auto values = adiclip::defaults();
                values[adiclip::online] = 0;
                values[adiclip::offline] = 2;
                values[adiclip::input] = 6;
                values[adiclip::multi] = four ? 1.f : 0.f;
                prepared.prepare(48000, 256, values, false, 2);
                switched.prepare(48000, 256, values, false, 2);
                juce::AudioBuffer<float> a(2, 256), c(2, 256);
                for (int block = 0; block < 60; ++block)
                {
                    if (block == 10)
                    {
                        values[adiclip::mode] = 2;
                        for (int band = 0; band < 4; ++band)
                            values[adiclip::bandMode + band] = (float)(band + 2);
                    }
                    if (block == 20 || block == 40)
                    {
                        const bool offline = block == 20;
                        prepared.prepare(48000, 256, values, offline, 2);
                        switched.select(values, offline);
                    }
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < 256; ++i)
                            a.setSample(ch, i, .1f + .5f * std::sin((i + block * 256) * .006f));
                    c.makeCopyOf(a);
                    prepared.process(a, values);
                    switched.process(c, values);
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < 256; ++i)
                            check(std::abs(a.getSample(ch, i) - c.getSample(ch, i)) <= 1e-7f,
                                  "quality re-prepare history or gain discontinuity");
                }
            }
        }
        {
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            for (auto test : {std::pair<int, const char *>{adiclip::mix, "12.35"},
                              {adiclip::threshold, "-12.25"},
                              {adiclip::ceiling, "-0.05"}})
            {
                ClipControl control(model, test.first);
                for (auto *child : control.getChildren())
                    if (auto *s = dynamic_cast<juce::Slider *>(child))
                    {
                        const double expected = test.first == adiclip::mix         ? 12.4
                                                : test.first == adiclip::threshold ? -12.2
                                                                                   : 0.;
                        s->setValue(s->valueFromTextFunction(test.second), juce::sendNotificationSync);
                        check(std::abs(model.values()[test.first] - expected) < .0001,
                              "decimal half-up entry");
                        check(s->getTextFromValue(s->getValue())
                                  .contains(adiclip::descriptors()[test.first].unit),
                              "field unit");
                    }
            }
        }
        {
            auto monoPtr = std::make_unique<ClipProcessor>();
            auto& mono = *monoPtr;
            auto l = mono.getBusesLayout();
            l.inputBuses.set(0, juce::AudioChannelSet::mono());
            l.outputBuses.set(0, juce::AudioChannelSet::mono());
            check(mono.setBusesLayout(l), "mono layout");
            mono.prepareToPlay(44100, 128);
            juce::AudioBuffer<float> one(1, 128);
            for (int block = 0; block < 32; ++block)
            {
                for (int i = 0; i < 128; ++i)
                    one.setSample(0, i, .5f * std::sin((i + block * 128) * .2f));
                mono.processBlock(one, midi);
                for (int i = 0; i < 128; ++i)
                    check(std::isfinite(one.getSample(0, i)), "mono finite");
            }
        }
        {
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            ClipControl control(model, adiclip::input);
            ClipSlider *slider = nullptr;
            for (auto *child : control.getChildren())
                if (auto *s = dynamic_cast<ClipSlider *>(child))
                    slider = s;
            check(slider != nullptr, "wheel field");
            model.state.copyState();
            model.undo.clearUndoHistory();
            Gestures gestures;
            model.parameter(adiclip::input).addListener(&gestures);
            for (int notch = 0; notch < 12; ++notch)
            {
                slider->wheelInProgress = true;
                slider->onDragStart();
                slider->setValue(notch + 1, juce::sendNotificationSync);
                slider->onDragEnd();
                slider->wheelInProgress = false;
                juce::Thread::sleep(40);
            }
            check(gestures.starts == 12 && gestures.ends == 12, "wheel gesture balance");
            check(model.undo.undo(), "wheel burst has undo");
            check(std::abs(model.values()[adiclip::input]) < .001f, "whole wheel burst undo");
            model.parameter(adiclip::input).removeListener(&gestures);
        }
        {
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            model.setValue(adiclip::link, 1);
            Gestures gestures;
            model.parameter(adiclip::input).addListener(&gestures);
            model.parameter(adiclip::output).addListener(&gestures);
            {
                ClipControl control(model, adiclip::input);
                juce::Slider *slider = nullptr;
                for (auto *child : control.getChildren())
                    if (auto *s = dynamic_cast<juce::Slider *>(child))
                        slider = s;
                check(slider != nullptr, "gain field exists");
                for (auto text : {"abc", "nan", "", "12 potatoes"})
                    check(slider->valueFromTextFunction(text) == slider->getValue(), "reject invalid entry");
                slider->onDragStart();
                slider->setValue(6, juce::sendNotificationSync);
                check(std::abs(model.values()[adiclip::output] + 6) < .001, "linked output");
            }
            check(gestures.starts == 2 && gestures.ends == 2, "close control balances linked gestures");
            model.parameter(adiclip::input).removeListener(&gestures);
            model.parameter(adiclip::output).removeListener(&gestures);
        }
        {
            for (double rate : {44100., 48000., 88200., 96000., 176400., 192000., 352800., 384000., 705600., 768000.})
            {
                auto history = std::make_unique<adil::DisplayTelemetry>();
                history->prepare(rate);
                history->enable(true);
                check(history->beginBlock(false), "visible waveform starts receiving samples");
                const auto samplesPerBucket = juce::roundToInt(rate * 0.002);
                adil::DisplayFrame frame;
                for (int bucket = 1; bucket <= 4; ++bucket)
                {
                    for (int i = 0; i < samplesPerBucket; ++i)
                        history->add(.75f, .5f, .25f, .125, -15.f, -16.f, -17.f);
                    check(history->pop(frame) && frame.samples == static_cast<unsigned>(samplesPerBucket)
                          && frame.sampleRate == rate
                          && frame.samplePosition == static_cast<unsigned>(bucket * samplesPerBucket),
                          "waveform width in time follows the prepared rate");
                    check(frame.inputPeak == .75f && frame.outputPeak == .5f
                          && std::abs(frame.gainReduction + 20.f * std::log10(.75f)) < .0001f,
                          "waveform levels at the prepared rate");
                }
                // Reopening an editor clears a full physical RMS window without carrying old energy.
                for (int i=0;i<rate*.4;++i) history->add(1,1,0,1.,0,0,0);
                history->enable(false);
                check(!history->beginBlock(false),"closed editor releases telemetry");
                history->enable(true);
                check(history->beginBlock(false),"reopen starts a new history");
                for (int i=0;i<samplesPerBucket;++i) history->add(0,0,0,0.,0,0,0);
                check(history->pop(frame) && frame.rms==-160.f && frame.samplePosition==static_cast<unsigned>(samplesPerBucket),
                      "silent leading bucket after reopen has no stale energy");

                adiclip::Loudness meter;
                meter.prepare(rate);
                juce::AudioBuffer<float> tone(2, 256);
                for (int pos = 0; pos < (int)(rate * 3); pos += 256)
                {
                    const int n = juce::jmin(256, (int)(rate * 3) - pos);
                    for (int i = 0; i < n; ++i)
                        for (int c = 0; c < 2; ++c)
                            tone.setSample(c, i,
                                           (float)(.1 * std::sin(2 * juce::MathConstants<double>::pi * 1000 *
                                                                 (pos + i) / rate)));
                    meter.process(tone.getArrayOfReadPointers(), 2, n);
                }
                check(std::abs(meter.integrated + 20.0f) < .1f, "BS.1770 stereo 1 kHz calibration");
                check(std::abs(meter.momentary - meter.integrated) < .02f,
                      "momentary/integrated steady tone");
                tone.clear();
                meter.reset();
                for (int i=0;i<rate*.6;i+=tone.getNumSamples())
                    meter.process(tone.getArrayOfReadPointers(),2,tone.getNumSamples());
                check(meter.momentary==adiclip::Loudness::silence && meter.integrated==adiclip::Loudness::silence,
                      "meter reset must exclude the previous 400 ms even after rollover");
                const float before = meter.integrated;
                tone.clear();
                for (int i = 0; i < (int)(rate * 3 / 256) + 1; ++i)
                    meter.process(tone.getArrayOfReadPointers(), 2, 256);
                check(meter.momentary < -100, "momentary clears after silence");
                check(std::abs(meter.integrated - before) < .4f, "absolute/relative silence gate");
                meter.reset();
                check(meter.integrated == adiclip::Loudness::silence, "loudness reset");
            }
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            Gestures gestures;
            model.parameter(adiclip::ceiling).addListener(&gestures);
            check(!model.applyLoudnessTarget(), "no target adjustment before a measurement");
            model.integrated = -8.f;
            check(model.applyLoudnessTarget(), "target adjustment");
            check(std::abs(model.values()[adiclip::ceiling] + 6.f) < .001f, "-14 LUFS default target");
            check(gestures.starts == 1 && gestures.ends == 1, "target gesture balanced");
            model.state.copyState();
            check(model.undo.undo(), "target undo available");
            check(std::abs(model.values()[adiclip::ceiling]) < .001f, "target undo restores ceiling");
            model.parameter(adiclip::ceiling).removeListener(&gestures);
        }
        for(int mode=0;mode<8;++mode) for(int bands=0;bands<2;++bands)
        {
            auto baselinePtr = std::make_unique<ClipProcessor>();
            auto observedPtr = std::make_unique<ClipProcessor>();
            auto& baseline = *baselinePtr;
            auto& observed = *observedPtr;
            for(auto* processor:{&baseline,&observed})
            {
                processor->setValue(adiclip::mode,float(mode));processor->setValue(adiclip::multi,float(bands));
                processor->prepareToPlay(48000,256);
            }
            observed.displayTelemetry->enable(true);
            juce::AudioBuffer<float> a(2,256),b(2,256);juce::MidiBuffer midi;
            int frames=0;
            for(int block=0;block<80;++block)
            {
                for(int ch=0;ch<2;++ch)for(int i=0;i<256;++i)a.setSample(ch,i,1.5f*std::sin(float(block*256+i)*(.05f+.01f*ch)));
                b.makeCopyOf(a);baseline.processBlock(a,midi);observed.processBlock(b,midi);
                for(int ch=0;ch<2;++ch)check(std::memcmp(a.getReadPointer(ch),b.getReadPointer(ch),256*sizeof(float))==0,"waveform feed changes audio");
                adil::DisplayFrame f;while(observed.displayTelemetry->pop(f)){check(std::isfinite(f.rms),"waveform RMS finite");++frames;}
            }
            check(frames>180,"high resolution waveform frames available");
            observed.displayMode=3;observed.displayScale=4;juce::MemoryBlock state;observed.getStateInformation(state);baseline.setStateInformation(state.getData(),int(state.getSize()));
            check(baseline.displayMode==3 && baseline.displayScale==4,"waveform preferences restore");
        }
        {
            // Suite basics: Ctrl/Cmd+Z (lowercase/uppercase) + Shift+Z, Ctrl/Cmd+click knob reset,
            // stopped peak readout click reset, and A/B persistence across close/reopen & state save/restore.
            auto modelPtr = std::make_unique<ClipProcessor>();
            auto& model = *modelPtr;
            model.prepareToPlay(48000, 256);
            auto editor = std::unique_ptr<juce::AudioProcessorEditor>(model.createEditor());
            check(editor->getWantsKeyboardFocus(), "ADI-Clip editor wants keyboard focus");
            editor->setSize(1080, 720);
            auto* inputControl = dynamic_cast<ClipControl*>(editor->getChildComponent(adiclip::input));
            ClipSlider* inputSlider = nullptr;
            for (auto* child : inputControl->getChildren())
                if (auto* s = dynamic_cast<ClipSlider*>(child)) inputSlider = s;
            check(inputSlider != nullptr, "ADI-Clip input slider exists");
            model.state.copyState();
            model.undo.clearUndoHistory();
            inputSlider->onDragStart();
            inputSlider->setValue(6.0, juce::sendNotificationSync);
            inputSlider->onDragEnd();
            check(std::abs(model.values()[adiclip::input] - 6.f) < .001f, "ADI-Clip input edited");
            check(editor->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0))
                  && std::abs(model.values()[adiclip::input]) < .001f,
                  "ADI-Clip Ctrl/Cmd+z undoes edit");
            check(editor->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0))
                  && std::abs(model.values()[adiclip::input] - 6.f) < .001f,
                  "ADI-Clip Ctrl/Cmd+Shift+z redoes edit");
            const auto now = juce::Time::getCurrentTime();
            const auto centre = inputSlider->getLocalBounds().getCentre().toFloat();
            Gestures resetGestures;
            model.parameter(adiclip::input).addListener(&resetGestures);
            inputSlider->mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), centre,
                juce::ModifierKeys(juce::ModifierKeys::commandModifier | juce::ModifierKeys::leftButtonModifier),
                1.f, 0.f, 0.f, 0.f, 0.f, inputSlider, inputSlider, now, centre, now, 1, false));
            inputSlider->mouseUp(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), centre,
                juce::ModifierKeys(juce::ModifierKeys::commandModifier),
                1.f, 0.f, 0.f, 0.f, 0.f, inputSlider, inputSlider, now, centre, now, 1, false));
            model.parameter(adiclip::input).removeListener(&resetGestures);
            check(std::abs(model.values()[adiclip::input]) < .001f
                  && resetGestures.starts == 1 && resetGestures.ends == 1,
                  "ADI-Clip Ctrl/Cmd+click resets knob to default with balanced host gesture");

            // Clicking meter peak readout resets peakHold immediately even while stopped.
            juce::AudioBuffer<float> hot(2, 256);
            juce::MidiBuffer midiEvents;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < 256; ++i)
                    hot.setSample(c, i, .75f * std::sin(float(i) * .1f));
            model.processBlock(hot, midiEvents);
            check(model.peakHold[0].load() > .5f, "ADI-Clip peak hold populated");
            const juce::Point<float> peakClick(float(editor->getWidth() - 100), 86.f);
            editor->mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), peakClick,
                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                1.f, 0.f, 0.f, 0.f, 0.f, editor.get(), editor.get(), now, peakClick, now, 1, false));
            check(model.peakHold[0].load() == 0.f && model.peakHold[1].load() == 0.f,
                  "ADI-Clip clicking peak readout resets held peak immediately while stopped");

            // A/B slots persist across editor close/reopen and state save/restore.
            model.setValue(adiclip::input, 4.f);
            model.comparison(true);
            model.setValue(adiclip::input, 8.f);
            editor.reset();
            editor.reset(model.createEditor());
            check(model.comparisonB() && std::abs(model.values()[adiclip::input] - 8.f) < .001f,
                  "ADI-Clip active slot B survives editor close/reopen");
            juce::MemoryBlock saved;
            model.getStateInformation(saved);
            auto restoredPtr = std::make_unique<ClipProcessor>();
            auto& restored = *restoredPtr;
            check(restored.restoreState(saved.getData(), static_cast<int>(saved.getSize())),
                  "ADI-Clip state with A/B restores");
            check(restored.comparisonB() && std::abs(restored.values()[adiclip::input] - 8.f) < .001f,
                  "ADI-Clip restored state retains slot B");
            restored.comparison(false);
            check(std::abs(restored.values()[adiclip::input] - 4.f) < .001f,
                  "ADI-Clip restored state retains slot A");

            // Undo/Redo after A/B switch restores active slot and preserves Slot B.
            model.comparison(false);
            model.comparison(true);
            check(model.comparisonB() && std::abs(model.values()[adiclip::input] - 8.f) < .001f,
                  "ADI-Clip switched A->B before Undo");
            check(model.undo.undo(), "ADI-Clip undoes A/B switch");
            check(!model.comparisonB() && std::abs(model.values()[adiclip::input] - 4.f) < .001f,
                  "ADI-Clip Undo after A->B restores active slot A and its value");
            model.comparison(true);
            check(model.comparisonB() && std::abs(model.values()[adiclip::input] - 8.f) < .001f,
                  "ADI-Clip Slot B value survives Undo after A->B");
            check(model.undo.undo() && !model.comparisonB() && model.undo.redo()
                  && model.comparisonB() && std::abs(model.values()[adiclip::input] - 8.f) < .001f,
                  "ADI-Clip Redo restores slot B and its value");
        }
        std::cout << "Audio/latency/state, mono, loudness/target, invalid entry, linked gestures, "
                     "suite basics and peer-free component bounds passed\n";
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
