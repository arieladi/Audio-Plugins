cmake_minimum_required(VERSION 3.24)
project(ADIG VERSION 0.2.0 LANGUAGES C CXX)
if(PROJECT_IS_TOP_LEVEL)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SuiteDependencies.cmake")
endif()

# The sound core: the path and the gain computer. Plain C++20, no JUCE, so it
# also builds into small command-line programs (the checks, which the fitting
# scripts under fit/ also run as simulators).
set(ADIG_PATH_SOURCES
    Source/GatePath.cpp
)

set(ADIG_GAIN_SOURCES
    Source/GateGain.cpp
)

# Each of the four styles Clean, Vocal, Guitar and Upward has a list file of
# its own beside this one (its sources and its checks).
include(GainClean.cmake)
include(GainVocal.cmake)
include(GainGuitar.cmake)
include(GainUpward.cmake)
set(ADIG_GAIN_STYLE_SOURCES ${ADIG_GAIN_CLEAN_SOURCES} ${ADIG_GAIN_VOCAL_SOURCES} ${ADIG_GAIN_GUITAR_SOURCES} ${ADIG_GAIN_UPWARD_SOURCES})
set(ADIG_GAIN_STYLE_CHECKS ${ADIG_GAIN_CLEAN_CHECKS} ${ADIG_GAIN_VOCAL_CHECKS} ${ADIG_GAIN_GUITAR_CHECKS} ${ADIG_GAIN_UPWARD_CHECKS})

add_library(adig_core STATIC ${ADIG_PATH_SOURCES} ${ADIG_GAIN_SOURCES} ${ADIG_GAIN_STYLE_SOURCES})
set_target_properties(adig_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(adig_core PUBLIC Source)
target_compile_features(adig_core PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(adig_core PRIVATE /W4 /WX /fp:precise /utf-8)
else()
    target_compile_options(adig_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror -ffp-contract=off)
endif()

juce_add_plugin(ADIG
    COMPANY_NAME "ADI" BUNDLE_ID "audio.adi.gate" PRODUCT_NAME "ADI-G"
    PLUGIN_MANUFACTURER_CODE Adia PLUGIN_CODE Adig
    VERSION ${PROJECT_VERSION} FORMATS VST3 VST3_CATEGORIES Fx Dynamics
    NEEDS_MIDI_INPUT TRUE COPY_PLUGIN_AFTER_BUILD FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
adi_add_clap(ADIG gate CHECKED_STATE)
target_sources(ADIG PRIVATE Source/Processor.cpp Source/Editor.cpp Source/Parameters.cpp)
target_include_directories(ADIG PRIVATE Source)
target_link_libraries(ADIG PRIVATE adig_core juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)
target_compile_definitions(ADIG PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
if(MSVC)
    target_compile_options(ADIG PRIVATE /fp:precise /utf-8)
    # The window files are held to the strict warning level.
    set_source_files_properties(Source/Editor.cpp PROPERTIES COMPILE_OPTIONS "/W4;/WX")
endif()

include(CTest)
if(BUILD_TESTING)
    # The two interfaces alone (no JUCE): builds in seconds.
    add_executable(ADIGInterfaceChecks Tests/InterfaceChecks.cpp)
    target_link_libraries(ADIGInterfaceChecks PRIVATE adig_core)
    if(MSVC)
        target_compile_options(ADIGInterfaceChecks PRIVATE /W4 /WX /fp:precise /utf-8)
    endif()
    add_test(NAME ADIGInterfaceChecks COMMAND ADIGInterfaceChecks)

    # The plug-in shell: MIDI learn, state, sample-accurate events, the display clock.
    add_executable(ADIGShellChecks Tests/ShellChecks.cpp)
    target_compile_features(ADIGShellChecks PRIVATE cxx_std_20)
    target_include_directories(ADIGShellChecks SYSTEM PRIVATE "$<TARGET_PROPERTY:ADIG,INCLUDE_DIRECTORIES>")
    target_compile_definitions(ADIGShellChecks PRIVATE "$<TARGET_PROPERTY:ADIG,COMPILE_DEFINITIONS>")
    target_link_libraries(ADIGShellChecks PRIVATE ADIG)
    add_test(NAME ADIGShellChecks COMMAND ADIGShellChecks)

    # The window snapshot tool: draws the editor off-screen into PNG files (no window opens).
    # Not a test: run it by hand, ADIGWindowShots <output folder> [scale].
    add_executable(ADIGWindowShots Tools/WindowShots.cpp)
    target_compile_features(ADIGWindowShots PRIVATE cxx_std_20)
    target_include_directories(ADIGWindowShots SYSTEM PRIVATE "$<TARGET_PROPERTY:ADIG,INCLUDE_DIRECTORIES>")
    target_compile_definitions(ADIGWindowShots PRIVATE "$<TARGET_PROPERTY:ADIG,COMPILE_DEFINITIONS>")
    target_link_libraries(ADIGWindowShots PRIVATE ADIG)
    if(MSVC)
        target_compile_options(ADIGWindowShots PRIVATE /W4 /WX /utf-8)
    endif()

    # Checks of the sound core: plain C++20 files under Tests/ that link it
    # alone (no JUCE). A file Tests/Name.cpp becomes the program and the ctest
    # ADIGName, and is built whenever ADIGInterfaceChecks is built.
    set(ADIG_PATH_CHECKS
        Tests/PathChecks.cpp
    )

    set(ADIG_GAIN_CHECKS
        Tests/GainChecks.cpp
    )

    foreach(check IN LISTS ADIG_PATH_CHECKS ADIG_GAIN_CHECKS ADIG_GAIN_STYLE_CHECKS)
        get_filename_component(check_name "${check}" NAME_WE)
        add_executable(ADIG${check_name} "${check}")
        target_link_libraries(ADIG${check_name} PRIVATE adig_core)
        if(MSVC)
            target_compile_options(ADIG${check_name} PRIVATE /W4 /WX /fp:precise /utf-8)
        endif()
        add_test(NAME ADIG${check_name} COMMAND ADIG${check_name})
        add_dependencies(ADIGInterfaceChecks ADIG${check_name})
    endforeach()
endif()
