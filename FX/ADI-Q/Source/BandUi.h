#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <optional>
#include <span>

namespace adiq
{
// Original schematic response glyphs, shared by the card, selector and menus.
inline juce::Path filterShapeIcon(int shape, juce::Rectangle<float> bounds)
{
    juce::Path path;
    switch (shape)
    {
        case 0: path.startNewSubPath(0, 8); path.cubicTo(4, 8, 5, 1, 8, 1); path.cubicTo(11, 1, 12, 8, 16, 8); break;
        case 1: path.startNewSubPath(0, 2); path.lineTo(5, 2); path.cubicTo(8, 2, 8, 8, 11, 8); path.lineTo(16, 8); break;
        case 2: path.startNewSubPath(0, 2); path.lineTo(6, 2); path.cubicTo(10, 2, 12, 4, 15, 10); break;
        case 3: path.startNewSubPath(0, 8); path.lineTo(5, 8); path.cubicTo(8, 8, 8, 2, 11, 2); path.lineTo(16, 2); break;
        case 4: path.startNewSubPath(1, 10); path.cubicTo(4, 4, 6, 2, 10, 2); path.lineTo(16, 2); break;
        case 5: path.startNewSubPath(0, 2); path.lineTo(4, 2); path.cubicTo(7, 2, 7, 10, 8, 10); path.cubicTo(9, 10, 9, 2, 12, 2); path.lineTo(16, 2); break;
        case 6: path.startNewSubPath(0, 10); path.cubicTo(3, 8, 4, 2, 6, 2); path.lineTo(10, 2); path.cubicTo(12, 2, 13, 8, 16, 10); break;
        case 7: path.startNewSubPath(0, 9); path.lineTo(3, 9); path.cubicTo(7, 9, 9, 1, 13, 1); path.lineTo(16, 1); break;
        case 8: path.startNewSubPath(0, 10); path.lineTo(16, 0); break;
        case 9: path.startNewSubPath(0, 5); path.lineTo(16, 5); path.startNewSubPath(4, 2); path.cubicTo(5, -1, 7, -1, 8, 2); path.cubicTo(9, 5, 11, 5, 12, 2); break;
        case 10: path.startNewSubPath(0, 3); path.lineTo(16, 3); path.startNewSubPath(8, 5); path.lineTo(8, 10); path.startNewSubPath(6, 7); path.lineTo(8, 5); path.lineTo(10, 7); break;
        default: return path;
    }
    path.applyTransform(juce::AffineTransform::scale(bounds.getWidth() / 16.0f, bounds.getHeight() / 11.0f)
                        .translated(bounds.getX(), bounds.getY()));
    return path;
}

inline std::unique_ptr<juce::Drawable> filterShapeDrawable(int shape, juce::Colour colour)
{
    auto icon = std::make_unique<juce::DrawablePath>();
    icon->setPath(filterShapeIcon(shape, { 0, 0, 20, 14 }));
    icon->setFill(juce::Colours::transparentBlack);
    icon->setStrokeFill(colour);
    icon->setStrokeThickness(1.5f);
    return icon;
}

inline const char* channelBadge(int channel)
{
    switch (channel) { case 1: return "L"; case 2: return "R"; case 3: return "M"; case 4: return "S"; default: return ""; }
}

// A mixed selection has no single checked value. Indicate that explicitly.
inline void addChoiceItems(juce::PopupMenu& menu, const juce::StringArray& names,
                          int firstId, std::optional<int> common, bool shapes, juce::Colour colour)
{
    if (!common) menu.addSectionHeader("Mixed selection");
    for (int index = 0; index < names.size(); ++index)
    {
        juce::PopupMenu::Item item(names[index]);
        item.itemID = firstId + index;
        item.isTicked = common && *common == index;
        if (shapes) item.image = filterShapeDrawable(index, colour);
        menu.addItem(std::move(item));
    }
}

inline juce::Rectangle<int> floatingBandPanelBounds(juce::Rectangle<int> plot,
                                                   juce::Point<int> size,
                                                   juce::Point<int> node,
                                                   juce::Rectangle<int> previous = {}, bool dragging = false,
                                                   juce::Rectangle<int> protectedArea = {},
                                                   std::span<const juce::Rectangle<int>> nodeBounds = {})
{
    const auto available = plot.reduced(8);
    size.x = juce::jmin(size.x, available.getWidth());
    size.y = juce::jmin(size.y, available.getHeight());
    auto avoid = juce::Rectangle<int>(node.x - 24, node.y - 26, 48, 52);
    if (!protectedArea.isEmpty()) avoid = avoid.getUnion(protectedArea.expanded(8));
    auto clamp = [&](juce::Rectangle<int> candidate)
    {
        return candidate.withPosition(juce::jlimit(available.getX(), available.getRight() - size.x, candidate.getX()),
                                      juce::jlimit(available.getY(), available.getBottom() - size.y, candidate.getY()));
    };
    auto clear = [&](juce::Rectangle<int> candidate)
    {
        if (candidate.intersects(avoid)) return false;
        for (const auto& bounds : nodeBounds) if (candidate.intersects(bounds)) return false;
        return true;
    };
    if (dragging && previous.getWidth() == size.x && previous.getHeight() == size.y
        && available.contains(previous) && clear(previous)) return previous;
    const auto preferred = clamp({ node.x - size.x / 2, available.getBottom() - size.y, size.x, size.y });
    if (clear(preferred)) return preferred;
    auto score = [&](juce::Rectangle<int> candidate)
    {
        const auto overlap = candidate.getIntersection(avoid);
        double result = overlap.isEmpty() ? 0.0 : 1.0e9 + static_cast<double>(overlap.getWidth() * overlap.getHeight()) * 1000.0;
        for (const auto& bounds : nodeBounds)
        {
            const auto covered = candidate.getIntersection(bounds);
            if (!covered.isEmpty()) result += 1.0e6 + static_cast<double>(covered.getWidth() * covered.getHeight()) * 10.0;
        }
        return result + std::abs(candidate.getX() - preferred.getX()) + 2.0 * std::abs(candidate.getY() - preferred.getY());
    };
    auto result = preferred;
    auto best = score(result);
    auto consider = [&](juce::Rectangle<int> candidate)
    {
        candidate = clamp(candidate);
        const auto cost = score(candidate);
        if (cost < best) { result = candidate; best = cost; }
    };
    auto around = [&](juce::Rectangle<int> bounds)
    {
        consider(preferred.withX(bounds.getX() - size.x - 8));
        consider(preferred.withX(bounds.getRight() + 8));
        consider(preferred.withY(bounds.getY() - size.y - 8));
        consider(preferred.withY(bounds.getBottom() + 8));
    };
    around(avoid);
    for (const auto& bounds : nodeBounds) around(bounds);
    if (available.contains(previous) && previous.getWidth() == size.x && previous.getHeight() == size.y) consider(previous);
    for (const auto x : { available.getX(), available.getRight() - size.x })
        for (const auto y : { available.getY(), available.getBottom() - size.y })
            consider({ x, y, size.x, size.y });
    // In a crowded graph protect the active node/card first, then minimize other
    // covered nodes. Controls keep input priority; their drags are never stolen.
    return result;
}
}
