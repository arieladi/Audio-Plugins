cmake_minimum_required(VERSION 3.24)
project(ADIDS VERSION 0.1.3 LANGUAGES C CXX)
if(PROJECT_IS_TOP_LEVEL)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SuiteDependencies.cmake")
endif()
add_subdirectory(Source/adi/mix/deesser)
juce_add_plugin(ADIDS
    COMPANY_NAME "ADI" BUNDLE_ID "audio.adi.deesser" PRODUCT_NAME "ADI-DS"
    PLUGIN_MANUFACTURER_CODE Adia PLUGIN_CODE Adds
    VERSION ${PROJECT_VERSION} FORMATS VST3 VST3_CATEGORIES Fx Dynamics
    NEEDS_MIDI_INPUT TRUE COPY_PLUGIN_AFTER_BUILD FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
adi_add_clap(ADIDS deesser CHECKED_STATE)
target_sources(ADIDS PRIVATE Source/Processor.cpp Source/Editor.cpp Source/Parameters.cpp
    )
target_include_directories(ADIDS PRIVATE Source)
target_link_libraries(ADIDS PRIVATE adi_mix_deesser juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags)
target_compile_definitions(ADIDS PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
if(MSVC)
    target_compile_options(ADIDS PRIVATE /fp:precise /utf-8)
endif()
include(CTest)
if(BUILD_TESTING)
    add_executable(ADIDSTests tests/test_mix_deesser.cpp)
    target_link_libraries(ADIDSTests PRIVATE adi_mix_deesser)
    add_test(NAME ADIDSTests COMMAND ADIDSTests)
    add_executable(ADIDSDisplayTests tests/test_display.cpp)
    target_compile_features(ADIDSDisplayTests PRIVATE cxx_std_20)
    target_include_directories(ADIDSDisplayTests SYSTEM PRIVATE "$<TARGET_PROPERTY:ADIDS,INCLUDE_DIRECTORIES>")
    target_compile_definitions(ADIDSDisplayTests PRIVATE "$<TARGET_PROPERTY:ADIDS,COMPILE_DEFINITIONS>")
    target_link_libraries(ADIDSDisplayTests PRIVATE ADIDS)
    add_test(NAME ADIDSDisplayTests COMMAND ADIDSDisplayTests)
endif()
