#pragma once

namespace adiq
{
class EditorStartupPolicy
{
public:
    bool isKeyboardFocusHandled() const { return focusHandled; }

    bool startRendererLog(bool hasPeer)
    {
        if (!hasPeer || rendererLogStarted) return false;
        rendererLogStarted = true;
        return true;
    }

    bool requestKeyboardFocus(bool hasPeer, bool showing, bool windowForeground,
                              bool alreadyFocused, bool mouseButtonDown, bool blockedByModal)
    {
        if (focusHandled || !hasPeer || !showing) return false;
        if (alreadyFocused)
        {
            focusHandled = true;
            return false;
        }
        if (!windowForeground || mouseButtonDown || blockedByModal) return false;
        focusHandled = true;
        return true;
    }

private:
    bool rendererLogStarted = false;
    bool focusHandled = false;
};
}
