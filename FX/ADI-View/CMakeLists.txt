cmake_minimum_required(VERSION 3.24)
project(ADIView VERSION 0.1.38 LANGUAGES C CXX)
if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
    set(ADI_BUILD_VIEW ON)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SuiteDependencies.cmake")
endif()
juce_add_plugin(ADIView
    COMPANY_NAME "ADI" BUNDLE_ID "audio.adi.view" PRODUCT_NAME "ADI-View"
    PLUGIN_MANUFACTURER_CODE Adia PLUGIN_CODE Adiv
    VERSION ${PROJECT_VERSION} FORMATS VST3 VST3_CATEGORIES Fx Analyzer
    NEEDS_MIDI_INPUT TRUE COPY_PLUGIN_AFTER_BUILD FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
set_source_files_properties(Source/TimedAudio.cpp Source/ReferenceSync.cpp PROPERTIES COMPILE_DEFINITIONS PFFFT_STATIC_DEFINE)
adi_add_clap(ADIView analyzer CHECKED_STATE VIEW_SEND)
add_subdirectory(Analysis)
target_sources(ADIView PRIVATE Source/Processor.cpp Source/ReferenceMonitor.cpp Source/Editor.cpp Source/FileProfile.cpp Source/FileAudition.cpp Source/Worker.cpp Source/TimedAudio.cpp Source/Discovery.cpp
    Source/HostFamily.cpp Source/LocalMapping.cpp Source/LayerTransport.cpp Source/ReferenceSync.cpp)
target_include_directories(ADIView PUBLIC Source "${CMAKE_CURRENT_SOURCE_DIR}/Analysis/upstream" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../Shared")
target_link_libraries(ADIView PRIVATE adi_view_analysis juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags)
target_compile_definitions(ADIView PUBLIC ADI_VIEW_FACTORIES=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
if(MSVC)
    target_compile_options(ADIView PRIVATE /WX /utf-8 /fp:precise)
    target_compile_options(ADIView_VST3 PRIVATE /WX)
    target_compile_options(ADIView_CLAP PRIVATE /WX)
endif()

juce_add_binary_data(ADIViewScopeImages HEADER_NAME ScopeImages.h NAMESPACE ScopeImages
    SOURCES Classic/Images/body.png Classic/Images/heads.png Classic/Images/readout.png
    Classic/Images/blue_knob1_4.png Classic/Images/free_etc.png Classic/Images/lefr_right.png
    Classic/Images/off_on.png Classic/Images/slider_new.png)
target_sources(ADIView PRIVATE Classic/ClassicFace.cpp Classic/CustomKnob.cpp Classic/CustomSlider.cpp
    Classic/MultiStateButton.cpp Classic/Smexoscope.cpp Classic/TextElement.cpp Classic/WaveDisplay.cpp)
target_link_libraries(ADIView PRIVATE ADIViewScopeImages)

target_include_directories(ADIView PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../ADI Still/ThirdParty/pffft/include/pffft")
if(BUILD_TESTING)
    add_executable(ADIViewBandAnalysisTests Tests/BandAnalysisTests.cpp)
    target_compile_features(ADIViewBandAnalysisTests PRIVATE cxx_std_20)
    target_link_libraries(ADIViewBandAnalysisTests PRIVATE adi_view_analysis)
    add_test(NAME ADIViewBandAnalysisContracts COMMAND ADIViewBandAnalysisTests)
    add_executable(ADIViewAlignmentTests Tests/AlignmentTests.cpp Source/TimedAudio.cpp)
    target_compile_features(ADIViewAlignmentTests PRIVATE cxx_std_20)
    target_include_directories(ADIViewAlignmentTests PRIVATE Source "${CMAKE_CURRENT_SOURCE_DIR}/../ADI Still/ThirdParty/pffft/include/pffft")
    target_link_libraries(ADIViewAlignmentTests PRIVATE adi_view_analysis)
    add_test(NAME ADIViewAlignmentContracts COMMAND ADIViewAlignmentTests)
    if(PROJECT_IS_TOP_LEVEL)
        add_subdirectory(Tests)
    endif()
endif()
if(BUILD_TESTING)
    add_executable(ADIViewClassicTests Tests/ClassicTests.cpp)
    target_compile_features(ADIViewClassicTests PRIVATE cxx_std_20)
    target_compile_definitions(ADIViewClassicTests PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1)
    target_include_directories(ADIViewClassicTests PRIVATE "${ADI_JUCE_SOURCE}/modules")
    target_link_libraries(ADIViewClassicTests PRIVATE ADIView)
    add_test(NAME ADIViewClassicContracts COMMAND ADIViewClassicTests)
    add_executable(ADIViewProfileTests Tests/ProfileTests.cpp)
    target_compile_features(ADIViewProfileTests PRIVATE cxx_std_20)
    target_compile_definitions(ADIViewProfileTests PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1)
    target_include_directories(ADIViewProfileTests PRIVATE "${ADI_JUCE_SOURCE}/modules" "${CMAKE_CURRENT_SOURCE_DIR}/../../Shared")
    target_link_libraries(ADIViewProfileTests PRIVATE ADIView)
    add_test(NAME ADIViewFileProfileContracts COMMAND ADIViewProfileTests)
endif()
