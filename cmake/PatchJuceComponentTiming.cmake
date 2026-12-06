function(adi_patch_juce_component_timing staged_source original_source)
    file(REAL_PATH "${staged_source}" stage)
    file(REAL_PATH "${original_source}" original)
    if(stage STREQUAL original)
        message(FATAL_ERROR "ADI-Q component timing must only modify the staged JUCE dependency.")
    endif()
    set(component_file modules/juce_gui_basics/components/juce_Component.cpp)
    file(READ "${original}/${component_file}" component)
    string(REPLACE "\r\n" "\n" component "${component}")
    string(SHA256 component_hash "${component}")
    if(NOT component_hash STREQUAL "df60e918be72f50754ce61fcd6386b18a7cc415e82d163bb83e316de3f78d11e")
        message(FATAL_ERROR "ADI-Q component timing requires pristine pinned JUCE 9.0.6 Component.cpp.")
    endif()

    if(ADI_Q_UI_TIMING)
        set(old [=[namespace juce
{
]=])
        set(new [=[#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
#include <typeinfo>
#endif

namespace juce
{

#if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
bool adiQComponentUiTimingEnabled() noexcept;
void adiQRecordComponentUiTiming (const char* phase, const void* component, const void* hwnd,
                                 const char* label, int depth) noexcept;

struct ADIQComponentPaintTimingScope
{
    explicit ADIQComponentPaintTimingScope (const Component& component)
        : identity (&component), label (component.getName())
    {
        if (auto* peer = component.getPeer()) window = peer->getNativeHandle();
        if (label.isEmpty()) label = component.getTitle();
        if (label.isEmpty()) label = typeid (component).name();
        depth = currentDepth()++;
        adiQRecordComponentUiTiming ("component_paint_begin", identity, window, label.toRawUTF8(), depth);
    }

    ~ADIQComponentPaintTimingScope()
    {
        adiQRecordComponentUiTiming ("component_paint_end", identity, window, label.toRawUTF8(), depth);
        --currentDepth();
    }

    static int& currentDepth() noexcept
    {
        static thread_local int depth = 0;
        return depth;
    }

    const void* identity = nullptr;
    const void* window = nullptr;
    String label;
    int depth = 0;
};
#endif
]=])
        adi_timing_replace_once(component "${old}" "${new}")

        set(old [=[void Component::paintEntireComponent (Graphics& g, bool ignoreAlphaLevel, OpaqueLayer& opaqueLayer, ComponentPaintDiagnostics& diagnostics)
{]=])
        set(new [=[void Component::paintEntireComponent (Graphics& g, bool ignoreAlphaLevel, OpaqueLayer& opaqueLayer, ComponentPaintDiagnostics& diagnostics)
{
   #if defined (ADI_Q_UI_TIMING) && ADI_Q_UI_TIMING
    std::optional<ADIQComponentPaintTimingScope> componentTimingScope;
    if (adiQComponentUiTimingEnabled()) componentTimingScope.emplace (*this);
   #endif]=])
        adi_timing_replace_once(component "${old}" "${new}")
    endif()

    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-component-timing")
    file(MAKE_DIRECTORY "${generated}")
    file(WRITE "${generated}/component.cpp" "${component}")
    configure_file("${generated}/component.cpp" "${stage}/${component_file}" COPYONLY)
endfunction()
