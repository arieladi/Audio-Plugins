cmake_minimum_required(VERSION 3.24)
project(ADIL VERSION 0.1.16 LANGUAGES C CXX)

if(PROJECT_IS_TOP_LEVEL)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SuiteDependencies.cmake")
endif()

if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    add_compile_options(/clang:-ffp-model=precise /clang:-ffp-contract=off)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    add_compile_options(-ffp-contract=off)
endif()
add_library(ADILMultirateDispatch STATIC Source/Dsp/MultirateDispatch.cpp)
set_target_properties(ADILMultirateDispatch PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ADILMultirateDispatch PRIVATE Source)
target_compile_features(ADILMultirateDispatch PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(ADILMultirateDispatch PRIVATE /fp:precise /W4)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(ADILMultirateDispatch PRIVATE /GL-)
    endif()
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("#if !defined(_M_X64) || defined(_M_ARM64EC)\n#error Expected x64 target\n#endif\nint main(){return 0;}" ADIL_TARGET_X64)
endif()
if(MSVC AND ADIL_TARGET_X64)
    add_library(ADILMultirateAvx OBJECT Source/Dsp/MultirateAvx.cpp Source/Dsp/StereoDynamicsAvx.cpp)
    set_target_properties(ADILMultirateAvx PROPERTIES INTERPROCEDURAL_OPTIMIZATION FALSE)
    target_include_directories(ADILMultirateAvx PRIVATE Source)
    target_compile_features(ADILMultirateAvx PRIVATE cxx_std_20)
    target_compile_options(ADILMultirateAvx PRIVATE /fp:precise /W4 /arch:AVX)
    target_compile_definitions(ADILMultirateAvx PRIVATE ADIL_STEREO_AVX_OBJECT=1)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(ADILMultirateAvx PRIVATE /GL-)
    endif()
    target_compile_definitions(ADILMultirateDispatch PRIVATE ADIL_HAS_AVX1_KERNELS=1)
    target_compile_definitions(ADILMultirateDispatch PUBLIC ADIL_STEREO_AVX_OBJECT=1)
    target_sources(ADILMultirateDispatch PRIVATE $<TARGET_OBJECTS:ADILMultirateAvx>)
endif()

juce_add_plugin(ADIL
    COMPANY_NAME "ADI"
    BUNDLE_ID "audio.adi.l"
    PLUGIN_MANUFACTURER_CODE Adia
    PLUGIN_CODE Adil
    PRODUCT_NAME "ADI-L"
    VERSION ${PROJECT_VERSION}
    FORMATS VST3 Standalone
    VST3_CATEGORIES Fx Dynamics
    COPY_PLUGIN_AFTER_BUILD FALSE
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
adi_add_clap(ADIL limiter CHECKED_STATE LIMITER)
juce_generate_juce_header(ADIL)
target_sources(ADIL PRIVATE Source/PluginProcessor.cpp Source/PluginEditor.cpp Source/DspEngine.cpp)
target_include_directories(ADIL PUBLIC Source)
target_compile_features(ADIL PUBLIC cxx_std_20)
target_compile_definitions(ADIL PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(ADIL PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC ADILMultirateDispatch juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
if(MSVC)
    target_compile_options(ADIL PRIVATE /fp:precise)
endif()

include(CTest)
if(BUILD_TESTING)
    if(WIN32 AND TARGET ADIL_CLAP)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME ADILClapSpeakerContract COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/Tests/ClapSpeakerContract.py" "$<TARGET_FILE:ADIL_CLAP>")
        endif()
    endif()
    add_executable(ADILDisplayHistoryTests Tests/DisplayHistoryChecks.cpp)
    target_include_directories(ADILDisplayHistoryTests PRIVATE Source)
    target_compile_features(ADILDisplayHistoryTests PRIVATE cxx_std_20)
    add_test(NAME ADILDisplayHistoryTests COMMAND ADILDisplayHistoryTests)
    add_executable(ADILFoundationTests Tests/FoundationTests.cpp Tests/LoudnessTests.cpp Tests/StereoLoudnessTests.cpp Tests/FiniteSampleTests.cpp Tests/ProcessingChecks.cpp Tests/TopologyTests.cpp Tests/ConvolutionTests.cpp Tests/VectorMathTests.cpp Tests/MultirateTests.cpp Tests/EnvelopeBlockTests.cpp Tests/BlockEngineTests.cpp Tests/ShadowRoutingTests.cpp Tests/SampleHistoryTests.cpp)
    target_sources(ADILFoundationTests PRIVATE Tests/AverageBlockTests.cpp Tests/DetectorEndpointTests.cpp Tests/EnvelopeTangentTests.cpp Tests/PeakWindowTests.cpp)
    target_include_directories(ADILFoundationTests PRIVATE Source)
    target_compile_features(ADILFoundationTests PRIVATE cxx_std_20)
    target_link_libraries(ADILFoundationTests PRIVATE ADILMultirateDispatch)
    if(MSVC)
        target_compile_options(ADILFoundationTests PRIVATE /W4 /fp:precise)
    endif()
    add_test(NAME ADILFoundationTests COMMAND ADILFoundationTests)
    add_executable(ADILWorkflowTests Tests/WorkflowTests.cpp Tests/ChannelGroupsTests.cpp Tests/DspEngineTests.cpp Tests/ParameterPrecisionTests.cpp Tests/UiHistoryTests.cpp Tests/DisplayTelemetryTests.cpp)
    target_include_directories(ADILWorkflowTests PRIVATE Source)
    target_compile_features(ADILWorkflowTests PRIVATE cxx_std_20)
    target_compile_definitions(ADILWorkflowTests PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
    target_link_libraries(ADILWorkflowTests PRIVATE ADIL juce::juce_audio_utils juce::juce_dsp)
    if(MSVC)
        target_compile_options(ADILWorkflowTests PRIVATE /fp:precise)
    endif()
    add_test(NAME ADILWorkflowTests COMMAND ADILWorkflowTests)
endif()
