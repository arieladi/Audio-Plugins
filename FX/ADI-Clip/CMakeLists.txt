cmake_minimum_required(VERSION 3.24)
project(ADIClip VERSION 0.2.0 LANGUAGES C CXX)
if(PROJECT_IS_TOP_LEVEL)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SuiteDependencies.cmake")
endif()

juce_add_plugin(ADIClip COMPANY_NAME "ADI" BUNDLE_ID "audio.adi.clip"
 PLUGIN_MANUFACTURER_CODE Adia PLUGIN_CODE Adic PRODUCT_NAME "ADI-Clip" VERSION ${PROJECT_VERSION}
 FORMATS VST3 Standalone VST3_CATEGORIES Fx Distortion COPY_PLUGIN_AFTER_BUILD FALSE
 IS_SYNTH FALSE NEEDS_MIDI_INPUT FALSE NEEDS_MIDI_OUTPUT FALSE EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
adi_add_clap(ADIClip distortion CHECKED_STATE)
target_sources(ADIClip PRIVATE Source/ClipShapes.cpp Source/ClipRouting.cpp Source/Engine.cpp Source/Processor.cpp Source/Editor.cpp)
target_include_directories(ADIClip PUBLIC Source)
target_compile_definitions(ADIClip PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(ADIClip PRIVATE juce::juce_audio_utils juce::juce_dsp PUBLIC juce::juce_recommended_config_flags)
if(MSVC)
 target_compile_options(ADIClip PRIVATE /fp:precise /utf-8)
endif()
include(CTest)
if(BUILD_TESTING)
 add_executable(ADIClipChecks Tests/Checks.cpp)
 target_link_libraries(ADIClipChecks PRIVATE ADIClip juce::juce_audio_utils juce::juce_dsp)
 add_test(NAME ADIClipChecks COMMAND ADIClipChecks)
endif()
