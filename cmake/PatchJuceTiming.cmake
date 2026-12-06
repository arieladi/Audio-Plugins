function(adi_timing_replace_once variable original replacement)
    set(source "${${variable}}")
    string(LENGTH "${source}" source_length)
    string(LENGTH "${original}" original_length)
    string(REPLACE "${original}" "" removed "${source}")
    string(LENGTH "${removed}" removed_length)
    math(EXPR matched_length "${source_length} - ${removed_length}")
    if(NOT matched_length EQUAL original_length)
        message(FATAL_ERROR "ADI-Q JUCE timing patch expected exactly one matching source block.")
    endif()
    string(REPLACE "${original}" "${replacement}" patched "${source}")
    set(${variable} "${patched}" PARENT_SCOPE)
endfunction()

function(adi_patch_juce_timing staged_source original_source)
    file(REAL_PATH "${staged_source}" stage)
    file(REAL_PATH "${original_source}" original)
    if(stage STREQUAL original)
        message(FATAL_ERROR "ADI-Q JUCE timing instrumentation must only modify the staged dependency.")
    endif()
    set(native modules/juce_gui_basics/native)
    set(windowing_file "${native}/juce_Windowing_windows.cpp")
    set(present_file "${native}/juce_Direct2DHwndContext_windows.cpp")
    file(READ "${original}/${windowing_file}" windowing)
    file(READ "${original}/${present_file}" present)
    string(REPLACE "\r\n" "\n" windowing "${windowing}")
    string(REPLACE "\r\n" "\n" present "${present}")
    string(SHA256 windowing_hash "${windowing}")
    string(SHA256 present_hash "${present}")
    if(NOT windowing_hash STREQUAL "a800ea0ff15683a3ef37a25b25e1bb1abc007f7bda1a88aafba68eeb51a78ae3"
       OR NOT present_hash STREQUAL "8d344607882080af65c831154a6df407c5b287c863a5b3b2ba44f050be16095f")
        message(FATAL_ERROR "ADI-Q JUCE timing patch requires pristine pinned 9.0.6 native sources; found ${windowing_hash} and ${present_hash}.")
    endif()

    if(ADI_Q_UI_TIMING)
        set(old [=[namespace juce
{

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE]=])
        set(new [=[namespace juce
{

#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
void adiQRecordNativeUiTiming (const char* phase, const void* context, double detail) noexcept;

struct ADIQNativeUiTimingScope
{
    ADIQNativeUiTimingScope (const char* begin, const char* end, const void* nativeContext) noexcept
        : endPhase (end), context (nativeContext)
    {
        adiQRecordNativeUiTiming (begin, context, 0.0);
    }

    ~ADIQNativeUiTimingScope()
    {
        adiQRecordNativeUiTiming (endPhase, context, 0.0);
    }

    const char* endPhase;
    const void* context;
};
#endif

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE]=])
        adi_timing_replace_once(windowing "${old}" "${new}")

        set(old [=[    void onVBlank (double timestampSec) override
    {
        callVBlankListeners (timestampSec);]=])
        set(new [=[    void onVBlank (double timestampSec) override
    {
       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        adiQRecordNativeUiTiming ("native_vblank", hwnd, timestampSec);
       #endif
        callVBlankListeners (timestampSec);]=])
        adi_timing_replace_once(windowing "${old}" "${new}")

        set(old [=[            case WM_PAINT:
                handlePaintMessage();]=])
        set(new [=[            case WM_PAINT:
               #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                adiQRecordNativeUiTiming ("native_wm_paint", hwnd, 0.0);
               #endif
                handlePaintMessage();]=])
        adi_timing_replace_once(windowing "${old}" "${new}")

        set(old [=[    void onVBlank() override
    {
        if (! std::exchange (schedulePaintOnVblank, false))
            return;

        auto dc = GetDC (peer.getHWND());]=])
        set(new [=[    void onVBlank() override
    {
        if (! std::exchange (schedulePaintOnVblank, false))
            return;

       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        const ADIQNativeUiTimingScope timingScope { "native_gdi_paint_begin", "native_gdi_paint_end", peer.getHWND() };
       #endif
        auto dc = GetDC (peer.getHWND());]=])
        adi_timing_replace_once(windowing "${old}" "${new}")

        set(old [=[    void performAnyPendingRepaintsNow() override
    {
        if (! peer.getComponent().isVisible())]=])
        set(new [=[    void performAnyPendingRepaintsNow() override
    {
       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        const ADIQNativeUiTimingScope timingScope { "native_gdi_flush_begin", "native_gdi_flush_end", peer.getHWND() };
       #endif
        if (! peer.getComponent().isVisible())]=])
        adi_timing_replace_once(windowing "${old}" "${new}")

        set(old [=[            if (auto* ctx = direct2DContext->startFrame ((float) peer.getPlatformScaleFactor()))
            {
                peer.handlePaint (*ctx);]=])
        set(new [=[            if (auto* ctx = direct2DContext->startFrame ((float) peer.getPlatformScaleFactor()))
            {
               #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
                const ADIQNativeUiTimingScope timingScope { "native_d2d_paint_begin", "native_d2d_paint_end", peer.getHWND() };
               #endif
                peer.handlePaint (*ctx);]=])
        adi_timing_replace_once(windowing "${old}" "${new}")

        set(old [=[namespace juce
{

using WindowsScopedEvent]=])
        set(new [=[namespace juce
{

#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
void adiQRecordNativeUiTiming (const char* phase, const void* context, double detail) noexcept;
#endif

using WindowsScopedEvent]=])
        adi_timing_replace_once(present "${old}" "${new}")

        set(old [=[        const auto hr = swap.getChain()->Present1 (swap.presentSyncInterval,
                                                   swap.presentFlags,
                                                   &params);
        if (FAILED (hr))]=])
        set(new [=[       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        adiQRecordNativeUiTiming ("native_dxgi_present_begin", hwnd, static_cast<double> (swap.presentSyncInterval));
       #endif
        const auto hr = swap.getChain()->Present1 (swap.presentSyncInterval,
                                                   swap.presentFlags,
                                                   &params);
       #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
        adiQRecordNativeUiTiming ("native_dxgi_present_end", hwnd, static_cast<double> (hr));
       #endif
        if (FAILED (hr))]=])
        adi_timing_replace_once(present "${old}" "${new}")
    endif()

    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-native-timing")
    file(MAKE_DIRECTORY "${generated}")
    file(WRITE "${generated}/windowing.cpp" "${windowing}")
    file(WRITE "${generated}/present.cpp" "${present}")
    configure_file("${generated}/windowing.cpp" "${stage}/${windowing_file}" COPYONLY)
    configure_file("${generated}/present.cpp" "${stage}/${present_file}" COPYONLY)
endfunction()
