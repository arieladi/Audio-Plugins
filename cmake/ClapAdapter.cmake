# Only opted-in suite targets use a generated wrapper. Other JUCE processors
# continue to compile the adapter's original source.
function(adi_configure_checked_clap target)
    get_target_property(adapter_root clap_juce_sources CLAP_JUCE_SOURCE_DIR)
    get_property(original_source TARGET clap_juce_sources PROPERTY ADI_ORIGINAL_WRAPPER)
    if(NOT original_source)
        get_target_property(original_source clap_juce_sources INTERFACE_SOURCES)
        set_property(TARGET clap_juce_sources PROPERTY ADI_ORIGINAL_WRAPPER "${original_source}")
        set_property(TARGET clap_juce_sources PROPERTY INTERFACE_SOURCES
            "$<IF:$<BOOL:$<TARGET_PROPERTY:ADI_CLAP_WRAPPER>>,$<TARGET_PROPERTY:ADI_CLAP_WRAPPER>,${original_source}>")
    endif()
    set(wrapper "${adapter_root}/src/wrapper/clap-juce-wrapper.cpp")
    file(READ "${wrapper}" implementation)
    string(REPLACE "\r\n" "\n" implementation "${implementation}")
    string(SHA256 original_hash "${implementation}")
    if(NOT original_hash STREQUAL "ec14608e66770b6d097744a6a7b9c493fcd1cdb7a6e18ce71197715f0e1c85d6")
        message(FATAL_ERROR "Unexpected CLAP adapter version in ${wrapper}.")
    endif()

    cmake_parse_arguments(wrapper_options "" "DISPLAY_NAME" "" ${ARGN})
    if(DEFINED wrapper_options_DISPLAY_NAME)
        # A CLAP session restores the stable factory ID. Its display label can
        # differ from the legacy name used to locate old VST3 instances.
        string(REPLACE "JucePlugin_Name," "\"${wrapper_options_DISPLAY_NAME}\","
            implementation "${implementation}")
    endif()

    string(REPLACE "#include <juce_gui_basics/juce_gui_basics.h>"
        "#include <juce_gui_basics/juce_gui_basics.h>\n#include \"CheckedStateProcessor.h\"\n#include <limits>"
        implementation "${implementation}")
    set(load [=[        auto* checked = dynamic_cast<adi::CheckedStateProcessor*>(processor.get());
        const auto size = chunkMemory.getSize();
        const bool accepted = checked != nullptr
            && size <= static_cast<size_t>((std::numeric_limits<int>::max)())
            && checked->restoreState(chunkMemory.getData(), static_cast<int>(size));
        chunkMemory.reset();
        if (!accepted)
            return false;]=])
    string(REPLACE
        "        // JUCE has no way to report an unstream error; setStateInformation is void\n        // So we just have to assume it works.\n        processor->setStateInformation(chunkMemory.getData(), (int)chunkMemory.getSize());\n        chunkMemory.reset();"
        "${load}" implementation "${implementation}")
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../Shared")

    if("LIMITER" IN_LIST ARGN)
        set(port_headers "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../FX/ADI-L/Source/Clap")
        target_include_directories(${target} PRIVATE "${port_headers}")
        string(REPLACE "#include \"CheckedStateProcessor.h\""
            "#include \"CheckedStateProcessor.h\"\n#include \"SpeakerPorts.h\"" implementation "${implementation}")
        string(FIND "${implementation}" "    bool audioPortsInfo(" port_start)
        string(FIND "${implementation}" "    bool implementsNotePorts()" port_end)
        if(port_start LESS 0 OR port_end LESS port_start)
            message(FATAL_ERROR "Cannot locate CLAP speaker port methods.")
        endif()
        string(SUBSTRING "${implementation}" 0 ${port_start} before_ports)
        string(SUBSTRING "${implementation}" ${port_end} -1 after_ports)
        set(implementation "${before_ports}#include \"SpeakerPortMethods.inc\"\n\n${after_ports}")
        # Bind host speaker order at the bus pointer boundary; keep the DSP's channel groups native.
        foreach(direction inputs outputs)
            string(REPLACE "process->audio_${direction}[idx].data32[ch] + n"
                "process->audio_${direction}[idx].data32[speakerOrder[ch]] + n"
                implementation "${implementation}")
        endforeach()
        # JUCE stores up to 31 channel pointers inline. Size the view during activation
        # so a 16-speaker main plus external key does not allocate inside process().
        string(REPLACE "    bool cacheHostCanUseThreadCheck{false};"
            "    juce::AudioBuffer<float> speakerBuffer;\n    bool cacheHostCanUseThreadCheck{false};"
            implementation "${implementation}")
        string(REPLACE "        processor->prepareToPlay(sampleRate, (int)maxFrameCount);"
            "        speakerBuffer.setSize(processor->getTotalNumInputChannels(), 1);\n        processor->prepareToPlay(sampleRate, (int)maxFrameCount);"
            implementation "${implementation}")
        string(REPLACE "juce::AudioBuffer<float> buffer(busses.data(), (int)totalChans,\n                                                numSamplesToProcess);"
            "auto& buffer = speakerBuffer;\n                buffer.setDataToReferTo(busses.data(), (int)totalChans, numSamplesToProcess);"
            implementation "${implementation}")
        string(REPLACE "    std::unordered_map<clap_id, JUCEParameterVariant> paramPtrByClapID;"
            "    std::vector<float> factoryDefaults;\n    std::unordered_map<clap_id, JUCEParameterVariant> paramPtrByClapID;"
            implementation "${implementation}")
        string(REPLACE "            clapIDByParamPtr[juceParam] = clapID;"
            "            factoryDefaults.push_back(juceParam->getValue());\n            clapIDByParamPtr[juceParam] = clapID;"
            implementation "${implementation}")
        string(REPLACE "paramVariant.processorParam->getDefaultValue()" "factoryDefaults[paramIndex]"
            implementation "${implementation}")
        string(REPLACE "uint32_t maxFrameCount) noexcept override\n    {\n        juce::ignoreUnused(minFrameCount);"
            "uint32_t maxFrameCount) noexcept override try\n    {\n        juce::ignoreUnused(minFrameCount);"
            implementation "${implementation}")
        set(handler [=[    catch (...)
    {
        insideActivate = false;
        latencyChangedDuringActivate = false;
        processor->releaseResources();
        return false;
    }

    void deactivate() noexcept override]=])
        string(REPLACE "    void deactivate() noexcept override" "${handler}" implementation "${implementation}")
    endif()

    if("VIEW_SEND" IN_LIST ARGN)
        string(REPLACE "bool implementsParams() const noexcept override { return true; }"
            "bool implementsParams() const noexcept override { return !allClapIDs.empty(); }" implementation "${implementation}")
        string(REPLACE "            processor->updateTrackProperties(juceTrackInfo);"
            "            if (auto* view = dynamic_cast<adi::view::HostTrackRole*>(processor.get()))\n                view->setMasterTrack((clapTrackInfo.flags & CLAP_TRACK_INFO_IS_FOR_MASTER) != 0);\n            processor->updateTrackProperties(juceTrackInfo);" implementation "${implementation}")
        string(REPLACE "#include \"CheckedStateProcessor.h\"" "#include \"CheckedStateProcessor.h\"\n#include \"ProductIdentity.h\"" implementation "${implementation}")
        string(REPLACE "ClapJuceWrapper(const clap_host *host, juce::AudioProcessor *p)"
            "ClapJuceWrapper(const clap_host *host, juce::AudioProcessor *p, const clap_plugin_descriptor* product)" implementation "${implementation}")
        string(REPLACE "CLAP_CHECKING_LEVEL>(&desc, host)" "CLAP_CHECKING_LEVEL>(product, host)" implementation "${implementation}")
        string(REPLACE "static uint32_t clap_get_plugin_count(const struct clap_plugin_factory *) { return 1; }"
            [=[static const clap_plugin_descriptor sendDescriptor = [] {
    auto product = ClapJuceWrapper::desc;
    product.id = adi::view::sendClapId;
    product.name = adi::view::sendName;
    product.description = "Sends a track to ADI-View";
    return product;
}();
static uint32_t clap_get_plugin_count(const struct clap_plugin_factory *) { return 2; }]=] implementation "${implementation}")
        string(REPLACE "uint32_t)\n{\n    return &ClapJuceWrapper::desc;"
            "uint32_t index)\n{\n    if (index == 0) return &ClapJuceWrapper::desc;\n    return index == 1 ? &sendDescriptor : nullptr;" implementation "${implementation}")
        string(REPLACE "    if (strcmp(plugin_id, ClapJuceWrapper::desc.id))"
            "    if (plugin_id == nullptr) return nullptr;\n    const bool send = strcmp(plugin_id, sendDescriptor.id) == 0;\n    const juce::ScopedValueSetter<bool> selected(adi::view::constructingSend, send);\n    if (!send && strcmp(plugin_id, ClapJuceWrapper::desc.id))" implementation "${implementation}")
        string(REPLACE "new ClapJuceWrapper(host, pluginInstance)"
            "new ClapJuceWrapper(host, pluginInstance, send ? &sendDescriptor : &ClapJuceWrapper::desc)"
            implementation "${implementation}")
    endif()

    set(adapted "${CMAKE_CURRENT_BINARY_DIR}/clap/clap-juce-wrapper.cpp")
    # COPYONLY preserves SDK preprocessor directives and existing line endings.
    set(scratch "${CMAKE_CURRENT_BINARY_DIR}/clap-wrapper.in")
    file(WRITE "${scratch}" "${implementation}")
    configure_file("${scratch}" "${adapted}" COPYONLY)
    if(APPLE)
        configure_file("${original_source}" "${CMAKE_CURRENT_BINARY_DIR}/clap/clap-juce-mac.mm" COPYONLY)
        set(adapted "${CMAKE_CURRENT_BINARY_DIR}/clap/clap-juce-mac.mm")
    endif()
    set_property(TARGET ${target} PROPERTY ADI_CLAP_WRAPPER "${adapted}")
endfunction()
