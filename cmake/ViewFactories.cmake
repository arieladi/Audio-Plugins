# Extend the pinned JUCE factory for the two classes in ADI-View. Only its
# targets define ADI_VIEW_FACTORIES; other suite targets compile stock JUCE
# (or their own existing VST3 wrapper). The manifest helper uses the same table.
function(adi_stage_view_factories original output)
    set(stage "${CMAKE_BINARY_DIR}/_deps/adi-juce-9.0.6-src")
    if(NOT EXISTS "${stage}/CMakeLists.txt")
        file(COPY "${original}/" DESTINATION "${stage}" PATTERN ".git" EXCLUDE)
    endif()
    set(client "modules/juce_audio_plugin_client")
    set(header "VST3/juce_VST3ModuleInfo.h")
    set(wrapper "juce_audio_plugin_client_VST3.cpp")
    file(READ "${original}/${client}/${header}" h)
    file(READ "${original}/${client}/${wrapper}" w)
    string(REPLACE "\r\n" "\n" h "${h}")
    string(REPLACE "\r\n" "\n" w "${w}")
    string(SHA256 header_hash "${h}")
    string(SHA256 wrapper_hash "${w}")
    if(NOT header_hash STREQUAL "f60f349e452e0bca86069b85376d8e6fd39c0e2e42bb3c083a70dbff457d88a9"
       OR NOT wrapper_hash STREQUAL "85f353349c0e072f09a917f9a40f77075beca5e05b424c152bdfccd05e2fc259")
        message(FATAL_ERROR "Recheck the two-class factory against this JUCE revision.")
    endif()

    string(REPLACE "#pragma once" "#pragma once\n#include \"ProductIdentity.h\"" h "${h}")
    string(REPLACE "namespace juce\n{"
        "namespace juce\n{\nstatic VST3Interface::Id viewSendId (VST3Interface::Type type)\n{\n    return VST3Interface::jucePluginId (JucePlugin_ManufacturerCode, adi::view::sendVstCode, type);\n}\n" h "${h}")
    string(REPLACE "bool includeFlagsAndCategory) noexcept\n            : info2"
        "bool includeFlagsAndCategory, const char* displayName = JucePlugin_Name) noexcept\n            : info2" h "${h}")
    string(REPLACE "                     JucePlugin_Name," "                     displayName," h "${h}")
    set(send_entries [=[            { viewSendId (VST3Interface::Type::component), kVstAudioEffectClass, true, adi::view::sendName },
            { viewSendId (VST3Interface::Type::controller), kVstComponentControllerClass, true, adi::view::sendName },]=])
    string(REPLACE "            { VST3Interface::Type::component,     kVstAudioEffectClass,         true },"
        "            { VST3Interface::Type::component,     kVstAudioEffectClass,         true },\n${send_entries}" h "${h}")
    string(REPLACE "        memcpy (classID, JuceVST3EditController::iid, sizeof (TUID));"
        "        const auto id = getPluginInstance().getName() == adi::view::sendName ? viewSendId (VST3Interface::Type::controller) : getVST3InterfaceId (VST3Interface::Type::controller);\n        memcpy (classID, id.data(), sizeof (TUID));" w "${w}")
    string(REPLACE "static const auto currentPluginId = getVST3InterfaceId (VST3Interface::Type::component);"
        "const auto currentPluginId = audioProcessor->getName() == adi::view::sendName ? viewSendId (VST3Interface::Type::component) : getVST3InterfaceId (VST3Interface::Type::component);" w "${w}")
    set(dispatch [=[        const auto sendComponent = toSteinbergUID (viewSendId (VST3Interface::Type::component));
        const auto sendController = toSteinbergUID (viewSendId (VST3Interface::Type::controller));
        const ScopedValueSetter<bool> selected (adi::view::constructingSend, doUIDsMatch (entry.info2.cid, sendComponent));
        if (adi::view::constructingSend)
            return static_cast<Vst::IAudioProcessor*> (new JuceVST3Component (host, runLoop));
        if (doUIDsMatch (entry.info2.cid, sendController))
            return static_cast<Vst::IEditController*> (new JuceVST3EditController (host, runLoop));]=])
    string(REPLACE "        if (doUIDsMatch (entry.info2.cid, JuceVST3Component::iid))"
        "${dispatch}\n        if (doUIDsMatch (entry.info2.cid, JuceVST3Component::iid))" w "${w}")

    # configure_file preserves existing outputs' timestamps on reconfigure.
    foreach(pair IN ITEMS "h;VST3;juce_VST3ModuleInfo.h" "w;.;juce_audio_plugin_client_VST3.cpp")
        list(GET pair 0 content)
        list(GET pair 1 directory)
        list(GET pair 2 name)
        set(dest "${stage}/${client}/${directory}")
        file(WRITE "${CMAKE_BINARY_DIR}/adiv-factory.tmp" "${${content}}")
        configure_file("${CMAKE_BINARY_DIR}/adiv-factory.tmp" "${dest}/adiv_${name}" COPYONLY)
        configure_file("${original}/${client}/${directory}/${name}" "${dest}/stock_${name}" COPYONLY)
        set(alternate "")
        if(ADI_BUILD_Q AND name STREQUAL wrapper)
            set(alternate "#elif defined(ADI_Q_PATCHED_JUCE) && ADI_Q_PATCHED_JUCE\n#include \"adiq_${name}\"\n")
        endif()
        file(CONFIGURE OUTPUT "${dest}/${name}" CONTENT
"#if defined(ADI_VIEW_FACTORIES) && ADI_VIEW_FACTORIES
#include \"adiv_@name@\"
@alternate@#else
#include \"stock_@name@\"
#endif
" @ONLY)
    endforeach()
    set(${output} "${stage}" PARENT_SCOPE)
endfunction()
