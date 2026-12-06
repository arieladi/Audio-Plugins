add_library(StillPffft STATIC
    ThirdParty/pffft/src/pffft.c
    ThirdParty/pffft/src/pffft_common.c)
set_target_properties(StillPffft PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(StillPffft PRIVATE ThirdParty/pffft/include/pffft)
target_compile_definitions(StillPffft PRIVATE PFFFT_STATIC_DEFINE _USE_MATH_DEFINES)
if(MSVC)
    target_compile_options(StillPffft PRIVATE /fp:precise)
else()
    target_compile_options(StillPffft PRIVATE -ffp-contract=off)
endif()

add_library(StillMufft STATIC
    ThirdParty/mufft/fft.c
    ThirdParty/mufft/kernel.c
    ThirdParty/mufft/cpu.c)
set_target_properties(StillMufft PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
    POSITION_INDEPENDENT_CODE ON
    INTERPROCEDURAL_OPTIMIZATION FALSE)
target_include_directories(StillMufft PRIVATE ThirdParty/mufft)
if((NOT APPLE OR NOT CMAKE_OSX_ARCHITECTURES OR CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64") AND CMAKE_SYSTEM_PROCESSOR MATCHES "(x86)|(X86)|(amd64)|(AMD64)")
    target_sources(StillMufft PRIVATE
        ThirdParty/mufft/x86/kernel.sse.c
        ThirdParty/mufft/x86/kernel.sse3.c
        ThirdParty/mufft/x86/kernel.avx.c)
    target_compile_definitions(StillMufft PRIVATE MUFFT_HAVE_X86 MUFFT_HAVE_SSE MUFFT_HAVE_SSE3 MUFFT_HAVE_AVX)
    if(MSVC)
        set_source_files_properties(ThirdParty/mufft/x86/kernel.avx.c PROPERTIES COMPILE_OPTIONS /arch:AVX)
    else()
        set_source_files_properties(ThirdParty/mufft/x86/kernel.sse.c PROPERTIES COMPILE_OPTIONS "-msse;-mno-sse3;-mno-avx")
        set_source_files_properties(ThirdParty/mufft/x86/kernel.sse3.c PROPERTIES COMPILE_OPTIONS "-msse3;-mno-avx")
        set_source_files_properties(ThirdParty/mufft/x86/kernel.avx.c PROPERTIES COMPILE_OPTIONS -mavx)
    endif()
endif()
if(MSVC)
    target_compile_definitions(StillMufft PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    target_compile_options(StillMufft PRIVATE /fp:precise)
else()
    target_compile_options(StillMufft PRIVATE -ffp-contract=off)
    target_link_libraries(StillMufft PRIVATE m)
endif()

juce_add_plugin(Still
    COMPANY_NAME "ADI"
    BUNDLE_ID "audio.adi.still"
    PLUGIN_MANUFACTURER_CODE Nwrv
    PLUGIN_CODE Stll
    PRODUCT_NAME "ADI Still"
    VERSION 0.9.6
    FORMATS VST3 Standalone
    COPY_PLUGIN_AFTER_BUILD FALSE
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE)
adi_add_clap(Still filter CHECKED_STATE DISPLAY_NAME "ADI-Still")

juce_generate_juce_header(Still)
target_sources(Still PRIVATE
    Source/EngineFftPlan.cpp
    Source/FastMath.cpp
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
    Source/PresetStore.cpp
    Source/RealFftPlan.cpp
    Source/SensitivityMath.cpp
    Source/ResonanceEngine.cpp)
set_source_files_properties(Source/EngineFftPlan.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/mufft")
set_source_files_properties(Source/RealFftPlan.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/pffft/include/pffft"
    COMPILE_DEFINITIONS PFFFT_STATIC_DEFINE)
set_source_files_properties(Source/FastMath.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/sse_mathfun")
if(MSVC)
    set_source_files_properties(Source/FastMath.cpp PROPERTIES COMPILE_OPTIONS /fp:precise)
    set_source_files_properties(Source/ResonanceEngine.cpp Source/PluginProcessor.cpp Source/SensitivityMath.cpp Tests/DspTests.cpp PROPERTIES COMPILE_OPTIONS /fp:precise)
else()
    set_source_files_properties(Source/FastMath.cpp PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
    set_source_files_properties(Source/ResonanceEngine.cpp Source/PluginProcessor.cpp Source/SensitivityMath.cpp Tests/DspTests.cpp PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()
target_compile_features(Still PRIVATE cxx_std_17)
target_compile_definitions(Still PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(Still PRIVATE StillPffft StillMufft juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

if(BUILD_TESTING)
    add_executable(StillDspTests Tests/DspTests.cpp Tests/EditorTests.cpp Tests/PresetStoreTests.cpp)
    target_include_directories(StillDspTests PRIVATE Source)
    target_compile_features(StillDspTests PRIVATE cxx_std_17)
    target_compile_definitions(StillDspTests PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
    target_link_libraries(StillDspTests PRIVATE Still juce::juce_audio_utils juce::juce_dsp)
    add_test(NAME StillDspTests COMMAND StillDspTests)
endif()
