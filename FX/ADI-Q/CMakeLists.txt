set(HWY_ENABLE_CONTRIB OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(HWY_FORCE_STATIC_LIBS ON CACHE BOOL "" FORCE)
add_subdirectory(ThirdParty/highway)
target_compile_definitions(hwy PUBLIC HWY_COMPILE_ONLY_STATIC)
set_target_properties(hwy PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(ADI_Q_DSP_SOURCES
    ThirdParty/ZLEqualizer/source/zlp/controller.cpp
    ThirdParty/ZLEqualizer/source/zlp/filter_attach.cpp
    ThirdParty/ZLEqualizer/source/zlp/filter_dynamic_attach.cpp
    ThirdParty/ZLEqualizer/source/zlp/filter_side_attach.cpp
    ThirdParty/ZLEqualizer/source/zlp/chore_attach.cpp
    ThirdParty/ZLEqualizer/source/dsp/filter/ideal_filter/coeff/ideal_coeff.cpp
    ThirdParty/ZLEqualizer/source/dsp/filter/iir_filter/coeff/ivantsov_coeff.cpp
    ThirdParty/ZLEqualizer/source/dsp/filter/iir_filter/coeff/ivantsov_svf_coeff.cpp)

juce_add_plugin(ADIQ
    COMPANY_NAME "ADI"
    BUNDLE_ID "audio.adi.q"
    PLUGIN_MANUFACTURER_CODE Adia
    PLUGIN_CODE Adiq
    PRODUCT_NAME "ADI-Q"
    VERSION 0.3.37
    FORMATS VST3 Standalone
    VST3_CATEGORIES Fx EQ
    COPY_PLUGIN_AFTER_BUILD FALSE
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
adi_add_clap(ADIQ equalizer CHECKED_STATE)
juce_generate_juce_header(ADIQ)
target_sources(ADIQ PRIVATE ${ADI_Q_DSP_SOURCES} Source/PluginProcessor.cpp Source/PluginEditor.cpp Source/PresetStore.cpp
    Source/SpectralDynamics.cpp Source/SpectralShelfFIR.cpp Source/UiTiming.cpp)
target_compile_features(ADIQ PUBLIC cxx_std_20)
target_compile_definitions(ADIQ PUBLIC ADI_Q_PATCHED_JUCE=1 ZL_EQ_BAND_NUM=24 HWY_COMPILE_ONLY_STATIC
    ADI_Q_UI_TIMING=$<BOOL:${ADI_Q_UI_TIMING}>
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_include_directories(ADIQ PUBLIC Source)
target_include_directories(ADIQ SYSTEM PUBLIC ThirdParty/ZLEqualizer/source ThirdParty/highway)
set_property(TARGET hwy APPEND PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/highway>")
target_link_libraries(ADIQ PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC hwy juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

if(MSVC)
    # Source-relative includes in the vendored DSP also live under this root.
    target_compile_options(ADIQ PUBLIC "/external:I${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty" /external:W0)
    set_source_files_properties(ThirdParty/ZLEqualizer/source/zlp/controller.cpp PROPERTIES COMPILE_OPTIONS /wd4127)
    target_compile_options(ADIQ PRIVATE /fp:precise)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    target_compile_options(ADIQ PRIVATE -ffp-contract=off)
endif()

if(BUILD_TESTING)
    add_executable(ADIQTests Tests/DspTests.cpp Tests/EditorTests.cpp Tests/PresetStoreTests.cpp
        Tests/FractionalSlopeTests.cpp Tests/SpectralDynamicsTests.cpp Tests/ShelfFIRTests.cpp Tests/ExtendedDspTests.cpp Tests/CutAutomationTests.cpp
        Tests/BellAutomationTests.cpp
        Tests/ResponsePlotTests.cpp Tests/PopupPlacementTests.cpp Tests/NodeDragTests.cpp Tests/GestureStateTests.cpp
        Tests/RendererTests.cpp Tests/GestureRestoreTests.cpp Tests/UiTimingTests.cpp
        Tests/ModeTests.cpp Tests/InputPriorityTests.cpp Tests/FramePresentationTests.cpp
        Tests/FrequencyTextTests.cpp Tests/InfoCardTests.cpp Tests/DisplayRangeTests.cpp
        Tests/GraphLayoutTests.cpp Tests/GraphGridTests.cpp Tests/MidiLearnTests.cpp Tests/PianoScaleTests.cpp
        Tests/ParameterStateTests.cpp Tests/NumericEntryTests.cpp Tests/GraphPaintTests.cpp Tests/EditorReopenTests.cpp
        Tests/GestureScopeTests.cpp)
    target_compile_features(ADIQTests PRIVATE cxx_std_20)
    target_include_directories(ADIQTests PRIVATE Source)
    target_compile_definitions(ADIQTests PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
    target_link_libraries(ADIQTests PRIVATE ADIQ juce::juce_audio_utils juce::juce_dsp)
    if(MSVC)
        target_compile_options(ADIQTests PRIVATE /fp:precise)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
        target_compile_options(ADIQTests PRIVATE -ffp-contract=off)
    endif()
    if(NOT WIN32)
        # The card tests pump queued JUCE callbacks with a bounded dispatch loop.
        target_compile_definitions(ADIQTests PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
    endif()
    add_test(NAME ADIQTests COMMAND ADIQTests)
endif()
