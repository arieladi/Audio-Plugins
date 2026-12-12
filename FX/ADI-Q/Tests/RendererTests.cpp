#include "RendererSelection.h"
#include "EditorStartupPolicy.h"
#include "PluginEditor.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void requireRenderer(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void testStartupPolicy()
{
    adiq::EditorStartupPolicy policy;
    for (int check = 0; check < 10; ++check)
        requireRenderer(!policy.startRendererLog(false), "Peerless construction must never start renderer diagnostics");
    requireRenderer(policy.startRendererLog(true), "The first real peer must start renderer diagnostics");
    requireRenderer(!policy.startRendererLog(true) && !policy.startRendererLog(false)
        && !policy.startRendererLog(true), "Renderer diagnostics must start only once per editor lifetime");
    requireRenderer(!policy.requestKeyboardFocus(false, true, true, false, false, false)
        && !policy.requestKeyboardFocus(true, false, true, false, false, false)
        && !policy.requestKeyboardFocus(true, true, false, false, false, false)
        && !policy.requestKeyboardFocus(true, true, true, false, true, false)
        && !policy.requestKeyboardFocus(true, true, true, false, false, true),
        "Startup focus must wait for a shown foreground peer without held input or a modal blocker");
    requireRenderer(!policy.isKeyboardFocusHandled(), "A deferred focus request must remain pending");
    requireRenderer(policy.requestKeyboardFocus(true, true, true, false, false, false)
        && policy.isKeyboardFocusHandled(), "A ready editor must request keyboard focus exactly once");
    for (int check = 0; check < 10; ++check)
        requireRenderer(!policy.requestKeyboardFocus(true, true, true, false, false, false),
            "Later focus loss must not cause the editor to steal focus back");
    adiq::EditorStartupPolicy alreadyFocused;
    requireRenderer(!alreadyFocused.requestKeyboardFocus(true, true, true, true, false, false)
        && alreadyFocused.isKeyboardFocusHandled()
        && !alreadyFocused.requestKeyboardFocus(true, true, true, false, false, false),
        "An already-focused child must satisfy startup without replacing its focus or stealing it later");
    adiq::EditorStartupPolicy reopened;
    requireRenderer(reopened.requestKeyboardFocus(true, true, true, false, false, false),
        "A newly reopened editor must have its own one-time focus opportunity");
    std::cout << "PASS renderer-log deferral and one-time editor-focus startup policy\n";
}

void testPeerlessEditorsAndUndoRouting()
{
    const auto directory = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("ADI").getChildFile("ADI-Q").getChildFile("Logs");
    const auto files = [&]
    {
        juce::StringArray result;
        for (const auto& file : directory.findChildFiles(juce::File::findFiles, false, "renderer-*.log"))
            result.add(file.getFileName());
        result.sort(false);
        return result;
    };
    const auto before = files();
    auto processor = std::make_unique<ADIQAudioProcessor>();
    for (int iteration = 0; iteration < 4; ++iteration)
    {
        auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
        editor->setVisible(true);
        editor->parentHierarchyChanged();
        editor->visibilityChanged();
        requireRenderer(editor->getPeer() == nullptr, "Renderer lifecycle tests must remain peerless and offscreen");
    }
    requireRenderer(files() == before, "Peerless editor construction, visibility and teardown must create no renderer log files");
    auto* output = processor->parameters.getParameter("total_output_gain");
    requireRenderer(output != nullptr, "Reopen shortcut fixture requires Output gain");
    const auto original = output->getValue();
    processor->history.setValue(*output, -4.0f);
    auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
    requireRenderer(editor->keyPressed(juce::KeyPress('Z', juce::ModifierKeys::commandModifier, 0))
        && output->getValue() == original, "A reopened editor must route Undo without a prior node or control click");
    requireRenderer(editor->keyPressed(juce::KeyPress('Y', juce::ModifierKeys::commandModifier, 0))
        && std::abs(output->convertFrom0to1(output->getValue()) + 4.0f) < 0.001f,
        "A reopened editor must route Redo without a prior node or control click");
    editor.reset();
    requireRenderer(files() == before, "Peerless shortcut tests must not create renderer diagnostics either");
    std::cout << "PASS peerless editor log silence and direct reopened Undo/Redo routing (not native focus delivery)\n";
}
}

void runRendererTests()
{
    testStartupPolicy();
    testPeerlessEditorsAndUndoRouting();
    using adiq::RendererChoice;
    const juce::StringArray engines { "Software Renderer", "Direct2D" };
    const juce::StringArray reordered { "Unrelated Renderer", "Direct2D", "Software Renderer" };
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::gdi, engines, {}) == 0, "GDI engine resolution failed");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::direct2d, reordered, {}) == 1, "Direct2D resolution must use engine names");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::gdi, reordered, {}) == 2, "GDI resolution must not assume index zero");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::automatic, engines, "Direct2D") == 1, "Automatic must restore the peer's initial renderer");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::automatic, reordered, "Software Renderer") == 2, "Automatic renderer resolution must follow current engine ordering");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::direct2d, { "Software Renderer" }, {}) == -1, "Missing Direct2D must not select an unrelated engine");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::automatic, engines, "Removed Renderer") == -1, "Unavailable automatic engine must not silently change rendering");
    requireRenderer(adiq::rendererEngineIndex(RendererChoice::gdi, {}, {}) == -1, "An unattached peer cannot resolve a renderer");
    requireRenderer(adiq::rendererEngineName(engines, -1) == "Unavailable" && adiq::rendererEngineName(engines, 2) == "Unavailable", "Invalid active renderer indexes must be explicit");
    requireRenderer(adiq::rendererEngineName(engines, 1) == "Direct2D", "Active engine name must come from the peer");
    requireRenderer(adiq::rendererChoiceFromEnvironment(" GDI ") == RendererChoice::gdi, "GDI override parsing failed");
    requireRenderer(adiq::rendererChoiceFromEnvironment("d2d") == RendererChoice::direct2d, "Direct2D override parsing failed");
    requireRenderer(adiq::rendererChoiceFromEnvironment("automatic") == RendererChoice::automatic, "Automatic override parsing failed");
    requireRenderer(adiq::rendererChoiceFromEnvironment("invalid") == RendererChoice::automatic && !adiq::validRendererEnvironment("invalid"), "Invalid override must remain automatic and be diagnosable");
    requireRenderer(adiq::validRendererEnvironment("") && adiq::validRendererEnvironment("software"), "Empty and software environment values must be accepted");
    requireRenderer(adiq::rendererDisplayName("Software Renderer") == "GDI (Software Renderer)", "Software renderer label must identify GDI");
    std::cout << "ADI-Q renderer selection tests passed (name resolution, automatic restoration, unsupported engines, overrides).\n";
}
