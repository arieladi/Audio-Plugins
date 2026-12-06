function(adi_stage_juce_for_q original_source staged_source)
    set(wrapper modules/juce_audio_plugin_client/juce_audio_plugin_client_VST3.cpp)
    file(READ "${original_source}/${wrapper}" wrapper_source)
    string(REPLACE "\r\n" "\n" wrapper_source "${wrapper_source}")
    string(SHA256 source_hash "${wrapper_source}")
    if(NOT source_hash STREQUAL "85f353349c0e072f09a917f9a40f77075beca5e05b424c152bdfccd05e2fc259")
        message(FATAL_ERROR "ADI-Q's VST3 gesture fix requires the pristine pinned JUCE 9.0.6 wrapper; found ${source_hash} in ${original_source}.")
    endif()
    set(stage "${CMAKE_BINARY_DIR}/_deps/adi-q-patches")
    file(MAKE_DIRECTORY "${stage}")
    file(REAL_PATH "${original_source}" original_path)
    file(REAL_PATH "${stage}" stage_path)
    if(stage_path STREQUAL original_path)
        message(FATAL_ERROR "ADI-Q patches require a separate working directory.")
    endif()

    string(REPLACE "#include <juce_core/system/juce_TargetPlatform.h>" "#include \"adi_DeferredHostGestures.h\"\n#include <juce_core/system/juce_TargetPlatform.h>" patched "${wrapper_source}")
    string(REPLACE "                                     private ComponentRestarter::Listener" "                                     private ComponentRestarter::Listener,\n                                     private AsyncUpdater" patched "${patched}")
    string(REPLACE "    tresult PLUGIN_API terminate() override\n    {\n        if (auto* pluginInstance = getPluginInstance())" "    ~JuceVST3EditController() override\n    {\n        cancelPendingUpdate();\n        deferredGestures.cancel();\n    }\n\n    tresult PLUGIN_API terminate() override\n    {\n        deferredGestures.finishAll (MessageManager::getInstance()->isThisTheMessageThread(), [this] (auto identifier) { endEdit (identifier); });\n        cancelPendingUpdate();\n        deferredGestures.cancel();\n        if (auto* pluginInstance = getPluginInstance())" patched "${patched}")
    set(old_gestures [=[    void beginGesture (Vst::ParamID vstParamId)
    {
        if (! inSetState && MessageManager::getInstance()->isThisTheMessageThread())
            beginEdit (vstParamId);
    }

    void endGesture (Vst::ParamID vstParamId)
    {
        if (! inSetState && MessageManager::getInstance()->isThisTheMessageThread())
            endEdit (vstParamId);
    }]=])
    set(new_gestures [=[    void beginGesture (Vst::ParamID vstParamId)
    {
        deferredGestures.begin (vstParamId, MessageManager::getInstance()->isThisTheMessageThread(),
                               [this] (auto identifier) { beginEdit (identifier); },
                               [this] (auto identifier) { endEdit (identifier); });
    }

    void endGesture (Vst::ParamID vstParamId)
    {
        if (deferredGestures.end (vstParamId, MessageManager::getInstance()->isThisTheMessageThread(),
                                 [this] (auto identifier) { endEdit (identifier); }))
            triggerAsyncUpdate();
    }

    void handleAsyncUpdate() override
    {
        deferredGestures.flush (true, [this] (auto identifier) { endEdit (identifier); });
    }

    void beginStateRestore()
    {
        deferredGestures.enterRestore();
    }

    void endStateRestore()
    {
        if (deferredGestures.leaveRestore (MessageManager::getInstance()->isThisTheMessageThread(),
                                          [this] (auto identifier) { endEdit (identifier); }))
            triggerAsyncUpdate();
    }]=])
    string(REPLACE "${old_gestures}" "${new_gestures}" patched "${patched}")
    string(REPLACE "inParameterChangedCallback || inSetState" "inParameterChangedCallback || deferredGestures.isRestoring()" patched "${patched}")
    string(REPLACE "    bool inSetState = false;" "    adi::DeferredHostGestures<Vst::ParamID> deferredGestures;" patched "${patched}")
    set(old_scope [=[        bool unusedState = false;
        auto& flagToSet = juceVST3EditController != nullptr ? juceVST3EditController->inSetState : unusedState;
        const ScopedValueSetter<bool> scope (flagToSet, true);]=])
    set(new_scope [=[        struct RestoreScope
        {
            explicit RestoreScope (JuceVST3EditController* value) : controller (value)
            {
                if (controller != nullptr) controller->beginStateRestore();
            }
            ~RestoreScope()
            {
                if (controller != nullptr) controller->endStateRestore();
            }
            JuceVST3EditController* controller;
        };
        const RestoreScope scope (juceVST3EditController.get());]=])
    string(REPLACE "${old_scope}" "${new_scope}" patched "${patched}")
    if(patched MATCHES "inSetState" OR patched STREQUAL wrapper_source)
        message(FATAL_ERROR "ADI-Q JUCE VST3 gesture patch did not apply completely.")
    endif()
    set(generated "${CMAKE_BINARY_DIR}/_deps/adi-vst3-patched.cpp")
    file(WRITE "${generated}" "${patched}")
    configure_file("${generated}" "${stage}/${wrapper}" COPYONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/DeferredHostGestures.h"
        "${stage}/modules/juce_audio_plugin_client/adi_DeferredHostGestures.h" COPYONLY)
    set(${staged_source} "${stage}" PARENT_SCOPE)
endfunction()


# JUCE module sources are compiled per product. Preserve the other products'
# stock wrapper and windowing code while keeping a single JUCE target tree.
function(adi_select_juce_patches original patched output)
    set(stage "${CMAKE_BINARY_DIR}/_deps/adi-juce-9.0.6-src")
    if(NOT EXISTS "${stage}/CMakeLists.txt")
        file(COPY "${original}/" DESTINATION "${stage}" PATTERN ".git" EXCLUDE)
    endif()
    file(GLOB_RECURSE inputs RELATIVE "${patched}" "${patched}/modules/*")
    foreach(relative IN LISTS inputs)
        get_filename_component(dir "${relative}" DIRECTORY)
        get_filename_component(name "${relative}" NAME)
        if(relative MATCHES "[.]cpp$")
            configure_file("${original}/${relative}" "${stage}/${dir}/stock_${name}" COPYONLY)
            configure_file("${patched}/${relative}" "${stage}/${dir}/adiq_${name}" COPYONLY)
            file(CONFIGURE OUTPUT "${stage}/${relative}" CONTENT
"#if defined(ADI_Q_PATCHED_JUCE) && ADI_Q_PATCHED_JUCE
#include \"adiq_@name@\"
#else
#include \"stock_@name@\"
#endif
" @ONLY)
        else()
            configure_file("${patched}/${relative}" "${stage}/${relative}" COPYONLY)
        endif()
    endforeach()
    set(${output} "${stage}" PARENT_SCOPE)
endfunction()
