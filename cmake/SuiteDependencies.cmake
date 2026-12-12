include_guard(GLOBAL)
include(FetchContent)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(JUCE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JUCE_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(ADI_JUCE_REVISION 654bdbc7a9db0dae90849b44abe91f339e9f0768)
set(ADI_JUCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../third_party/JUCE" CACHE PATH "Pristine JUCE 9.0.6 source")
if(EXISTS "${ADI_JUCE_DIR}/CMakeLists.txt")
    set(ADI_JUCE_SOURCE "${ADI_JUCE_DIR}")
else()
    FetchContent_Declare(JUCE
        URL https://github.com/juce-framework/JUCE/archive/${ADI_JUCE_REVISION}.tar.gz
        SOURCE_SUBDIR adi_dependency_staging_only
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(JUCE)
    set(ADI_JUCE_SOURCE "${juce_SOURCE_DIR}")
endif()
set(ADI_JUCE_ORIGINAL_SOURCE "${ADI_JUCE_SOURCE}")
if(ADI_BUILD_Q)
    include("${CMAKE_CURRENT_LIST_DIR}/StageJuceForQ.cmake")
    adi_stage_juce_for_q("${ADI_JUCE_ORIGINAL_SOURCE}" ADI_Q_PATCH_WORK)
    include("${CMAKE_CURRENT_LIST_DIR}/PatchJuceTiming.cmake")
    adi_patch_juce_timing("${ADI_Q_PATCH_WORK}" "${ADI_JUCE_ORIGINAL_SOURCE}")
    include("${CMAKE_CURRENT_LIST_DIR}/PatchJuceInputPriority.cmake")
    adi_patch_juce_input_priority("${ADI_Q_PATCH_WORK}" "${ADI_JUCE_ORIGINAL_SOURCE}")
    include("${CMAKE_CURRENT_LIST_DIR}/PatchJuceCaptureRecovery.cmake")
    adi_patch_juce_capture_recovery("${ADI_Q_PATCH_WORK}" "${ADI_JUCE_ORIGINAL_SOURCE}")
    include("${CMAKE_CURRENT_LIST_DIR}/PatchJuceFramePacing.cmake")
    adi_patch_juce_frame_pacing("${ADI_Q_PATCH_WORK}" "${ADI_JUCE_ORIGINAL_SOURCE}")
    include("${CMAKE_CURRENT_LIST_DIR}/PatchJuceComponentTiming.cmake")
    adi_patch_juce_component_timing("${ADI_Q_PATCH_WORK}" "${ADI_JUCE_ORIGINAL_SOURCE}")
    adi_select_juce_patches("${ADI_JUCE_ORIGINAL_SOURCE}" "${ADI_Q_PATCH_WORK}" ADI_JUCE_SOURCE)
endif()
if(ADI_BUILD_VIEW)
    include("${CMAKE_CURRENT_LIST_DIR}/ViewFactories.cmake")
    adi_stage_view_factories("${ADI_JUCE_ORIGINAL_SOURCE}" ADI_JUCE_SOURCE)
endif()
add_subdirectory("${ADI_JUCE_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/JUCE")
get_directory_property(ADI_JUCE_VERSION DIRECTORY "${ADI_JUCE_SOURCE}" DEFINITION JUCE_VERSION)
if(NOT ADI_JUCE_VERSION VERSION_EQUAL "9.0.6")
    message(FATAL_ERROR "The suite requires JUCE 9.0.6, found ${ADI_JUCE_VERSION}")
endif()

set(CLAP_JUCE_EXTENSIONS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
if(NOT FETCHCONTENT_SOURCE_DIR_ADI_CLAP AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../third_party/clap-juce-extensions/CMakeLists.txt")
    file(REAL_PATH "${CMAKE_CURRENT_LIST_DIR}/../third_party/clap-juce-extensions" FETCHCONTENT_SOURCE_DIR_ADI_CLAP)
endif()
FetchContent_Declare(adi_clap
    GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
    GIT_TAG 3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74
    GIT_SUBMODULES clap-libs/clap clap-libs/clap-helpers)
FetchContent_MakeAvailable(adi_clap)

if(MSVC)
    get_target_property(juceConfigFlags juce_recommended_config_flags INTERFACE_COMPILE_OPTIONS)
    list(FILTER juceConfigFlags EXCLUDE REGEX "/MP")
    set_property(TARGET juce_recommended_config_flags PROPERTY INTERFACE_COMPILE_OPTIONS "${juceConfigFlags}")
    set(CMAKE_COMPILE_WARNING_AS_ERROR ON)
    add_compile_options(/utf-8)
elseif(CMAKE_COMPILE_WARNING_AS_ERROR)
    # Use a common baseline for the JUCE wrappers in strict builds. The
    # component libraries and tests keep their own stricter warning flags.
    set_property(TARGET juce_recommended_warning_flags PROPERTY INTERFACE_COMPILE_OPTIONS
        -Wall -Wextra -Wpedantic $<$<CXX_COMPILER_ID:GNU>:-Wno-maybe-uninitialized>)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/ClapAdapter.cmake")

function(adi_add_clap target family)
    get_target_property(identifier ${target} JUCE_BUNDLE_ID)
    clap_juce_extensions_plugin(TARGET ${target}
        CLAP_ID "${identifier}"
        CLAP_FEATURES audio-effect ${family})
    if("CHECKED_STATE" IN_LIST ARGN)
        adi_configure_checked_clap(${target}_CLAP ${ARGN})
    endif()
endfunction()
