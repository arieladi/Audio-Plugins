function(adi_patch_juce_input_priority staged_source original_source)
    file(REAL_PATH "${staged_source}" stage)
    file(REAL_PATH "${original_source}" original)
    if(stage STREQUAL original)
        message(FATAL_ERROR "ADI-Q input priority must only modify the staged JUCE dependency.")
    endif()
    set(native modules/juce_gui_basics/native)
    set(windowing_file "${native}/juce_Windowing_windows.cpp")
    set(vblank_file "${native}/juce_VBlank_windows.cpp")
    file(READ "${original}/${windowing_file}" pristine_windowing)
    file(READ "${original}/${vblank_file}" vblank)
    string(REPLACE "\r\n" "\n" pristine_windowing "${pristine_windowing}")
    string(REPLACE "\r\n" "\n" vblank "${vblank}")
    string(SHA256 windowing_hash "${pristine_windowing}")
    string(SHA256 vblank_hash "${vblank}")
    if(NOT windowing_hash STREQUAL "a800ea0ff15683a3ef37a25b25e1bb1abc007f7bda1a88aafba68eeb51a78ae3"
       OR NOT vblank_hash STREQUAL "a5d5c24c9ff8bd61b7d83e02f1e408f7ba8f6ae495b4305ca0e9080137f218de")
        message(FATAL_ERROR "ADI-Q input priority requires pristine pinned JUCE 9.0.6 native sources.")
    endif()

    file(READ "${stage}/${windowing_file}" windowing)
    string(REPLACE "\r\n" "\n" windowing "${windowing}")
    if(ADI_Q_UI_TIMING)
        set(old [=[namespace juce
{

#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING]=])
    else()
        set(old [=[namespace juce
{

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE]=])
    endif()
    set(new "#include \"adi_PendingMouseMovePump.h\"\n#include \"adi_InputDrainObservation.h\"\n\n${old}")
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[    void onVBlank (double timestampSec) override
    {
        callVBlankListeners (timestampSec);

        if (renderContext != nullptr)
            renderContext->onVBlank();
    }]=])
    if(ADI_Q_UI_TIMING)
        string(REPLACE "        callVBlankListeners (timestampSec);"
            "       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING\n        adiQRecordNativeUiTiming (\"native_vblank\", hwnd, timestampSec);\n       #endif\n        callVBlankListeners (timestampSec);"
            old "${old}")
    endif()
    set(new [=[    void onVBlank (double timestampSec) override
    {
       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        adiQRecordNativeUiTiming ("native_vblank", hwnd, timestampSec);
       #endif
        const WeakReference<Component> lifetime (&component);
        const auto expectedWindow = hwnd;
        const auto remainsValid = [this, lifetime, expectedWindow]
        {
            return lifetime != nullptr && isValidPeer (this)
                && lifetime->getPeer() == this && getOwnerOfWindow (expectedWindow) == this;
        };
        dispatchPendingMouseMovesBeforePaint (timestampSec, remainsValid);
        if (! remainsValid()) return;
        callVBlankListeners (timestampSec);
        if (! remainsValid()) return;

        if (renderContext != nullptr)
            renderContext->onVBlank();
    }

    template <typename RemainsValid>
    void dispatchPendingMouseMovesBeforePaint (double timestampSec, const RemainsValid& remainsValid)
    {
        static const bool enabled = SystemStats::getEnvironmentVariable ("ADI_Q_UI_INPUT_PRIORITY", "1") != "0";
        static thread_local bool dispatching = false;
        if (! enabled || dispatching || ! MessageManager::getInstance()->isThisTheMessageThread()
            || ! isDragging || GetCapture() != hwnd || renderContext == nullptr
            || std::strcmp (renderContext->getName(), "Direct2D") != 0)
            return;

        const auto expectedWindow = hwnd;
        const ScopedValueSetter<bool> dispatchScope (dispatching, true);
       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        adiQRecordNativeUiTiming ("native_input_drain_begin", expectedWindow, 0.0);
       #endif
        const auto remainsCaptured = [&]
        {
            return remainsValid() && GetCapture() == expectedWindow && isDragging;
        };
        const auto peek = [expectedWindow] (MSG& message)
        {
            const auto available = PeekMessageW (&message, nullptr, 0, 0, PM_NOREMOVE | PM_NOYIELD | PM_QS_INPUT) != 0;
           #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
            constexpr auto buttons = MK_LBUTTON | MK_MBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
            if (available && (message.hwnd != expectedWindow || message.message != WM_MOUSEMOVE
                              || (message.wParam & buttons) == 0))
                adiQRecordNativeUiTiming ("native_input_barrier", message.hwnd, static_cast<double> (message.message));
           #endif
            return available;
        };
        const auto eligible = [expectedWindow] (const MSG& message)
        {
            constexpr auto buttons = MK_LBUTTON | MK_MBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
            return message.hwnd == expectedWindow && message.message == WM_MOUSEMOVE
                && (message.wParam & buttons) != 0;
        };
        const auto ready = adi::waitForPendingMouseMove<MSG> (
            peek, eligible,
            [expectedWindow]
            {
                struct DeadlineTimer
                {
                    HANDLE handle = CreateWaitableTimerExW (nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                            TIMER_MODIFY_STATE | SYNCHRONIZE);
                   #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                    DWORD error = handle == nullptr ? GetLastError() : ERROR_SUCCESS;
                   #endif
                    ~DeadlineTimer() { if (handle != nullptr) CloseHandle (handle); }
                };
                static thread_local DeadlineTimer deadline;
                if (deadline.handle == nullptr)
                {
                   #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                    adiQRecordNativeUiTiming ("native_input_wait_unavailable", expectedWindow, static_cast<double> (deadline.error));
                   #endif
                    return false;
                }
                LARGE_INTEGER dueTime;
                dueTime.QuadPart = -10000;
                if (SetWaitableTimerEx (deadline.handle, &dueTime, 0, nullptr, nullptr, nullptr, 0) == 0)
                {
                   #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                    const auto error = GetLastError();
                    adiQRecordNativeUiTiming ("native_input_wait_error", expectedWindow, static_cast<double> (error));
                   #endif
                    return false;
                }
               #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                const auto started = Time::getMillisecondCounterHiRes();
                adiQRecordNativeUiTiming ("native_input_wait_begin", expectedWindow, 1.0);
               #endif
                const auto result = MsgWaitForMultipleObjectsEx (1, &deadline.handle, INFINITE, QS_INPUT | QS_SENDMESSAGE,
                                                                 MWMO_INPUTAVAILABLE);
               #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                const auto error = result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
                const auto elapsed = Time::getMillisecondCounterHiRes() - started;
               #endif
                CancelWaitableTimer (deadline.handle);
               #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                adiQRecordNativeUiTiming ("native_input_wait_end", expectedWindow, static_cast<double> (result));
                adiQRecordNativeUiTiming ("native_input_wait_elapsed", expectedWindow, elapsed);
                if (result == WAIT_FAILED)
                    adiQRecordNativeUiTiming ("native_input_wait_error", expectedWindow, static_cast<double> (error));
               #endif
                return result != WAIT_FAILED;
            },
            remainsCaptured);
        const auto count = ready ? adi::dispatchPendingMouseMoves<MSG> (
            peek, eligible,
            [expectedWindow, &remainsCaptured] (MSG& message)
            {
                if (PeekMessageW (&message, expectedWindow, WM_MOUSEMOVE, WM_MOUSEMOVE,
                                  PM_REMOVE | PM_NOYIELD | PM_QS_INPUT) == 0)
                    return false;
                if (message.message == WM_QUIT)
                {
                    PostQuitMessage (static_cast<int> (message.wParam));
                    return false;
                }
                constexpr auto buttons = MK_LBUTTON | MK_MBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
                if (! remainsCaptured() || message.hwnd != expectedWindow || message.message != WM_MOUSEMOVE
                    || (message.wParam & buttons) == 0)
                {
                   #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                    adiQRecordNativeUiTiming ("native_input_suppressed", message.hwnd, static_cast<double> (message.message));
                   #endif
                    return false;
                }
                return true;
            },
            [] (const MSG& message) { DispatchMessageW (&message); },
            remainsCaptured,
            [] { return Time::getMillisecondCounterHiRes(); }) : 0;
       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        adiQRecordNativeUiTiming ("native_input_drain_end", expectedWindow, static_cast<double> (count));
       #endif
        if (remainsValid() && inputDrainStats != nullptr)
            inputDrainStats->record (timestampSec, count);

        if (count > 0 && remainsValid() && renderContext != nullptr
            && std::strcmp (renderContext->getName(), "Direct2D") == 0)
        {
           #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
            adiQRecordNativeUiTiming ("native_input_invalidation_collect", expectedWindow, static_cast<double> (count));
           #endif
            renderContext->handlePaintMessage();
        }
    }]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[class HWNDComponentPeer final : public ComponentPeer]=])
    set(new [=[class ADIQInputDrainStats final : private AsyncUpdater
{
public:
    static std::unique_ptr<ADIQInputDrainStats> create()
    {
        if (SystemStats::getEnvironmentVariable ("ADI_Q_UI_INPUT_STATS", "0") != "1")
            return {};
        return std::make_unique<ADIQInputDrainStats>();
    }

    ~ADIQInputDrainStats() override
    {
        cancelPendingUpdate();
        observations.endDrag();
        writeCompleted ("editor_close");
    }

    void beginDrag (HWND window)
    {
        nativeWindow = window;
        observations.beginDrag();
    }

    void record (double vblankSeconds, int count) noexcept
    {
        observations.record (vblankSeconds, count);
    }

    void endDrag()
    {
        if (! observations.isActive()) return;
        observations.endDrag();
        triggerAsyncUpdate();
    }

private:
    void handleAsyncUpdate() override
    {
        if (! observations.isActive())
            writeCompleted ("mouse_up_or_capture_end");
    }

    void writeCompleted (const char* reason)
    {
        if (observations.isActive() || observations.size() == 0) return;
        const auto directory = File::getSpecialLocation (File::windowsLocalAppData)
            .getChildFile ("ADI/ADI-Q/Logs");
        if (directory.createDirectory().failed()) return;
        const auto file = directory.getNonexistentChildFile (
            "input-drain-" + Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S")
                + "-" + String (static_cast<int64> (GetCurrentProcessId()))
                + "-" + String::toHexString (reinterpret_cast<pointer_sized_int> (nativeWindow)),
            ".csv", false);
        const auto stream = file.createOutputStream();
        if (stream == nullptr || stream->failedToOpen()) return;
        *stream << "# ADI-Q input-drain observation; end=" << reason
                << "; capacity=4096; recorded=" << String (static_cast<int64> (observations.size()))
                << "; dropped=" << String (static_cast<int64> (observations.droppedCount()))
                << "; vblank_seconds=JUCE VBlank timestamp; stationary frames are included\n"
                << "vblank_seconds,drag,drain_count\n";
        for (std::size_t index = 0; index < observations.size(); ++index)
        {
            const auto& observation = observations[index];
            *stream << String (observation.vblankSeconds, 9) << ","
                    << String (observation.drag) << "," << String (observation.dispatched) << "\n";
        }
        stream->flush();
        if (stream->getStatus().wasOk())
            observations.clearCompleted();
    }

    adi::InputDrainObservationBuffer<> observations;
    HWND nativeWindow = nullptr;
};

class HWNDComponentPeer final : public ComponentPeer]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[    ~HWNDComponentPeer() override
    {
]=])
    set(new [=[    ~HWNDComponentPeer() override
    {
        inputDrainStats.reset();
]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[private:
    HWND hwnd, parentToAddTo;]=])
    set(new [=[private:
    std::unique_ptr<ADIQInputDrainStats> inputDrainStats = ADIQInputDrainStats::create();
    HWND hwnd, parentToAddTo;]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[            isDragging = true;

            doMouseEvent]=])
    set(new [=[            isDragging = true;
            if (inputDrainStats != nullptr) inputDrainStats->beginDrag (hwnd);

            doMouseEvent]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[        const bool wasDragging = std::exchange (isDragging, false);]=])
    set(new [=[        const bool wasDragging = std::exchange (isDragging, false);
        if (inputDrainStats != nullptr) inputDrainStats->endDrag();]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[            case WM_NCMOUSEMOVE:
            case WM_MOUSEMOVE:
                return doMouseMove (lParam, false, message == WM_MOUSEMOVE ? WindowArea::client : WindowArea::nonclient).value_or (0);]=])
    set(new [=[            case WM_NCMOUSEMOVE:
            case WM_MOUSEMOVE:
               #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                adiQRecordNativeUiTiming (message == WM_MOUSEMOVE ? "native_wm_mousemove" : "native_wm_ncmousemove", hwnd, static_cast<double> (GetMessageTime()));
               #endif
                return doMouseMove (lParam, false, message == WM_MOUSEMOVE ? WindowArea::client : WindowArea::nonclient).value_or (0);]=])
    adi_timing_replace_once(windowing "${old}" "${new}")

    set(old [=[        for (auto& listener : listeners)
            listener.get().onVBlank (timestampSec);

        state &= ~flagPaintPending;]=])
    set(new [=[        const WeakReference<VBlankThread> lifetime (this);
        const auto pendingListeners = listeners;
        for (const auto& listener : pendingListeners)
        {
            if (hasListener (listener.get()))
                listener.get().onVBlank (timestampSec);
            if (lifetime == nullptr) return;
        }

        state &= ~flagPaintPending;]=])
    adi_timing_replace_once(vblank "${old}" "${new}")
    set(old [=[    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VBlankThread)
    JUCE_DECLARE_NON_MOVEABLE (VBlankThread)]=])
    set(new [=[    JUCE_DECLARE_WEAK_REFERENCEABLE (VBlankThread)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VBlankThread)
    JUCE_DECLARE_NON_MOVEABLE (VBlankThread)]=])
    adi_timing_replace_once(vblank "${old}" "${new}")
    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-native-input-priority")
    file(MAKE_DIRECTORY "${generated}")
    file(WRITE "${generated}/windowing.cpp" "${windowing}")
    configure_file("${generated}/windowing.cpp" "${stage}/${windowing_file}" COPYONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/PendingMouseMovePump.h"
        "${stage}/${native}/adi_PendingMouseMovePump.h" COPYONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/InputDrainObservation.h"
        "${stage}/${native}/adi_InputDrainObservation.h" COPYONLY)

    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-native-input-priority")
    file(MAKE_DIRECTORY "${generated}")
    file(WRITE "${generated}/vblank.cpp" "${vblank}")
    configure_file("${generated}/vblank.cpp" "${stage}/${vblank_file}" COPYONLY)
endfunction()
