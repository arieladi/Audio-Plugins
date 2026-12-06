#include "../../../cmake/PendingMouseMovePump.h"
#include "../../../cmake/InputDrainObservation.h"

#include <deque>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
enum class InputKind { move, buttonDown, buttonUp, key, wheel, quit };

struct PendingInput
{
    InputKind kind = InputKind::move;
    int window = 1;
    int sequence = 0;
};

struct InputQueue
{
    int run()
    {
        const auto peek = [this](PendingInput& input)
        {
            ++peekCount;
            if (deleteOnPeek || (deleteOnSecondPeek && peekCount == 2)) alive = false;
            if (queue.empty()) return false;
            input = queue.front();
            return true;
        };
        const auto eligible = [](const PendingInput& input)
        {
            return input.kind == InputKind::move && input.window == 1;
        };
        const auto remainsCaptured = [this] { return alive && captured; };
        if (waitEnabled && !adi::waitForPendingMouseMove<PendingInput>(
                peek, eligible,
                [this]
                {
                    ++waitCount;
                    now += waitDuration;
                    queue.insert(queue.end(), arrivingOnWait.begin(), arrivingOnWait.end());
                    if (deleteOnWait) alive = false;
                    if (loseCaptureOnWait) captured = false;
                    return waitSucceeded;
                },
                remainsCaptured))
            return 0;
        return adi::dispatchPendingMouseMoves<PendingInput>(
            peek, eligible,
            [this](PendingInput& input)
            {
                if (failRemoval) return false;
                input = queue.front();
                queue.pop_front();
                if (deleteOnRemove) alive = false;
                if (loseCaptureOnRemove) captured = false;
                if (changeMessageOnRemove) input.kind = InputKind::buttonUp;
                if (changeWindowOnRemove) input.window = 2;
                return true;
            },
            [this](const PendingInput& input)
            {
                delivered.push_back(input);
                now += dispatchDuration;
                if (deleteOnDispatch) alive = false;
                if (loseCaptureOnDispatch) captured = false;
            },
            remainsCaptured,
            [this] { return now; });
    }

    std::deque<PendingInput> queue;
    std::deque<PendingInput> arrivingOnWait;
    std::vector<PendingInput> delivered;
    double now = 1000.0;
    double dispatchDuration = 0.01;
    double waitDuration = 0.4;
    int waitCount = 0;
    int peekCount = 0;
    bool alive = true;
    bool captured = true;
    bool waitEnabled = false;
    bool waitSucceeded = true;
    bool deleteOnWait = false;
    bool loseCaptureOnWait = false;
    bool deleteOnPeek = false;
    bool deleteOnSecondPeek = false;
    bool deleteOnDispatch = false;
    bool loseCaptureOnDispatch = false;
    bool failRemoval = false;
    bool deleteOnRemove = false;
    bool loseCaptureOnRemove = false;
    bool changeMessageOnRemove = false;
    bool changeWindowOnRemove = false;
};

void requireInput(bool condition, const char* description)
{
    if (!condition) throw std::runtime_error(description);
}
}

void runADIQInputPriorityTests()
{
    for (const auto barrier : { InputKind::buttonDown, InputKind::buttonUp, InputKind::key,
                                InputKind::wheel, InputKind::quit })
    {
        InputQueue input;
        input.queue = { { InputKind::move, 1, 1 }, { barrier, 1, 2 }, { InputKind::move, 1, 3 } };
        requireInput(input.run() == 1 && input.delivered.front().sequence == 1
                         && input.queue.size() == 2 && input.queue.front().kind == barrier,
                     "Input priority must not consume or cross button, key, wheel, or quit messages");
    }

    InputQueue otherWindow;
    otherWindow.queue = { { InputKind::move, 2, 1 }, { InputKind::move, 1, 2 } };
    requireInput(otherWindow.run() == 0 && otherWindow.queue.size() == 2,
                 "Input priority must not consume or cross another window's move");

    InputQueue countLimit;
    for (int sequence = 0; sequence < 20; ++sequence)
        countLimit.queue.push_back({ InputKind::move, 1, sequence });
    requireInput(countLimit.run() == 4 && countLimit.queue.size() == 16,
                 "Input priority must stop after four moves even under continuous arrival");
    for (int sequence = 0; sequence < 4; ++sequence)
        requireInput(countLimit.delivered[static_cast<std::size_t>(sequence)].sequence == sequence,
                     "Input priority must retain original mouse move order");

    InputQueue timeLimit;
    timeLimit.queue = countLimit.queue;
    timeLimit.dispatchDuration = 0.3;
    requireInput(timeLimit.run() == 2 && timeLimit.now < 1000.7,
                 "Input priority must not start another move after the half-millisecond budget");

    InputQueue deletedByPeek;
    deletedByPeek.queue = countLimit.queue;
    deletedByPeek.deleteOnPeek = true;
    requireInput(deletedByPeek.run() == 0 && deletedByPeek.queue.size() == 16,
                 "Input priority must not remove a move if queue inspection deleted the peer");

    InputQueue deletedByDispatch;
    deletedByDispatch.queue = countLimit.queue;
    deletedByDispatch.deleteOnDispatch = true;
    requireInput(deletedByDispatch.run() == 1 && deletedByDispatch.queue.size() == 15,
                 "Input priority must stop immediately when dispatch deletes the peer");

    InputQueue lostCapture;
    lostCapture.queue = countLimit.queue;
    lostCapture.loseCaptureOnDispatch = true;
    requireInput(lostCapture.run() == 1 && lostCapture.queue.size() == 15,
                 "Input priority must stop immediately when dispatch changes capture");

    InputQueue removalFailure;
    removalFailure.queue = countLimit.queue;
    removalFailure.failRemoval = true;
    requireInput(removalFailure.run() == 0 && removalFailure.queue.size() == 16,
                 "Input priority must not fabricate dispatch when the move cannot be removed");

    InputQueue deletedByRemoval;
    deletedByRemoval.queue = countLimit.queue;
    deletedByRemoval.deleteOnRemove = true;
    requireInput(deletedByRemoval.run() == 0 && deletedByRemoval.delivered.empty()
                     && deletedByRemoval.queue.size() == 15,
                 "Input priority must not dispatch a removed stale move after the peer is deleted");

    InputQueue captureLostByRemoval;
    captureLostByRemoval.queue = countLimit.queue;
    captureLostByRemoval.loseCaptureOnRemove = true;
    requireInput(captureLostByRemoval.run() == 0 && captureLostByRemoval.delivered.empty(),
                 "Input priority must not dispatch a removed stale move after capture changes");

    InputQueue messageChangedByRemoval;
    messageChangedByRemoval.queue = countLimit.queue;
    messageChangedByRemoval.changeMessageOnRemove = true;
    requireInput(messageChangedByRemoval.run() == 0 && messageChangedByRemoval.delivered.empty(),
                 "Input priority must recheck the removed message instead of dispatching a button transition");

    InputQueue windowChangedByRemoval;
    windowChangedByRemoval.queue = countLimit.queue;
    windowChangedByRemoval.changeWindowOnRemove = true;
    requireInput(windowChangedByRemoval.run() == 0 && windowChangedByRemoval.delivered.empty(),
                 "Input priority must recheck the removed message window instead of dispatching to a child");

    InputQueue alreadyQueued;
    alreadyQueued.waitEnabled = true;
    alreadyQueued.queue = { { InputKind::move, 1, 1 } };
    requireInput(alreadyQueued.run() == 1 && alreadyQueued.waitCount == 0,
                 "An already queued move must dispatch without waiting for another input interval");

    for (const auto barrier : { InputKind::buttonDown, InputKind::buttonUp, InputKind::key,
                                InputKind::wheel, InputKind::quit })
    {
        InputQueue barrierQueued;
        barrierQueued.waitEnabled = true;
        barrierQueued.queue = { { barrier, 1, 1 }, { InputKind::move, 1, 2 } };
        requireInput(barrierQueued.run() == 0 && barrierQueued.waitCount == 0 && barrierQueued.queue.size() == 2,
                     "A queued input barrier must skip both wait and dispatch");

        InputQueue barrierArrived;
        barrierArrived.waitEnabled = true;
        barrierArrived.arrivingOnWait = barrierQueued.queue;
        requireInput(barrierArrived.run() == 0 && barrierArrived.waitCount == 1 && barrierArrived.queue.size() == 2,
                     "A barrier arriving during the wait must remain queued and prevent move dispatch");
    }

    InputQueue otherWindowArrived;
    otherWindowArrived.waitEnabled = true;
    otherWindowArrived.arrivingOnWait = { { InputKind::move, 2, 1 }, { InputKind::move, 1, 2 } };
    requireInput(otherWindowArrived.run() == 0 && otherWindowArrived.waitCount == 1
                     && otherWindowArrived.queue.size() == 2,
                 "A move for another window arriving during wait must not be bypassed");

    InputQueue moveArrived;
    moveArrived.waitEnabled = true;
    moveArrived.arrivingOnWait = { { InputKind::move, 1, 1 } };
    requireInput(moveArrived.run() == 1 && moveArrived.waitCount == 1 && moveArrived.queue.empty(),
                 "A move arriving during the single bounded wait must dispatch in this paint interval");

    InputQueue waitAndDispatchBudget;
    waitAndDispatchBudget.waitEnabled = true;
    waitAndDispatchBudget.waitDuration = 1.0;
    waitAndDispatchBudget.dispatchDuration = 0.3;
    waitAndDispatchBudget.arrivingOnWait = countLimit.queue;
    requireInput(waitAndDispatchBudget.run() == 2 && waitAndDispatchBudget.waitCount == 1
                     && waitAndDispatchBudget.now < 1001.7,
                 "Waiting must not consume the separate half-millisecond dispatch budget");

    InputQueue noMoveArrived;
    noMoveArrived.waitEnabled = true;
    noMoveArrived.waitDuration = 1.0;
    requireInput(noMoveArrived.run() == 0 && noMoveArrived.waitCount == 1 && noMoveArrived.now == 1001.0,
                 "Timeout or a system-event wake without a move must return without spinning or waiting again");

    InputQueue failedWait;
    failedWait.waitEnabled = true;
    failedWait.waitSucceeded = false;
    failedWait.arrivingOnWait = { { InputKind::move, 1, 1 } };
    requireInput(failedWait.run() == 0 && failedWait.waitCount == 1 && failedWait.queue.size() == 1,
                 "A failed wait must preserve queued input for the host message loop");

    InputQueue noCapture;
    noCapture.waitEnabled = true;
    noCapture.captured = false;
    requireInput(noCapture.run() == 0 && noCapture.waitCount == 0 && noCapture.peekCount == 0,
                 "Input wait must not inspect the queue after capture has been lost");

    InputQueue deletedBeforeWait;
    deletedBeforeWait.waitEnabled = true;
    deletedBeforeWait.deleteOnPeek = true;
    requireInput(deletedBeforeWait.run() == 0 && deletedBeforeWait.waitCount == 0,
                 "Input wait must not begin if the initial queue inspection deletes the peer");

    InputQueue deletedWhileWaiting;
    deletedWhileWaiting.waitEnabled = true;
    deletedWhileWaiting.deleteOnWait = true;
    deletedWhileWaiting.arrivingOnWait = { { InputKind::move, 1, 1 } };
    requireInput(deletedWhileWaiting.run() == 0 && deletedWhileWaiting.waitCount == 1
                     && deletedWhileWaiting.peekCount == 1 && deletedWhileWaiting.queue.size() == 1,
                 "Input wait must recheck lifetime before inspecting newly arrived input");

    InputQueue captureLostWhileWaiting;
    captureLostWhileWaiting.waitEnabled = true;
    captureLostWhileWaiting.loseCaptureOnWait = true;
    captureLostWhileWaiting.arrivingOnWait = { { InputKind::move, 1, 1 } };
    requireInput(captureLostWhileWaiting.run() == 0 && captureLostWhileWaiting.waitCount == 1
                     && captureLostWhileWaiting.peekCount == 1 && captureLostWhileWaiting.queue.size() == 1,
                 "Input wait must recheck capture before inspecting newly arrived input");

    InputQueue deletedByWakePeek;
    deletedByWakePeek.waitEnabled = true;
    deletedByWakePeek.deleteOnSecondPeek = true;
    deletedByWakePeek.arrivingOnWait = { { InputKind::move, 1, 1 } };
    requireInput(deletedByWakePeek.run() == 0 && deletedByWakePeek.waitCount == 1
                     && deletedByWakePeek.peekCount == 2 && deletedByWakePeek.queue.size() == 1,
                 "Input wait must recheck lifetime after the wake-up queue inspection");

    adi::InputDrainObservationBuffer<3> observations;
    observations.record(1.0, 1);
    requireInput(observations.size() == 0 && !observations.isActive(),
                 "Disabled or inactive observation must not fabricate drag frames");
    observations.beginDrag();
    observations.record(2.0, 0);
    observations.beginDrag();
    observations.record(3.0, 2);
    observations.clearCompleted();
    requireInput(observations.size() == 2 && observations[0].drag == observations[1].drag
                     && observations[0].vblankSeconds == 2.0 && observations[0].dispatched == 0
                     && observations[1].vblankSeconds == 3.0 && observations[1].dispatched == 2,
                 "Active observation must retain exact timestamps, empty drains, counts and drag identity");
    observations.endDrag();
    observations.record(4.0, 1);
    observations.beginDrag();
    observations.record(5.0, 1);
    observations.record(6.0, 4);
    requireInput(observations.size() == 3 && observations.droppedCount() == 1
                     && observations[2].drag != observations[1].drag && observations[2].vblankSeconds == 5.0,
                 "Deferred observation flush must keep separate drags and cap without overwriting earlier frames");
    observations.endDrag();
    observations.clearCompleted();
    requireInput(observations.size() == 0 && observations.droppedCount() == 0 && !observations.isActive(),
                 "Completed observation flush must release the bounded buffer for the next drag");
    observations.beginDrag();
    observations.record(7.0, 1);
    requireInput(observations[0].drag == 3 && observations[0].vblankSeconds == 7.0,
                 "Observation drag identity must survive completed flushes");

    std::cout << "ADI-Q input-priority wait, queue, ordering, budget, and lifetime tests passed.\n";
}
