#include "PopupPlacement.h"

#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

juce::MouseEvent mouseEvent(juce::Component& component, juce::Point<float> position)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, position, now, 1, false };
}
}

void runADIQPopupPlacementTests()
{
    juce::Component window;
    juce::Component editor;
    juce::Component graph;
    juce::Component child;
    window.addAndMakeVisible(editor);
    editor.addAndMakeVisible(graph);
    graph.addAndMakeVisible(child);
    editor.setBounds(40, 60, 1200, 800);
    graph.setBounds(30, 80, 1100, 600);
    child.setBounds(70, 90, 100, 100);
    const std::array<juce::Point<int>, 3> windowPositions { juce::Point<int>(0, 0), { 650, 310 }, { -1800, -420 } };
    const std::array<juce::Point<float>, 3> clickPositions { juce::Point<float>(4.25f, 7.75f), { 44.5f, 52.25f }, { 98.75f, 93.5f } };
    for (const auto windowPosition : windowPositions)
    {
        window.setBounds(juce::Rectangle<int>(windowPosition.x, windowPosition.y, 4000, 3000));
        for (const auto scale : { 1.0f, 1.25f, 1.5f, 2.0f, 3.0f })
        {
            editor.setTransform(juce::AffineTransform::scale(scale));
            for (const auto clickPosition : clickPositions)
            {
                const auto click = mouseEvent(child, clickPosition);
                const auto options = adiq::popupAtMouseEvent(graph, click, editor);
                const auto expectedLocal = (clickPosition + child.getPosition().toFloat()
                    + graph.getPosition().toFloat() + editor.getPosition().toFloat()) * scale;
                const auto expectedScreen = window.localPointToGlobal(expectedLocal).roundToInt();
                require(options.getTargetScreenArea().getPosition() == expectedScreen,
                    "Context menu must anchor to the event through nested editor transforms and window offsets");
                require(options.getTargetScreenArea().getWidth() == 1 && options.getTargetScreenArea().getHeight() == 1,
                    "Context menu must use a nonempty cursor anchor so placement depends on remaining space, not screen midpoint");
                require(options.getTargetComponent() == &graph && options.getTopLevelTargetComponent() == &graph,
                    "Context menu must retain its graph target for scale inheritance");
                require(!options.hasWatchedComponentBeenDeleted(), "Live editor must preserve menu actions");
                const auto graphEvent = click.getEventRelativeTo(&graph);
                require(adiq::popupAtMouseEvent(graph, graphEvent, editor).getTargetScreenArea() == options.getTargetScreenArea(),
                    "Retargeting the same event must not change the context menu anchor");
                const auto submenu = options.forSubmenu();
                require(submenu.getTargetComponent() == nullptr && submenu.getTopLevelTargetComponent() == &graph,
                    "Submenus must retain the original target for scale inheritance");
            }
        }
    }

    auto lifetime = std::make_unique<juce::Component>();
    const auto options = adiq::popupAtMouseEvent(graph, mouseEvent(graph, { 450.5f, 270.25f }), *lifetime);
    const auto submenu = options.forSubmenu();
    require(!options.hasWatchedComponentBeenDeleted(), "Menu deletion guard must start live");
    lifetime.reset();
    require(options.hasWatchedComponentBeenDeleted() && submenu.hasWatchedComponentBeenDeleted(),
        "Closing the editor must invalidate both menu and submenu actions");
    std::cout << "ADI-Q popup placement tests passed (45 transformed anchors, event retargeting, submenu scale and lifetime).\n";
}
