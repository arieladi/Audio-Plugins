#include "../../../Shared/PresetBar.h"
#include "../Source/Processor.h"
#include "../Source/Layout.h"
#include "../Source/ScopeWaveAssets.h"
#include "../Source/SpectrumDisplay.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <iostream>
#include <memory>
#include <thread>

namespace {
using namespace adi;
using namespace adi::view;

bool check(bool ok, const char* message) {
    if (!ok) std::cerr << "FAIL: " << message << '\n';
    return ok;
}

juce::MemoryBlock stateBytesFor(const juce::ValueTree& tree) {
    juce::MemoryBlock bytes;
    saveWaveDocument(tree, bytes);
    return bytes;
}

PresetBar* findPresetBar(juce::Component& root) {
    for (int i = 0; i < root.getNumChildComponents(); ++i)
        if (auto* bar = dynamic_cast<PresetBar*>(root.getChildComponent(i)))
            return bar;
    return nullptr;
}

juce::TextButton* findButtonByText(juce::Component& root, const juce::String& label) {
    for (int i = 0; i < root.getNumChildComponents(); ++i)
        if (auto* button = dynamic_cast<juce::TextButton*>(root.getChildComponent(i)))
            if (button->getButtonText() == label)
                return button;
    return nullptr;
}

bool clickButton(juce::TextButton* button) {
    if (button == nullptr || !button->isEnabled() || !button->onClick) return false;
    button->onClick();
    return true;
}

bool findMenuItem(const juce::PopupMenu& menu, const juce::String& text, bool& enabledOut, bool& tickedOut) {
    juce::PopupMenu::MenuItemIterator it(menu);
    while (it.next()) {
        const auto& item = it.getItem();
        if (item.text == text) {
            enabledOut = item.isEnabled;
            tickedOut = item.isTicked;
            return true;
        }
    }
    return false;
}

bool testStorageAndValidation() {
    bool ok = true;

    // Default folder lives in user's Documents under suite name "ADI", one folder per plug-in.
    const auto docs = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    const auto viewDir = PresetStore::defaultDirectory("ADI-View");
    const auto otherDir = PresetStore::defaultDirectory("ADI-Q");
    ok &= check(viewDir == docs.getChildFile("ADI").getChildFile("ADI-View").getChildFile("Presets"),
                "defaultDirectory should place ADI-View presets under Documents/ADI/ADI-View/Presets");
    ok &= check(otherDir == docs.getChildFile("ADI").getChildFile("ADI-Q").getChildFile("Presets") && otherDir != viewDir,
                "defaultDirectory should create one folder per plug-in under Documents/ADI");

    // Name validation rejects traversal, separators, empty, and control characters.
    ok &= check(PresetStore::isValidName("Warm Mix"), "valid preset name rejected");
    ok &= check(!PresetStore::isValidName(""), "empty preset name accepted");
    ok &= check(!PresetStore::isValidName("   "), "whitespace preset name accepted");
    ok &= check(!PresetStore::isValidName("../escape"), "path traversal preset name accepted");
    ok &= check(!PresetStore::isValidName("sub/name"), "slash in preset name accepted");
    ok &= check(!PresetStore::isValidName("sub\\name"), "backslash in preset name accepted");
    ok &= check(!PresetStore::isValidName("bad\nname"), "control character in preset name accepted");

    // Plain state file round-trip in isolated temp directory.
    auto tempDir = juce::File::createTempFile("adiview-preset-store");
    if (!check(tempDir.createDirectory().wasOk(), "create temp preset store dir")) return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};

    auto processor = std::make_unique<Processor>(false, tempDir.getChildFile("no-startup.adiview"));
    juce::MemoryBlock state;
    processor->getStateInformation(state);
    const auto target = PresetStore::fileForName(tempDir, "Studio Check");
    ok &= check(target.getParentDirectory() == tempDir && target.hasFileExtension(".adipreset"),
                "fileForName produced unexpected path or extension");
    ok &= check(PresetStore::save(target, state).wasOk(), "PresetStore::save failed");
    ok &= check(target.existsAsFile(), "PresetStore::save did not create plain file on disk");

    // Ignored non-preset file must not appear in list.
    tempDir.getChildFile("readme.txt").replaceWithText("ignore me");
    const auto listed = PresetStore::list(tempDir);
    ok &= check(listed.size() == 1 && listed.front() == target, "PresetStore::list did not list only preset files");

    juce::MemoryBlock loaded;
    ok &= check(PresetStore::load(target, loaded).wasOk() && loaded == state,
                "PresetStore::load did not return exact saved state bytes");

    auto restored = std::make_unique<Processor>(false, tempDir.getChildFile("no-startup.adiview"));
    ok &= check(restored->restoreState(loaded.getData(), static_cast<int>(loaded.getSize())),
                "Saved preset file could not be restored via plug-in's existing state reader");

    // Delete refuses files outside preset directory, succeeds inside.
    auto outside = juce::File::createTempFile("adiview-outside-preset");
    outside.replaceWithText("keep");
    const juce::ScopeGuard removeOutside{[&] { outside.deleteFile(); }};
    ok &= check(PresetStore::remove(outside, tempDir).failed() && outside.existsAsFile(),
                "PresetStore::remove must refuse files outside preset directory");
    ok &= check(PresetStore::remove(target, tempDir).wasOk() && !target.existsAsFile(),
                "PresetStore::remove failed to delete user preset");

    return ok;
}

bool testMenuSaveSaveAsDeleteAndStepping() {
    bool ok = true;
    auto tempDir = juce::File::createTempFile("adiview-preset-bar");
    if (!check(tempDir.createDirectory().wasOk(), "create temp preset bar dir")) return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};

    // Simple synthetic plug-in state (plain UTF-8 text) to verify Shared/PresetBar works generically for any plug-in.
    juce::String currentState = "gain=0.0;tilt=0.0";
    std::uint64_t revision = 1;
    PresetSession session;

    auto makeBytes = [](const juce::String& s) {
        juce::MemoryBlock b;
        b.append(s.toRawUTF8(), s.getNumBytesAsUTF8());
        return b;
    };

    PresetBar bar;
    bar.setSize(220, 30);
    bar.configure({
        "TestPlugin",
        tempDir,
        ".adipreset",
        PresetStore::defaultMaxFileBytes,
        &session,
        {
            { "Default", [&] { return makeBytes("gain=0.0;tilt=0.0"); } },
            { "Bright", [&] { return makeBytes("gain=0.0;tilt=3.0"); } },
        },
        [&] { return makeBytes(currentState); },
        [&](const juce::MemoryBlock& b) {
            const auto text = juce::String::fromUTF8(static_cast<const char*>(b.getData()), static_cast<int>(b.getSize()));
            if (!text.startsWith("gain=")) return false;
            currentState = text;
            ++revision;
            return true;
        },
        {},
        [&] { return revision; }
    });

    auto* prevArrow = findButtonByText(bar, "<");
    auto* nextArrow = findButtonByText(bar, ">");
    auto* nameButton = findButtonByText(bar, "Default");
    ok &= check(prevArrow != nullptr && nextArrow != nullptr && nameButton != nullptr,
                "PresetBar should render '<', preset name, and '>' buttons");

    // Starts cleanly on factory Default with no dirty mark.
    ok &= check(bar.activeName() == "Default" && !bar.activeIsUser() && !bar.isDirty() && bar.displayText() == "Default",
                "PresetBar should start clean on matching factory Default preset");

    // Factory preset menu has Save and Delete disabled, Save As enabled, and lists factory presets.
    {
        const auto menu = bar.buildMenu();
        bool enabled = false, ticked = false;
        ok &= check(findMenuItem(menu, "Default", enabled, ticked) && enabled && ticked,
                    "Menu should list and tick active Default preset");
        ok &= check(findMenuItem(menu, "Bright", enabled, ticked) && enabled && !ticked,
                    "Menu should list second factory preset");
        ok &= check(findMenuItem(menu, "Save", enabled, ticked) && !enabled,
                    "Save must be disabled on a factory preset");
        ok &= check(findMenuItem(menu, "Save As...", enabled, ticked) && enabled,
                    "Save As... must be enabled on a factory preset");
        ok &= check(findMenuItem(menu, "Delete", enabled, ticked) && !enabled,
                    "Delete must be disabled on a factory preset");
        ok &= check(bar.saveCurrent().failed(), "saveCurrent must refuse overwriting a factory preset");
        ok &= check(bar.deleteActive().failed(), "deleteActive must refuse deleting a factory preset");
    }

    // Unsaved changes mark appears on edit and clears when reverted.
    currentState = "gain=-2.0;tilt=1.5";
    ++revision;
    bar.sync();
    ok &= check(bar.isDirty() && bar.displayText() == "Default *",
                "Editing state should set dirty mark on preset name");
    ok &= check(nameButton != nullptr && nameButton->getButtonText() == "Default *",
                "Visible name button should display unsaved mark");

    currentState = "gain=0.0;tilt=0.0";
    ++revision;
    bar.sync();
    ok &= check(!bar.isDirty() && bar.displayText() == "Default",
                "Reverting state to baseline should clear dirty mark");
    ok &= check(nameButton != nullptr && nameButton->getButtonText() == "Default",
                "Visible name button should clear unsaved mark when reverted");

    // Save As creates user preset, selects it, clears dirty, and enables Save + Delete.
    currentState = "gain=-3.0;tilt=2.0";
    ++revision;
    bar.sync();
    ok &= check(bar.saveAs("Vocal Air").wasOk(), "saveAs failed");
    ok &= check(bar.activeName() == "Vocal Air" && bar.activeIsUser() && !bar.isDirty() && bar.displayText() == "Vocal Air",
                "After saveAs, new user preset should be active and clean");
    ok &= check(PresetStore::fileForName(tempDir, "Vocal Air").existsAsFile(),
                "saveAs did not write user preset file");
    {
        const auto menu = bar.buildMenu();
        bool enabled = false, ticked = false;
        ok &= check(findMenuItem(menu, "Vocal Air", enabled, ticked) && enabled && ticked,
                    "Saved user preset should appear ticked in menu");
        ok &= check(findMenuItem(menu, "Save", enabled, ticked) && enabled,
                    "Save should be enabled on a user preset");
        ok &= check(findMenuItem(menu, "Delete", enabled, ticked) && enabled,
                    "Delete should be enabled on a user preset");
    }

    // Edit user preset -> dirty -> Save overwrites file and clears dirty.
    currentState = "gain=-1.0;tilt=4.5";
    ++revision;
    bar.sync();
    ok &= check(bar.isDirty() && bar.displayText() == "Vocal Air *",
                "Editing user preset should show unsaved mark");
    ok &= check(bar.saveCurrent().wasOk(), "saveCurrent failed on active user preset");
    ok &= check(!bar.isDirty() && bar.displayText() == "Vocal Air",
                "saveCurrent should clear unsaved mark");

    // Previous and next arrow buttons step through [Default, Bright, Vocal Air] and wrap cleanly.
    ok &= check(bar.presetCount() == 3, "Expected 2 factory + 1 user preset");
    ok &= check(clickButton(nextArrow) && bar.activeName() == "Default" && currentState == "gain=0.0;tilt=0.0" && !bar.isDirty(),
                "Clicking '>' from last preset should wrap to first preset");
    ok &= check(clickButton(nextArrow) && bar.activeName() == "Bright" && currentState == "gain=0.0;tilt=3.0" && !bar.isDirty(),
                "Clicking '>' should advance to Bright");
    ok &= check(clickButton(nextArrow) && bar.activeName() == "Vocal Air" && currentState == "gain=-1.0;tilt=4.5" && !bar.isDirty(),
                "Clicking '>' should advance to updated user preset Vocal Air");
    ok &= check(clickButton(prevArrow) && bar.activeName() == "Bright" && currentState == "gain=0.0;tilt=3.0",
                "Clicking '<' should step back to Bright");
    ok &= check(clickButton(prevArrow) && bar.activeName() == "Default",
                "Clicking '<' should step back to Default");
    ok &= check(clickButton(prevArrow) && bar.activeName() == "Vocal Air",
                "Clicking '<' from first preset should wrap to last preset");

    // Delete removes user preset file only, leaves current state untouched, and disables Save/Delete.
    ok &= check(bar.deleteActive().wasOk(), "deleteActive failed on user preset");
    ok &= check(!PresetStore::fileForName(tempDir, "Vocal Air").existsAsFile(),
                "deleteActive did not remove user preset file from disk");
    ok &= check(currentState == "gain=-1.0;tilt=4.5",
                "deleteActive must not alter current plug-in state");
    ok &= check(!bar.activeIsUser() && bar.isDirty(),
                "After deleting active user preset, unsaved state should be marked dirty and non-user");

    // Corrupt preset file fails cleanly without altering live state.
    const auto corruptFile = PresetStore::fileForName(tempDir, "Broken");
    corruptFile.replaceWithText("NOT_A_VALID_STATE");
    bar.refresh();
    int brokenIdx = -1;
    for (int i = 0; i < bar.presetCount(); ++i)
        if (bar.entries()[static_cast<std::size_t>(i)].name == "Broken") brokenIdx = i;
    ok &= check(brokenIdx >= 0 && !bar.loadPreset(brokenIdx) && currentState == "gain=-1.0;tilt=4.5",
                "Loading a corrupt preset must fail without altering current state");

    // CheckedStateProcessor adoption helper provides 1-step Undo/Redo in a few lines for any suite plug-in.
    struct MinimalSuiteProcessor final : CheckedStateProcessor {
        juce::String payload { "mode=A" };
        PresetSession suiteSession;
        juce::UndoManager undo;
        const juce::String getName() const override { return "SuiteSample"; }
        void prepareToPlay(double, int) override {}
        void releaseResources() override {}
        void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        double getTailLengthSeconds() const override { return 0.0; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram(int) override {}
        const juce::String getProgramName(int) override { return {}; }
        void changeProgramName(int, const juce::String&) override {}
        void getStateInformation(juce::MemoryBlock& out) override {
            out.reset();
            out.append(payload.toRawUTF8(), payload.getNumBytesAsUTF8());
        }
        bool restoreState(const void* data, int size) override {
            const auto text = juce::String::fromUTF8(static_cast<const char*>(data), size);
            if (!text.startsWith("mode=")) return false;
            payload = text;
            return true;
        }
    };
    auto suiteDir = tempDir.getChildFile("suite-sample");
    suiteDir.createDirectory();
    MinimalSuiteProcessor suiteProc;
    PresetBar suiteBar;
    suiteBar.configure(PresetBar::Config::forProcessor(
        suiteProc,
        suiteProc.suiteSession,
        &suiteProc.undo,
        {
            { "Default", [&] { return makeBytes("mode=A"); } },
            { "Warm", [&] { return makeBytes("mode=B"); } }
        },
        suiteDir));
    ok &= check(suiteBar.activeName() == "Default" && !suiteBar.isDirty(),
                "forProcessor should start cleanly on matching factory Default");
    ok &= check(suiteBar.stepNext() && suiteProc.payload == "mode=B" && suiteBar.activeName() == "Warm",
                "forProcessor should load next preset");
    ok &= check(suiteProc.undo.canUndo() && suiteProc.undo.undo(),
                "forProcessor preset load must be undoable in one step");
    suiteBar.sync(true);
    ok &= check(suiteProc.payload == "mode=A" && suiteBar.activeName() == "Default" && !suiteBar.isDirty(),
                "Single Undo with forProcessor must restore prior state and preset session");
    ok &= check(suiteProc.undo.redo(), "Single Redo with forProcessor failed");
    suiteBar.sync(true);
    ok &= check(suiteProc.payload == "mode=B" && suiteBar.activeName() == "Warm" && !suiteBar.isDirty(),
                "Single Redo with forProcessor must restore loaded state and preset session");

    // PresetSessionUndoAction works with JUCE UndoManager in one undo/redo step.
    juce::UndoManager undoManager;
    PresetSession tracked { "Default", {}, makeBytes("a"), true };
    const PresetSession before = tracked;
    const PresetSession after { "Bright", {}, makeBytes("b"), true };
    undoManager.beginNewTransaction("Load preset");
    undoManager.perform(new PresetSessionUndoAction(tracked, before, after));
    ok &= check(tracked == after, "PresetSessionUndoAction::perform did not apply target session");
    ok &= check(undoManager.undo() && tracked == before, "PresetSessionUndoAction::undo did not restore prior session");
    ok &= check(undoManager.redo() && tracked == after, "PresetSessionUndoAction::redo did not reapply session");

    return ok;
}

bool testAdiViewAdoptionUndoAndOlderPreset() {
    bool ok = true;
    auto tempDir = juce::File::createTempFile("adiview-editor-preset");
    if (!check(tempDir.createDirectory().wasOk(), "create temp ADI-View preset dir")) return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};

    // Write an older-version ADI-View state file (no stereoScopes, no new spectrum/spectrogram attributes).
    {
        juce::ValueTree legacy("View", {{"version", 1}, {"id", "0000000000001234"}, {"active", 0}, {"strip", false}});
        juce::ValueTree screen("Screen", {{"name", "Legacy"}});
        juce::ValueTree p("Pane", {{"viewer", "Spectrum"}, {"id", "legacy-pane-1"}, {"lowHz", 30.0}, {"highHz", 16000.0}});
        screen.appendChild(p, nullptr);
        legacy.appendChild(screen, nullptr);
        const auto legacyBytes = stateBytesFor(legacy);
        ok &= check(PresetStore::save(PresetStore::fileForName(tempDir, "Legacy Session"), legacyBytes).wasOk(),
                    "Failed to save older-version ADI-View preset file");
    }

    auto processor = std::make_unique<Processor>(false, tempDir.getChildFile("no-startup.adiview"));
    processor->setPresetDirectoryForTesting(tempDir);
    const auto originalInstanceId = processor->settings()["id"].toString();

    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditor());
    if (!check(editor != nullptr, "ADI-View failed to create editor")) return false;
    editor->setSize(1280, 760);

    auto* bar = findPresetBar(*editor);
    if (!check(bar != nullptr, "ADI-View ViewEditor does not contain shared adi::PresetBar")) return false;

    // Verify PresetBar lives cleanly in the existing top bar (y < 44) without overlapping title or existing buttons.
    const auto barBounds = bar->getBounds();
    ok &= check(!barBounds.isEmpty() && barBounds.getY() >= 0 && barBounds.getBottom() <= 44 && barBounds.getX() >= 155,
                "PresetBar is not positioned cleanly inside ADI-View's existing top bar");
    for (const char* existing : {"Edit layout", "Sources", "Readouts", "Layouts", "Undo", "Redo"}) {
        auto* btn = findButtonByText(*editor, existing);
        ok &= check(btn != nullptr && !btn->getBounds().intersects(barBounds),
                    "PresetBar overlaps an existing top-bar button in ADI-View");
    }

    // Starts on Default cleanly.
    ok &= check(bar->activeName() == "Default" && !bar->isDirty() && bar->displayText() == "Default",
                "ADI-View should start on factory Default preset with no unsaved mark");

    // Step to next factory preset -> verify state changed and ONE Undo restores Default cleanly.
    const auto initialStateBefore = processor->settings();
    ok &= check(bar->stepNext(), "ADI-View PresetBar::stepNext failed");
    const auto secondPresetName = bar->activeName();
    ok &= check(secondPresetName != "Default" && !bar->isDirty(),
                "ADI-View PresetBar did not switch to next factory preset cleanly");
    const auto stateAfterLoad = processor->settings();
    ok &= check(!stateAfterLoad.isEquivalentTo(initialStateBefore),
                "Loading second ADI-View preset did not change workspace state");
    ok &= check(stateAfterLoad["id"].toString() == originalInstanceId,
                "Loading preset must preserve ADI-View instance project id");

    auto* undoBtn = findButtonByText(*editor, "Undo");
    auto* redoBtn = findButtonByText(*editor, "Redo");
    if (!check(undoBtn != nullptr && redoBtn != nullptr, "Could not locate Undo/Redo buttons")) return false;
    ok &= check(undoBtn->isEnabled(), "Undo button should be enabled after loading a preset");
    ok &= check(clickButton(undoBtn), "Undo click failed");
    ok &= check(processor->settings().isEquivalentTo(initialStateBefore),
                "Single Undo after loading preset did not restore previous ADI-View state");
    ok &= check(bar->activeName() == "Default" && !bar->isDirty(),
                "Single Undo did not restore prior preset name and clean status");

    ok &= check(clickButton(redoBtn), "Redo click failed");
    ok &= check(processor->settings().isEquivalentTo(stateAfterLoad),
                "Single Redo did not restore loaded preset state");
    ok &= check(bar->activeName() == secondPresetName && !bar->isDirty(),
                "Single Redo did not restore loaded preset name");

    // Load the older-version preset file ("Legacy Session").
    int legacyIndex = -1;
    for (int i = 0; i < bar->presetCount(); ++i)
        if (bar->entries()[static_cast<std::size_t>(i)].name == "Legacy Session") legacyIndex = i;
    if (!check(legacyIndex >= 0, "Older-version user preset file was not discovered")) return false;
    ok &= check(bar->loadPreset(legacyIndex), "Older-version ADI-View preset failed to load");
    const auto loadedLegacy = processor->settings();
    ok &= check(loadedLegacy["id"].toString() == originalInstanceId,
                "Loading older-version preset must preserve running instance id");
    ok &= check(!bool(loadedLegacy["strip"]) && loadedLegacy.getNumChildren() == 1
                    && loadedLegacy.getChild(0)["name"].toString() == "Legacy",
                "Older-version preset workspace did not restore accurately");
    const auto legacyPane = loadedLegacy.getChild(0).getChild(0);
    const auto spectrumCfg = SpectrumDisplay::read(legacyPane);
    ok &= check(spectrumCfg.low == 30.0 && spectrumCfg.high == 16000.0 && spectrumCfg.fftSize == 0
                    && spectrumCfg.averagingMs == 0 && !spectrumCfg.peakHold,
                "Older-version preset did not preserve legacy settings and default newer options");
    ok &= check(bar->activeName() == "Legacy Session" && bar->activeIsUser() && !bar->isDirty(),
                "Older-version preset should be active and clean right after load");

    // Editing a setting triggers unsaved mark; saving updates user preset and clears mark.
    processor->edit([](auto& s) { s.setProperty("strip", true, nullptr); });
    bar->sync();
    ok &= check(bar->isDirty() && bar->displayText() == "Legacy Session *",
                "Modifying ADI-View state should show unsaved mark on PresetBar");
    ok &= check(bar->saveCurrent().wasOk() && !bar->isDirty() && bar->displayText() == "Legacy Session",
                "Saving active user preset should clear unsaved mark");

    // Closing and reopening the editor preserves the active preset selection and clean status.
    editor.reset();
    editor.reset(processor->createEditor());
    editor->setSize(1280, 760);
    bar = findPresetBar(*editor);
    ok &= check(bar != nullptr && bar->activeName() == "Legacy Session" && !bar->isDirty(),
                "Reopening editor lost active preset selection");

    // External host restoreState cleanly invalidates stale session and re-identifies the restored preset.
    editor.reset();
    const auto defaultBytes = stateBytesFor(initialState(false, 1));
    ok &= check(processor->restoreState(defaultBytes.getData(), static_cast<int>(defaultBytes.getSize())),
                "Host restoreState failed with default state");
    editor.reset(processor->createEditor());
    editor->setSize(1280, 760);
    bar = findPresetBar(*editor);
    ok &= check(bar != nullptr && bar->activeName() == "Default" && !bar->isDirty(),
                "After host restoreState, PresetBar should re-identify Default cleanly");

    return ok;
}

bool testLoadingPresetNeverClicks(int hz) {
    bool ok = true;
    auto tempDir = juce::File::createTempFile("adiview-preset-noclick");
    if (!check(tempDir.createDirectory().wasOk(), "create temp dir for click test")) return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};

    // Create a steady reference WAV file so we can test preset load even during active FileAudition!
    auto wavFile = tempDir.getChildFile("ref.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out = wavFile.createOutputStream();
        auto writer = wav.createWriterFor(
            out, juce::AudioFormatWriterOptions{}.withSampleRate(hz).withNumChannels(2).withBitsPerSample(24));
        if (!check(writer != nullptr, "create wav writer for click test")) return false;
        const int frames = hz;
        juce::AudioBuffer<float> buf(2, frames);
        for (int i = 0; i < frames; ++i) {
            const float s = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979323846 * 220.0 * i / hz));
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        if (!check(writer->writeFromAudioSampleBuffer(buf, 0, frames), "write ref wav")) return false;
    }

    auto processor = std::make_unique<Processor>(false, tempDir.getChildFile("no-startup.adiview"));
    processor->setPresetDirectoryForTesting(tempDir);
    processor->prepareToPlay(hz, 256);

    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditor());
    if (!check(editor != nullptr, "create editor for click test")) return false;
    editor->setSize(1280, 760);
    auto* bar = findPresetBar(*editor);
    if (!check(bar != nullptr, "find PresetBar for click test")) return false;

    const int fade = std::max(1, static_cast<int>(std::lround(0.005 * hz)));
    constexpr double freq = 120.0;
    const double maxSineStep = 2.0 * 3.14159265358979323846 * freq / hz;
    const double maxAllowedStep = maxSineStep + 2.5 / fade + 1.e-3;

    std::int64_t sampleIdx = 0;
    auto fillSine = [&](juce::AudioBuffer<float>& buf) {
        for (int i = 0; i < buf.getNumSamples(); ++i, ++sampleIdx) {
            const float s = static_cast<float>(0.7 * std::cos(2.0 * 3.14159265358979323846 * freq * static_cast<double>(sampleIdx) / hz));
            buf.setSample(0, i, s);
            buf.setSample(1, i, -s);
        }
    };

    juce::MidiBuffer midi;
    const int settle = std::max(fade + 64, hz / 15);
    juce::AudioBuffer<float> buf(2, settle);

    // 1. Normal pass-through: loading a preset must not perturb audio at all.
    fillSine(buf);
    juce::AudioBuffer<float> expected;
    expected.makeCopyOf(buf);
    ok &= check(bar->stepNext(), "stepNext during pass-through failed");
    processor->processBlock(buf, midi);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < settle; ++i)
            if (buf.getSample(ch, i) != expected.getSample(ch, i)) {
                ok &= check(false, "Loading preset altered pass-through audio");
                return false;
            }

    // 2. Active Band listen + Meter Solo + Filter listen: loading a preset must crossfade smoothly.
    MonitorOptions bandOn;
    bandOn.band = true;
    bandOn.low = 1200;
    bandOn.high = 4800;
    processor->referenceMonitor.configure(bandOn);
    fillSine(buf);
    processor->processBlock(buf, midi);
    float prevL = buf.getSample(0, settle - 1);
    float prevR = buf.getSample(1, settle - 1);

    ok &= check(bar->stepNext(), "stepNext during Band listen failed");
    fillSine(buf);
    processor->processBlock(buf, midi);
    double worst = 0.0;
    for (int i = 0; i < settle; ++i) {
        const float l = buf.getSample(0, i);
        const float r = buf.getSample(1, i);
        worst = std::max({worst, static_cast<double>(std::abs(l - prevL)), static_cast<double>(std::abs(r - prevR))});
        prevL = l;
        prevR = r;
    }
    ok &= check(worst <= maxAllowedStep, "Loading preset while Band listen was active clicked");

    // 3. Active FileAudition playback: loading a preset must fade out smoothly without a click.
    processor->fileAudition.configure(wavFile.getFullPathName(), hz, {}, true, false);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while ((!processor->fileAudition.ready() || processor->fileAudition.bufferedFrames() < static_cast<std::size_t>(hz * 0.05))
           && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    fillSine(buf);
    processor->processBlock(buf, midi);
    prevL = buf.getSample(0, settle - 1);
    prevR = buf.getSample(1, settle - 1);

    ok &= check(bar->stepNext(), "stepNext during FileAudition failed");
    fillSine(buf);
    processor->processBlock(buf, midi);
    worst = 0.0;
    for (int i = 0; i < settle; ++i) {
        const float l = buf.getSample(0, i);
        const float r = buf.getSample(1, i);
        worst = std::max({worst, static_cast<double>(std::abs(l - prevL)), static_cast<double>(std::abs(r - prevR))});
        prevL = l;
        prevR = r;
    }
    ok &= check(worst <= maxAllowedStep, "Loading preset while FileAudition was active clicked");

    return ok;
}

bool testSteppingSkipsUnreadableAndFindsOtherInstance() {
    bool ok = true;
    auto tempDir = juce::File::createTempFile("adiview-preset-step-resilience");
    if (!check(tempDir.createDirectory().wasOk(), "create temp dir for step resilience test")) return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};

    auto makeBytes = [](const juce::String& s) {
        juce::MemoryBlock b;
        b.append(s.toRawUTF8(), s.getNumBytesAsUTF8());
        return b;
    };

    // 1. Corrupt / unreadable files must not jam forward or backward stepping.
    ok &= check(PresetStore::save(PresetStore::fileForName(tempDir, "Alpha"), makeBytes("gain=1.0")).wasOk(),
                "save Alpha");
    ok &= check(PresetStore::save(PresetStore::fileForName(tempDir, "Middle"), makeBytes("CORRUPT")).wasOk(),
                "save corrupt Middle");
    ok &= check(PresetStore::save(PresetStore::fileForName(tempDir, "Zebra"), makeBytes("gain=3.0")).wasOk(),
                "save Zebra");

    juce::String state = "gain=1.0";
    std::uint64_t rev = 1;
    PresetSession session;
    PresetBar bar;
    bar.configure({
        "StepPlugin",
        tempDir,
        ".adipreset",
        PresetStore::defaultMaxFileBytes,
        &session,
        {},
        [&] { return makeBytes(state); },
        [&](const juce::MemoryBlock& b) {
            const auto text = juce::String::fromUTF8(static_cast<const char*>(b.getData()), static_cast<int>(b.getSize()));
            if (!text.startsWith("gain=")) return false;
            state = text;
            ++rev;
            return true;
        },
        {},
        [&] { return rev; }
    });

    ok &= check(bar.activeName() == "Alpha" && !bar.isDirty(), "Should start cleanly on Alpha");
    ok &= check(bar.stepNext() && bar.activeName() == "Zebra" && state == "gain=3.0" && !bar.isDirty(),
                "stepNext must skip corrupt Middle and land on Zebra");
    ok &= check(bar.stepPrevious() && bar.activeName() == "Alpha" && state == "gain=1.0" && !bar.isDirty(),
                "stepPrevious must skip corrupt Middle and land back on Alpha");

    // Wrapping past a corrupt file at the end/start in both directions.
    ok &= check(PresetStore::save(PresetStore::fileForName(tempDir, "ZZBad"), makeBytes("CORRUPT_END")).wasOk(),
                "save corrupt ZZBad");
    ok &= check(bar.stepPrevious() && bar.activeName() == "Zebra" && state == "gain=3.0",
                "stepPrevious from Alpha must refresh, skip ZZBad, and wrap to Zebra");
    ok &= check(bar.stepNext() && bar.activeName() == "Alpha" && state == "gain=1.0",
                "stepNext from Zebra must skip ZZBad and wrap to Alpha");

    // 2. Externally deleted active preset file must not jam stepping.
    ok &= check(bar.stepNext() && bar.activeName() == "Zebra", "step to Zebra before external delete");
    ok &= check(PresetStore::fileForName(tempDir, "Zebra").deleteFile(), "externally delete Zebra");
    ok &= check(bar.stepNext() && bar.activeName() == "Alpha" && state == "gain=1.0",
                "stepNext after active preset file was deleted must refresh and land on Alpha");

    // 3. When all other entries are unreadable, stepping tries each once and fails cleanly without wiping edits.
    state = "gain=9.5";
    ++rev;
    bar.sync();
    ok &= check(bar.isDirty(), "Alpha should be dirty after edit");
    ok &= check(!bar.stepNext() && bar.activeName() == "Alpha" && state == "gain=9.5" && bar.isDirty(),
                "stepNext when all other entries are unreadable must return false and preserve unsaved edits");
    ok &= check(!bar.stepPrevious() && bar.activeName() == "Alpha" && state == "gain=9.5" && bar.isDirty(),
                "stepPrevious when all other entries are unreadable must return false and preserve unsaved edits");

    // 4. All entries unreadable (no valid presets at all): terminates cleanly and leaves state untouched.
    ok &= check(PresetStore::fileForName(tempDir, "Alpha").deleteFile(), "delete Alpha so only corrupt files remain");
    ok &= check(!bar.stepNext() && state == "gain=9.5", "stepNext with only corrupt presets must return false");
    ok &= check(!bar.stepPrevious() && state == "gain=9.5", "stepPrevious with only corrupt presets must return false");

    // 5. Preset saved by another instance must be found by < / > stepping without opening the menu.
    auto sharedDir = tempDir.getChildFile("shared-instances");
    if (!check(sharedDir.createDirectory().wasOk(), "create shared instances dir")) return false;
    juce::String stateA = "gain=0.0", stateB = "gain=0.0";
    std::uint64_t revA = 1, revB = 1;
    PresetSession sessionA, sessionB;
    PresetBar barA, barB;
    auto configureInstance = [&](PresetBar& targetBar, PresetSession& targetSession, juce::String& targetState, std::uint64_t& targetRev) {
        targetBar.configure({
            "SharedPlugin",
            sharedDir,
            ".adipreset",
            PresetStore::defaultMaxFileBytes,
            &targetSession,
            {
                { "Default", [&] { return makeBytes("gain=0.0"); } },
                { "Bright", [&] { return makeBytes("gain=2.0"); } }
            },
            [&] { return makeBytes(targetState); },
            [&](const juce::MemoryBlock& b) {
                const auto text = juce::String::fromUTF8(static_cast<const char*>(b.getData()), static_cast<int>(b.getSize()));
                if (!text.startsWith("gain=")) return false;
                targetState = text;
                ++targetRev;
                return true;
            },
            {},
            [&] { return targetRev; }
        });
    };
    configureInstance(barA, sessionA, stateA, revA);
    configureInstance(barB, sessionB, stateB, revB);
    ok &= check(barA.presetCount() == 2 && barB.presetCount() == 2, "Both instances start with 2 factory presets");

    stateB = "gain=6.0";
    ++revB;
    barB.sync();
    ok &= check(barB.saveAs("From Instance B").wasOk(), "Instance B saveAs failed");

    // Without calling barA.refresh() or opening its menu, stepping on barA must discover "From Instance B".
    ok &= check(barA.stepPrevious() && barA.presetCount() == 3 && barA.activeName() == "From Instance B"
                    && stateA == "gain=6.0" && !barA.isDirty(),
                "Instance A stepPrevious must refresh and discover preset saved by instance B");
    ok &= check(barA.stepNext() && barA.activeName() == "Default",
                "Instance A stepNext should wrap cleanly to Default");
    ok &= check(barA.stepNext() && barA.activeName() == "Bright",
                "Instance A stepNext should advance to Bright");
    ok &= check(barA.stepNext() && barA.activeName() == "From Instance B" && stateA == "gain=6.0",
                "Instance A stepNext should advance to preset saved by instance B");

    return ok;
}

bool testAdiViewPresetPreservesSourcesRouting() {
    bool ok = true;
    auto tempDir = juce::File::createTempFile("adiview-preset-sources");
    if (!check(tempDir.createDirectory().wasOk(), "create temp dir for Sources routing test")) return false;
    const juce::ScopeGuard removeTempDir{[&] { tempDir.deleteRecursively(); }};

    auto processor = std::make_unique<Processor>(false, tempDir.getChildFile("no-startup.adiview"));
    processor->setPresetDirectoryForTesting(tempDir);
    const auto originalId = processor->settings()["id"].toString();

    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditor());
    if (!check(editor != nullptr, "create ADI-View editor for Sources test")) return false;
    editor->setSize(1280, 760);
    auto* bar = findPresetBar(*editor);
    if (!check(bar != nullptr, "find PresetBar in ADI-View for Sources test")) return false;

    ok &= check(bar->activeName() == "Default" && !bar->isDirty(), "ADI-View starts clean on Default");

    // 1. Editing Sources routing (shown sends and per-send delays) must NOT mark preset changed.
    processor->edit([](auto& s) {
        s.setProperty("shown", "1111222233334444,5555666677778888", nullptr);
        s.setProperty("delay1111222233334444", 12.5, nullptr);
        s.setProperty("delay5555666677778888", -3.75, nullptr);
        s.setProperty("scopeChannels1111222233334444", 2, nullptr);
        s.setProperty("name", "Master Bus", nullptr);
        s.setProperty("colour", "ff65baff", nullptr);
    });
    bar->sync();
    ok &= check(!bar->isDirty() && bar->displayText() == "Default",
                "Changing Sources routing (shown/delays/endpoint metadata) must not mark preset as changed");

    // 2. Loading a factory preset must preserve the session's Sources routing intact.
    ok &= check(bar->stepNext(), "stepNext to second factory preset failed");
    {
        const auto s = processor->settings();
        ok &= check(s["id"].toString() == originalId, "Loading preset must preserve instance id");
        ok &= check(s["shown"].toString() == "1111222233334444,5555666677778888",
                    "Loading factory preset must preserve shown sends");
        ok &= check(std::abs(double(s["delay1111222233334444"]) - 12.5) < 1.e-9,
                    "Loading factory preset must preserve first send delay");
        ok &= check(std::abs(double(s["delay5555666677778888"]) - (-3.75)) < 1.e-9,
                    "Loading factory preset must preserve second send delay");
        ok &= check(int(s["scopeChannels1111222233334444"]) == 2,
                    "Loading factory preset must preserve per-send scope channel");
        ok &= check(s["name"].toString() == "Master Bus" && s["colour"].toString() == "ff65baff",
                    "Loading factory preset must preserve instance name and colour");
        ok &= check(!bar->isDirty(), "Preset should remain clean immediately after loading");
    }

    // 3. Saving a user preset must NOT write session Sources routing properties into the preset file.
    processor->edit([](auto& s) { s.setProperty("strip", false, nullptr); });
    bar->sync();
    ok &= check(bar->isDirty(), "Changing real preset property (strip) must mark preset dirty");
    ok &= check(bar->saveAs("Clean Preset").wasOk(), "saveAs Clean Preset failed");
    ok &= check(!bar->isDirty(), "saveAs must clear dirty mark");
    {
        juce::MemoryBlock diskBytes;
        const auto savedFile = PresetStore::fileForName(tempDir, "Clean Preset");
        ok &= check(PresetStore::load(savedFile, diskBytes).wasOk(), "load saved Clean Preset from disk");
        const auto savedTree = readWaveDocument(diskBytes.getData(), static_cast<int>(diskBytes.getSize()));
        ok &= check(validDocument(savedTree, false), "Saved preset file must remain a valid ADI-View document");
        ok &= check(!bool(savedTree["strip"]), "Saved preset file must retain actual preset setting (strip=false)");
        ok &= check(!savedTree.hasProperty("shown"), "Saved preset file must not contain session 'shown' property");
        ok &= check(!savedTree.hasProperty("delay1111222233334444") && !savedTree.hasProperty("delay5555666677778888"),
                    "Saved preset file must not contain session send delay properties");
        ok &= check(!savedTree.hasProperty("scopeChannels1111222233334444"),
                    "Saved preset file must not contain per-send scopeChannels property");
        ok &= check(!savedTree.hasProperty("name") && !savedTree.hasProperty("colour"),
                    "Saved preset file must not contain session endpoint name/colour properties");
    }

    // 4. Loading a preset file containing foreign project routing (e.g. from another project or older export)
    // must keep the current session's Sources routing and not import the foreign Send IDs or delays.
    {
        auto foreign = initialState(false, 0x9999aaaa00001111ULL);
        foreign.setProperty("strip", false, nullptr);
        foreign.setProperty("shown", "9999aaaa00001111", nullptr);
        foreign.setProperty("delay9999aaaa00001111", 42.0, nullptr);
        foreign.setProperty("name", "Other Project", nullptr);
        const auto foreignBytes = stateBytesFor(foreign);
        ok &= check(PresetStore::save(PresetStore::fileForName(tempDir, "Foreign Session"), foreignBytes).wasOk(),
                    "save Foreign Session preset");
    }
    bar->refresh();
    int foreignIdx = -1;
    for (int i = 0; i < bar->presetCount(); ++i)
        if (bar->entries()[static_cast<std::size_t>(i)].name == "Foreign Session") foreignIdx = i;
    if (!check(foreignIdx >= 0, "Foreign Session preset not found")) return false;
    ok &= check(bar->loadPreset(foreignIdx), "load Foreign Session preset failed");
    {
        const auto s = processor->settings();
        ok &= check(s["id"].toString() == originalId, "Loading foreign preset must preserve instance id");
        ok &= check(s["shown"].toString() == "1111222233334444,5555666677778888",
                    "Loading foreign preset must preserve current session's shown sends");
        ok &= check(std::abs(double(s["delay1111222233334444"]) - 12.5) < 1.e-9,
                    "Loading foreign preset must preserve current session's send delay");
        ok &= check(!s.hasProperty("delay9999aaaa00001111"),
                    "Loading foreign preset must not import foreign send delay");
        ok &= check(s["name"].toString() == "Master Bus",
                    "Loading foreign preset must preserve current session's endpoint name");
        ok &= check(!bool(s["strip"]), "Loading foreign preset must apply preset's workspace settings");
        ok &= check(!bar->isDirty(), "Foreign preset should be clean right after load");
    }

    // 5. Editing Sources routing after loading a user preset must still leave preset clean.
    processor->edit([](auto& s) {
        s.setProperty("shown", "5555666677778888", nullptr);
        s.setProperty("delay5555666677778888", 1.25, nullptr);
    });
    bar->sync();
    ok &= check(!bar->isDirty() && bar->displayText() == "Foreign Session",
                "Changing Sources routing on a loaded user preset must not mark it dirty");

    return ok;
}

} // namespace

int main() {
    juce::ScopedJuceInitialiser_GUI gui;
    bool ok = true;
    if (!testStorageAndValidation()) {
        std::cerr << "testStorageAndValidation failed\n";
        ok = false;
    }
    if (!testMenuSaveSaveAsDeleteAndStepping()) {
        std::cerr << "testMenuSaveSaveAsDeleteAndStepping failed\n";
        ok = false;
    }
    if (!testSteppingSkipsUnreadableAndFindsOtherInstance()) {
        std::cerr << "testSteppingSkipsUnreadableAndFindsOtherInstance failed\n";
        ok = false;
    }
    if (!testAdiViewAdoptionUndoAndOlderPreset()) {
        std::cerr << "testAdiViewAdoptionUndoAndOlderPreset failed\n";
        ok = false;
    }
    if (!testAdiViewPresetPreservesSourcesRouting()) {
        std::cerr << "testAdiViewPresetPreservesSourcesRouting failed\n";
        ok = false;
    }
    for (int hz : {48000, 96000}) {
        if (!testLoadingPresetNeverClicks(hz)) {
            std::cerr << "testLoadingPresetNeverClicks failed at " << hz << " Hz\n";
            ok = false;
        }
    }
    if (!ok) return 1;
    std::cout << "ADI-View preset bar tests passed\n";
    return 0;
}
