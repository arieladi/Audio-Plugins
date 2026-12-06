#pragma once

namespace adi
{
template <typename Message, typename Peek, typename Eligible, typename Wait, typename Alive>
bool waitForPendingMouseMove(Peek&& peek, Eligible&& eligible, Wait&& wait, Alive&& alive)
{
    if (!alive()) return false;
    Message message{};
    const auto queued = peek(message);
    if (!alive()) return false;
    if (queued) return eligible(message);
    if (!wait() || !alive()) return false;
    const auto arrived = peek(message);
    return alive() && arrived && eligible(message);
}

template <typename Message, typename Peek, typename Eligible, typename Remove,
          typename Dispatch, typename Alive, typename Clock>
int dispatchPendingMouseMoves(Peek&& peek, Eligible&& eligible, Remove&& remove,
                             Dispatch&& dispatch, Alive&& alive, Clock&& clock)
{
    const auto started = clock();
    int dispatched = 0;
    while (dispatched < 4 && clock() - started < 0.5)
    {
        Message message{};
        if (!alive() || !peek(message) || !alive() || !eligible(message)) break;
        if (!remove(message)) break;
        if (!alive() || !eligible(message)) break;
        dispatch(message);
        ++dispatched;
        if (!alive()) break;
    }
    return dispatched;
}
}
