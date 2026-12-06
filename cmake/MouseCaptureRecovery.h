#pragma once

namespace adi
{
template <typename Release, typename RemainsValid>
bool recoverAbandonedMouseDown(bool peerDragging, bool sourceDragging, bool sourceHasPeer,
                               Release&& release, RemainsValid&& remainsValid)
{
    if (peerDragging || !sourceDragging || sourceHasPeer) return true;
    release();
    return remainsValid();
}
}
