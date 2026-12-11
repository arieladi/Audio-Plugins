#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <utility>

namespace adi
{
// Shared Ctrl/Cmd+Z (undo) and Ctrl/Cmd+Shift+Z (redo) handler for suite editors.
template <typename UndoFn, typename RedoFn>
inline bool handleUndoRedoShortcut(const juce::KeyPress& key, UndoFn&& performUndo, RedoFn&& performRedo)
{
    const auto mods = key.getModifiers();
    if (!mods.isCommandDown() || mods.isAltDown())
        return false;
    const auto code = key.getKeyCode();
    if (code != 'Z' && code != 'z')
        return false;
    if (mods.isShiftDown())
        std::forward<RedoFn>(performRedo)();
    else
        std::forward<UndoFn>(performUndo)();
    return true;
}

template <typename History>
inline bool handleUndoRedoShortcut(const juce::KeyPress& key, History& history)
{
    return handleUndoRedoShortcut(key, [&] { history.undo(); }, [&] { history.redo(); });
}
}
