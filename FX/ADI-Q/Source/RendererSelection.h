#pragma once

#include <juce_core/juce_core.h>

namespace adiq
{
enum class RendererChoice { automatic = 1, gdi = 2, direct2d = 3 };

inline juce::String rendererChoiceName(RendererChoice choice)
{
    switch (choice)
    {
        case RendererChoice::gdi: return "GDI";
        case RendererChoice::direct2d: return "Direct2D";
        default: return "Automatic";
    }
}

inline RendererChoice rendererChoiceFromEnvironment(const juce::String& value)
{
    const auto text = value.trim();
    if (text.equalsIgnoreCase("gdi") || text.equalsIgnoreCase("software")) return RendererChoice::gdi;
    if (text.equalsIgnoreCase("direct2d") || text.equalsIgnoreCase("d2d")) return RendererChoice::direct2d;
    return RendererChoice::automatic;
}

inline bool validRendererEnvironment(const juce::String& value)
{
    const auto text = value.trim();
    return text.isEmpty() || text.equalsIgnoreCase("auto") || text.equalsIgnoreCase("automatic")
        || text.equalsIgnoreCase("gdi") || text.equalsIgnoreCase("software")
        || text.equalsIgnoreCase("direct2d") || text.equalsIgnoreCase("d2d");
}

inline bool isSoftwareRenderer(const juce::String& name)
{
    return name.equalsIgnoreCase("Software Renderer") || name.equalsIgnoreCase("GDI");
}

inline int rendererEngineIndex(RendererChoice choice, const juce::StringArray& engines,
                               const juce::String& automaticEngine)
{
    for (int index = 0; index < engines.size(); ++index)
    {
        if (choice == RendererChoice::automatic && engines[index] == automaticEngine) return index;
        if (choice == RendererChoice::gdi && isSoftwareRenderer(engines[index])) return index;
        if (choice == RendererChoice::direct2d && engines[index].equalsIgnoreCase("Direct2D")) return index;
    }
    return -1;
}

inline juce::String rendererEngineName(const juce::StringArray& engines, int index)
{
    return juce::isPositiveAndBelow(index, engines.size()) ? engines[index] : "Unavailable";
}

inline juce::String rendererDisplayName(const juce::String& engine)
{
    return isSoftwareRenderer(engine) ? "GDI (Software Renderer)" : engine;
}
}
