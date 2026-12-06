#include "../../../cmake/FramePresentationGate.h"

#include <iostream>
#include <stdexcept>

namespace
{
void requireFrame(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}
}

void runADIQFramePresentationTests()
{
    adi::FramePresentationGate gate;
    int polls = 0;
    auto readiness = adi::FrameReadiness::pending;
    const auto poll = [&]
    {
        ++polls;
        return readiness;
    };

    requireFrame(!gate.canPaint(poll) && polls == 1, "Pending first frame must defer without waiting or spinning");
    readiness = adi::FrameReadiness::available;
    requireFrame(gate.canPaint(poll) && polls == 2, "First frame must acquire a presentation permit");
    readiness = adi::FrameReadiness::pending;
    requireFrame(gate.canPaint(poll) && polls == 2, "Aborted paint or same-chain resize must retain the permit");
    gate.presented(false);
    requireFrame(gate.canPaint(poll) && polls == 2, "Failed Present must permit retry without consuming an extra signal");
    gate.presented(false);
    requireFrame(gate.canPaint(poll) && polls == 2, "Repeated failed Present must retain the same permit");
    gate.presented(true);
    requireFrame(!gate.canPaint(poll) && polls == 3, "Successful Present must consume the permit");
    readiness = adi::FrameReadiness::available;
    requireFrame(gate.canPaint(poll) && polls == 4, "Next available frame must render");
    gate.presented(true);
    readiness = adi::FrameReadiness::pending;
    for (int frame = 0; frame < 3; ++frame)
        requireFrame(!gate.canPaint(poll), "Backlog must defer rather than enqueue another frame");
    readiness = adi::FrameReadiness::available;
    requireFrame(gate.canPaint(poll), "A drained queue must resume without a sticky blocked state");

    gate.reset();
    readiness = adi::FrameReadiness::failed;
    requireFrame(gate.canPaint(poll), "A broken wait handle must fail open");
    const auto failedPolls = polls;
    gate.presented(true);
    requireFrame(gate.canPaint(poll) && polls == failedPolls, "Failed wait handle must not be retried every frame");

    gate.reset();
    readiness = adi::FrameReadiness::unavailable;
    requireFrame(gate.canPaint(poll), "Unsupported pacing must preserve the renderer fallback");
    const auto unavailablePolls = polls;
    requireFrame(gate.canPaint(poll) && polls == unavailablePolls, "Unsupported pacing must not poll repeatedly");

    gate.reset();
    readiness = adi::FrameReadiness::pending;
    requireFrame(!gate.canPaint(poll), "New swap chain must not inherit a prior permit or fallback");
    readiness = adi::FrameReadiness::available;
    requireFrame(gate.canPaint(poll), "Recreated swap chain must reacquire its first frame permit");

    gate.reset();
    gate.presented(true);
    gate.presented(true);
    readiness = adi::FrameReadiness::pending;
    requireFrame(!gate.canPaint(poll), "Snapshot-style Present without a prior permit must not bypass the next wait");
    readiness = adi::FrameReadiness::available;
    requireFrame(gate.canPaint(poll), "Normal painting must resume after snapshot-style presentations");

    std::cout << "PASS frame presentation gate: first frame, backlog, retry, resize permit, failure fallback and reset\n";
}
