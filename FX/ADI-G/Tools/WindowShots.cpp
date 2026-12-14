// Draws the plug-in window off-screen (no window is shown) and writes PNG pictures of it.
//
//     ADIGWindowShots <output folder> [scale]
//
// One picture per state listed in shots() below; the scale (default 1) multiplies the window's
// pixel size.
#include "../Source/Editor.h"
#include <cmath>
#include <functional>
#include <iostream>

namespace adig
{
struct WindowShotsAccess
{
    static void sync(Editor& e) { e.syncToParameters(); }
    static void openLevelPanel(Editor& e, int which) { e.togglePanel(which); }
    static void midiLearn(Editor& e) { e.toggleMidiLearn(); }
    static void arm(Editor& e, Control id) { e.armLearn(id); }
    // Types a value the user's way: double-click opens the entry, the text is typed, Return.
    static void type(Editor& e, juce::Component& near, Control id, const juce::String& text)
    {
        e.typeValue(near, id);
        e.entry->setText(text, false);
        e.entry->onReturnKey();
    }
};
} // namespace adig

namespace
{
using namespace adig;
void set(Processor& p, Control id, float physical)
{
    auto* q = p.state.getParameter(ids[id]);
    q->setValueNotifyingHost(q->convertTo0to1(physical));
}

// A made-up drum loop in the display history: a hit every half second, gated below -40 dB; the
// newest column is 50 ms after a hit.
void fakeLevels(Processor& p)
{
    for (unsigned i = 0; i < Processor::columns; ++i)
    {
        const double t = 6.0 * i / Processor::columns;
        const double phase = std::fmod(t + .06, .5), envelope = std::exp(-phase / .09);
        const double ripple = .75 + .25 * std::sin(37.0 * t) * std::sin(11.0 * t);
        const float in = static_cast<float>(.7 * envelope * ripple + .004);
        const float gain = envelope > .03 ? 1.f : .003f;
        auto& c = p.history[i];
        c.in = in;
        c.out = in * gain;
        c.inputL = in;
        c.inputR = in * .9f;
        c.outputL = in * gain;
        c.outputR = in * gain * .9f;
        c.key = in * .5f;
        c.gainMin = gain;
        c.gainMax = gain;
    }
    p.published.store(Processor::columns);
}

// Assigns a MIDI controller the way a user does: arm the control, then a controller message
// arrives at the plug-in.
void learnController(Processor& p, Control id, int cc)
{
    p.armMidiLearn(id);
    juce::AudioBuffer<float> audio(std::max(1, std::max(p.getTotalNumInputChannels(), p.getTotalNumOutputChannels())), 256);
    audio.clear();
    juce::MidiBuffer m;
    m.addEvent(juce::MidiMessage::controllerEvent(1, cc, 64), 0);
    p.processBlock(audio, m);
    // The controller moved the control; put it back for the picture.
    auto* q = p.state.getParameter(ids[id]);
    q->setValueNotifyingHost(q->getDefaultValue());
}

struct Shot
{
    const char* name;
    std::function<void(Processor&)> setup;
    std::function<void(Editor&)> after;
};

std::vector<Shot> shots()
{
    std::vector<Shot> list{
        {"01-default", [](Processor&) {}, {}},
        {"02-expert-open", [](Processor& p) { set(p, expert, 1); }, {}},
        {"03-expert-ext-ducking",
         [](Processor& p)
         {
             set(p, expert, 1);
             set(p, external, 1);
             set(p, style, 5);
         },
         {}},
    };
    const char* const styleNames[]{"classic", "clean", "vocal", "guitar", "upward", "ducking"};
    for (int s = 0; s < 6; ++s)
    {
        static std::array<std::string, 6> names;
        names[static_cast<std::size_t>(s)] = "1" + std::to_string(s) + "-style-" + styleNames[s];
        list.push_back({names[static_cast<std::size_t>(s)].c_str(), [s](Processor& p) { set(p, style, static_cast<float>(s)); }, {}});
    }
    list.push_back({"20-playing-made-up-levels", [](Processor& p) { fakeLevels(p); }, {}});
    list.push_back({"21-expert-playing-ext-filters",
                    [](Processor& p)
                    {
                        set(p, expert, 1);
                        set(p, external, 1);
                        set(p, highPass, 120);
                        set(p, lowPass, 6000);
                        set(p, listen, 1);
                        set(p, keyMixL, -1);
                        set(p, keyMixR, 1);
                        set(p, dry, .5f);
                        set(p, aheadOn, 1);
                        set(p, ahead, 5);
                        fakeLevels(p);
                    },
                    {}});
    list.push_back({"22-input-level-popup", [](Processor& p) { set(p, input, .5f); },
                    [](Editor& e) { WindowShotsAccess::openLevelPanel(e, 0); }});
    list.push_back({"23-output-level-popup-expert", [](Processor& p) { set(p, expert, 1); },
                    [](Editor& e) { WindowShotsAccess::openLevelPanel(e, 1); }});
    list.push_back({"24-midi-learn",
                    [](Processor& p)
                    {
                        set(p, midi, 1);
                        learnController(p, threshold, 21);
                        learnController(p, attack, 22);
                        learnController(p, quality, 23);
                    },
                    [](Editor& e)
                    {
                        WindowShotsAccess::midiLearn(e);
                        WindowShotsAccess::arm(e, release);
                    }});
    list.push_back({"26-midi-learn-expert",
                    [](Processor& p)
                    {
                        set(p, midi, 1);
                        set(p, expert, 1);
                        learnController(p, threshold, 21);
                        learnController(p, highPass, 24);
                        learnController(p, lowPass, 25);
                        learnController(p, external, 26);
                        learnController(p, keyMixL, 27);
                    },
                    [](Editor& e) { WindowShotsAccess::midiLearn(e); }});
    list.push_back({"25-bypassed-display-off",
                    [](Processor& p)
                    {
                        set(p, bypass, 1);
                        set(p, display, 0);
                        set(p, quality, 2);
                        set(p, midSide, 1);
                    },
                    {}});
    return list;
}
juce::Component* findById(juce::Component& c, const juce::String& id)
{
    if (c.getComponentID() == id) return &c;
    for (auto* child : c.getChildren())
        if (auto* found = findById(*child, id)) return found;
    return nullptr;
}

// Drives the knobs with made-up mouse events (nothing is shown) and checks the gestures: drag,
// Shift for fine steps, Alt to move the paired control, turning by the pointer.
int gestureChecks()
{
    Processor p;
    p.prepareToPlay(44100, 512);
    set(p, expert, 1);
    std::unique_ptr<juce::AudioProcessorEditor> base(p.createEditor());
    auto& editor = dynamic_cast<Editor&>(*base);
    WindowShotsAccess::sync(editor);
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    auto value = [&](Control id) { return p.state.getParameter(ids[id])->getValue(); };
    auto drag = [&](Control id, juce::Point<float> from, juce::Point<float> to, juce::ModifierKeys mods)
    {
        auto* c = findById(editor, ids[id]);
        if (c == nullptr) return false;
        const auto now = juce::Time::getCurrentTime();
        const auto down = mods.withFlags(juce::ModifierKeys::leftButtonModifier);
        auto event = [&](juce::Point<float> at, bool dragged)
        {
            return juce::MouseEvent(source, at, down, 1.f, 0.f, 0.f, 0.f, 0.f, c, c, now, from, now, 1, dragged);
        };
        c->mouseDown(event(from, false));
        const auto middle = from + (to - from) * .5f;
        c->mouseDrag(event(middle, true));
        c->mouseDrag(event(to, true));
        c->mouseUp(juce::MouseEvent(source, to, mods, 1.f, 0.f, 0.f, 0.f, 0.f, c, c, now, from, now, 1, true));
        return true;
    };
    int failures = 0;
    auto expect = [&](const char* what, float got, float want)
    {
        const bool ok = std::abs(got - want) < .004f;
        std::cout << (ok ? "ok    " : "WRONG ") << what << ": " << got << " (want " << want << ")\n";
        failures += ok ? 0 : 1;
    };
    auto centreOf = [&](Control id)
    {
        auto* c = findById(editor, ids[id]);
        return c->getLocalBounds().toFloat().getCentre();
    };
    // Plain up-drag of 50 pixels from the knob's centre: a fifth of the range.
    set(p, range, 0);
    auto c = centreOf(range);
    drag(range, c, c.translated(0, -50), {});
    expect("range, drag up 50 px", value(range), .2f);
    set(p, range, 0);
    drag(range, c, c.translated(0, -50), juce::ModifierKeys::shiftModifier);
    expect("range, Shift-drag up 50 px", value(range), .02f);
    // Alt links the pairs; the partner moves the opposite way.
    set(p, keyMixL, 0);
    set(p, keyMixR, 0);
    const float mixL = value(keyMixL), mixR = value(keyMixR);
    c = centreOf(keyMixL);
    drag(keyMixL, c, c.translated(0, -25), juce::ModifierKeys::altModifier);
    expect("left MIX, Alt-drag up 25 px", value(keyMixL), mixL + .1f);
    expect("right MIX moved the opposite way", value(keyMixR), mixR - .1f);
    const float wp = value(wetPan), dp = value(dryPan);
    c = centreOf(wetPan);
    drag(wetPan, c, c.translated(0, 25), juce::ModifierKeys::altModifier);
    expect("WET pan, Alt-drag down 25 px", value(wetPan), wp - .1f);
    expect("DRY pan moved the opposite way", value(dryPan), dp + .1f);
    const float in0 = value(input), out0 = value(output);
    c = centreOf(input);
    drag(input, c, c.translated(0, -25), juce::ModifierKeys::altModifier);
    expect("In level, Alt-drag up 25 px", value(input), in0 + .1f);
    expect("Out level moved the opposite way", value(output), out0 - .1f);
    // Look-ahead off: the dial is dimmed but still turns.
    set(p, aheadOn, 0);
    WindowShotsAccess::sync(editor);
    set(p, ahead, 0);
    c = centreOf(ahead);
    drag(ahead, c, c.translated(0, -50), {});
    expect("LOOKAHEAD turns while look-ahead is off", value(ahead), .2f);
    // Typed values.
    auto* near = findById(editor, ids[threshold]);
    auto typed = [&](Control id, const char* text) { WindowShotsAccess::type(editor, *near, id, text); };
    auto physical = [&](Control id) { auto* q = p.state.getParameter(ids[id]); return q->convertFrom0to1(q->getValue()); };
    typed(threshold, "50%");
    expect("THRESHOLD typed 50% (position)", value(threshold), .5f);
    typed(input, "2x");
    expect("In level typed 2x (dB)", juce::Decibels::gainToDecibels(physical(input)), 6.0206f);
    typed(keyLevelL, "0.5x");
    expect("left GAIN typed 0.5x (dB)", physical(keyLevelL), -6.0206f);
    typed(highPass, "A4");
    expect("key high pass typed A4 (Hz / 100)", physical(highPass) / 100.f, 4.4f);
    typed(lowPass, "C#3+13");
    expect("key low pass typed C#3+13 (Hz / 100)", physical(lowPass) / 100.f, 1.38591f * 1.00754f);
    typed(lowPass, "1k");
    expect("key low pass typed 1k (Hz / 100)", physical(lowPass) / 100.f, 10.f);
    typed(attack, "250 ms");
    expect("ATTACK typed 250 ms (ms / 100)", physical(attack) / 100.f, 2.5f);
    // Without Alt the pair stays apart.
    const float before = value(keyMixR);
    c = centreOf(keyMixL);
    drag(keyMixL, c, c.translated(0, -25), {});
    expect("right MIX stays without Alt", value(keyMixR), before);
    // Turning by the pointer: grab the pointer at the knob's edge and turn it 0.3 rad; at twice the
    // distance the same turn moves half as much.
    auto turn = [&](Control id, float distanceFactor)
    {
        auto* k = dynamic_cast<juce::Slider*>(findById(editor, ids[id]));
        const auto centre = k->getLocalBounds().toFloat().getCentre();
        const float r = static_cast<float>(std::min(k->getWidth(), k->getHeight())) * .5f * distanceFactor;
        const auto& rotary = k->getRotaryParameters();
        const float a = rotary.startAngleRadians +
                        (rotary.endAngleRadians - rotary.startAngleRadians) * static_cast<float>(k->valueToProportionOfLength(k->getValue()));
        auto at = [&](float angle) { return centre + juce::Point<float>(std::sin(angle) * r, -std::cos(angle) * r); };
        drag(id, at(a), at(a + .3f), {});
        return .3f / (rotary.endAngleRadians - rotary.startAngleRadians);
    };
    set(p, range, 50);
    float start = value(range), step = turn(range, 1.f);
    expect("range, turned by its pointer 0.3 rad", value(range), start + step);
    start = value(range);
    step = turn(range, 2.f);
    expect("range, same turn at twice the distance", value(range), start + .5f * step);
    base.reset();
    p.releaseResources();
    return failures;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: ADIGWindowShots <output folder> [scale]\n";
        return 2;
    }
    const juce::ScopedJuceInitialiser_GUI juceEnvironment;
    const juce::File folder(juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(argv[1])));
    const float scale = argc > 2 ? static_cast<float>(std::atof(argv[2])) : 1.f;
    if (!folder.createDirectory())
    {
        std::cerr << "cannot create " << folder.getFullPathName() << '\n';
        return 1;
    }
    int failures = 0;
    for (const auto& shot : shots())
    {
        Processor processor;
        processor.prepareToPlay(44100, 512);
        shot.setup(processor);
        std::unique_ptr<juce::AudioProcessorEditor> base(processor.createEditor());
        auto& editor = dynamic_cast<Editor&>(*base);
        WindowShotsAccess::sync(editor);
        if (shot.after) shot.after(editor);
        const auto image = editor.createComponentSnapshot(editor.getLocalBounds(), true, scale);
        const auto file = folder.getChildFile(juce::String(shot.name) + ".png");
        file.deleteFile();
        bool ok = false;
        {
            juce::FileOutputStream out(file);
            ok = out.openedOk() && juce::PNGImageFormat().writeImageToStream(image, out);
        }
        std::cout << (ok ? "wrote " : "FAILED ") << file.getFileName() << "  " << editor.getWidth() << " x "
                  << editor.getHeight() << '\n';
        failures += ok ? 0 : 1;
        base.reset();
        processor.releaseResources();
    }
    failures += gestureChecks();
    return failures == 0 ? 0 : 1;
}
