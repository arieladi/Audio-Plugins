#pragma once

namespace adi
{
enum class FrameReadiness { available, pending, unavailable, failed };

class FramePresentationGate
{
public:
    template <typename Poll>
    bool canPaint(Poll&& poll)
    {
        if (permit || fallback)
            return true;

        switch (poll())
        {
            case FrameReadiness::available:
                permit = true;
                return true;
            case FrameReadiness::pending:
                return false;
            case FrameReadiness::unavailable:
            case FrameReadiness::failed:
                fallback = true;
                return true;
        }

        return false;
    }

    void presented(bool succeeded) noexcept
    {
        if (succeeded)
            permit = false;
    }

    void reset() noexcept
    {
        permit = false;
        fallback = false;
    }

private:
    bool permit = false;
    bool fallback = false;
};
}
