function(adi_patch_juce_frame_pacing staged_source original_source)
    file(REAL_PATH "${staged_source}" stage)
    file(REAL_PATH "${original_source}" original)
    if(stage STREQUAL original)
        message(FATAL_ERROR "ADI-Q frame pacing must only modify the staged dependency.")
    endif()
    set(native modules/juce_gui_basics/native)
    set(relative "${native}/juce_Direct2DHwndContext_windows.cpp")
    file(READ "${original}/${relative}" pristine)
    string(REPLACE "\r\n" "\n" pristine "${pristine}")
    string(SHA256 pristine_hash "${pristine}")
    if(NOT pristine_hash STREQUAL "8d344607882080af65c831154a6df407c5b287c863a5b3b2ba44f050be16095f")
        message(FATAL_ERROR "ADI-Q frame pacing requires the pinned JUCE 9.0.6 renderer; found ${pristine_hash}.")
    endif()
    file(READ "${stage}/${relative}" present)
    string(REPLACE "\r\n" "\n" present "${present}")

    adi_timing_replace_once(present "namespace juce\n{" "#include \"adi_FramePresentationGate.h\"\n\nnamespace juce\n{")
    # JUCE 9.0.6 owns the swap-chain event and checks it once before paint.
    # Retain Q's fail-open handling and consume the paint permit on successful
    # snapshot presents as well as normal frames, without waiting twice.
    set(old [=[        chain2->SetMaximumFrameLatency (1);
        event.reset (chain2->GetFrameLatencyWaitableObject());]=])
    set(new [=[        if (SUCCEEDED (chain2->SetMaximumFrameLatency (1)))
            event.reset (chain2->GetFrameLatencyWaitableObject());]=])
    adi_timing_replace_once(present "${old}" "${new}")
    set(old [=[        ready &= swap.canPresent();
        ready &= compositionTree.has_value();]=])
    set(new [=[        ready &= compositionTree.has_value();
        if (ready)
        {
            ready = swap.canPresent();
           #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
            adiQRecordNativeUiTiming ("native_frame_readiness", hwnd, ready ? 1.0 : 0.0);
           #endif
        }]=])
    adi_timing_replace_once(present "${old}" "${new}")
    set(old [=[        didWait = didWait || event == nullptr || (WaitForSingleObjectEx (event.get(), 0, true) == WAIT_OBJECT_0);
        return didWait;]=])
    set(new [=[        return presentationGate.canPaint ([this]
        {
            if (event == nullptr) return adi::FrameReadiness::unavailable;
            switch (WaitForSingleObject (event.get(), 0))
            {
                case WAIT_OBJECT_0: return adi::FrameReadiness::available;
                case WAIT_TIMEOUT: return adi::FrameReadiness::pending;
                default: return adi::FrameReadiness::failed;
            }
        });]=])
    adi_timing_replace_once(present "${old}" "${new}")
    adi_timing_replace_once(present "        didWait = false;" "        presentationGate.presented (true);")
    adi_timing_replace_once(present "    bool didWait = false;" "    mutable adi::FramePresentationGate presentationGate;")
    adi_timing_replace_once(present "    void didPresent()" "    void didPresent() const")
    set(old [=[        swap.getChain()->Present (0, DXGI_PRESENT_DO_NOT_WAIT);]=])
    string(LENGTH "${present}" before_length)
    string(LENGTH "${old}" snapshot_length)
    string(REPLACE "${old}" "" without_snapshots "${present}")
    string(LENGTH "${without_snapshots}" after_length)
    math(EXPR expected_length "2 * ${snapshot_length}")
    math(EXPR replaced_length "${before_length} - ${after_length}")
    if(NOT replaced_length EQUAL expected_length)
        message(FATAL_ERROR "ADI-Q frame pacing expected exactly two snapshot presentation calls.")
    endif()
    string(REPLACE "${old}" "        if (SUCCEEDED (swap.getChain()->Present (0, DXGI_PRESENT_DO_NOT_WAIT))) swap.didPresent();" present "${present}")

    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-native-frame-pacing")
    file(MAKE_DIRECTORY "${generated}")
    file(WRITE "${generated}/present.cpp" "${present}")
    configure_file("${generated}/present.cpp" "${stage}/${relative}" COPYONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/FramePresentationGate.h"
        "${stage}/${native}/adi_FramePresentationGate.h" COPYONLY)
endfunction()
