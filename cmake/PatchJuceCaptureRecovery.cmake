function(adi_patch_juce_capture_recovery staged_source original_source)
    file(REAL_PATH "${staged_source}" stage)
    file(REAL_PATH "${original_source}" original)
    if(stage STREQUAL original)
        message(FATAL_ERROR "ADI-Q capture recovery must only modify the staged dependency.")
    endif()
    set(native modules/juce_gui_basics/native)
    set(relative "${native}/juce_Windowing_windows.cpp")
    file(READ "${original}/${relative}" pristine)
    string(REPLACE "\r\n" "\n" pristine "${pristine}")
    string(SHA256 pristine_hash "${pristine}")
    if(NOT pristine_hash STREQUAL "a800ea0ff15683a3ef37a25b25e1bb1abc007f7bda1a88aafba68eeb51a78ae3")
        message(FATAL_ERROR "ADI-Q capture recovery requires pristine pinned JUCE 9.0.6 native sources.")
    endif()
    file(READ "${stage}/${relative}" windowing)
    string(REPLACE "\r\n" "\n" windowing "${windowing}")
    adi_timing_replace_once(windowing "#include \"adi_PendingMouseMovePump.h\""
        "#include \"adi_MouseCaptureRecovery.h\"\n#include \"adi_PendingMouseMovePump.h\"")
    set(old [=[        // If this is the first event after receiving both a MOUSEACTIVATE and a SETFOCUS, then
        // process the postponed focus update.]=])
    set(new [=[        if (inputSourceType == MouseInputSource::InputSourceType::mouse)
        {
            const auto source = Desktop::getInstance().getMainMouseSource();
            const auto* captured = source.getComponentUnderMouse();
            const auto hasCapturedPeer = captured != nullptr && captured->getPeer() != nullptr;
            if (! adi::recoverAbandonedMouseDown (isDragging, source.isDragging(), hasCapturedPeer,
                    [this, inputSourceType]
                    {
                        handleMouseEvent (inputSourceType, MouseInputSource::offscreenMousePos,
                                          ModifierKeys::getCurrentModifiers().withoutMouseButtons(),
                                          MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation,
                                          getMouseEventTime(), {});
                    },
                    [this] { return isValidPeer (this); }))
                return;
        }

        // If this is the first event after receiving both a MOUSEACTIVATE and a SETFOCUS, then
        // process the postponed focus update.]=])
    adi_timing_replace_once(windowing "${old}" "${new}")
    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-native-capture-recovery")
    file(MAKE_DIRECTORY "${generated}")
    file(WRITE "${generated}/windowing.cpp" "${windowing}")
    configure_file("${generated}/windowing.cpp" "${stage}/${relative}" COPYONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/MouseCaptureRecovery.h"
        "${stage}/${native}/adi_MouseCaptureRecovery.h" COPYONLY)
endfunction()
