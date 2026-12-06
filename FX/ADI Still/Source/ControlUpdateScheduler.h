#pragma once

#include <algorithm>

namespace still
{
class ControlUpdateScheduler
{
public:
    enum class Update { none, depth, shape, envelope };

    void markDepth() noexcept { depthDirty = true; }
    void markShape() noexcept { shapeDirty = true; }
    void markAttack() noexcept { attackDirty = true; }
    void markRelease() noexcept { releaseDirty = true; }

    void clearPending() noexcept
    {
        depthDirty = false;
        shapeDirty = false;
        attackDirty = false;
        releaseDirty = false;
    }

    Update advance(int resolution) noexcept
    {
        if (countdown > 0)
        {
            --countdown;
            return Update::none;
        }
        countdown = (2 << std::clamp(resolution, 0, 3)) / 4;
        if (depthDirty)
        {
            depthDirty = false;
            return Update::depth;
        }
        if (shapeDirty)
        {
            shapeDirty = false;
            return Update::shape;
        }
        if (attackDirty)
        {
            attackDirty = false;
            return Update::envelope;
        }
        if (releaseDirty)
        {
            releaseDirty = false;
            return Update::envelope;
        }
        return Update::none;
    }

private:
    int countdown = 0;
    bool depthDirty = false;
    bool shapeDirty = false;
    bool attackDirty = false;
    bool releaseDirty = false;
};
}
