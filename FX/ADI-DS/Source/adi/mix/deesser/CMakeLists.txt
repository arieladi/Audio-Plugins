# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(AdiDeesserCore LANGUAGES CXX)
    enable_testing()
endif()

add_library(adi_mix_deesser STATIC Core.cpp ControlMapping.cpp Processor.cpp detail/SplitKernel.cpp ../filters/MatchedSection.cpp)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$" AND
   (NOT APPLE OR NOT CMAKE_OSX_ARCHITECTURES OR CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64") AND
   (MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"))
    target_sources(adi_mix_deesser PRIVATE ../filters/ClassifierAvx.cpp)
    if(MSVC)
        set_source_files_properties(../filters/ClassifierAvx.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX")
    else()
        set_source_files_properties(../filters/ClassifierAvx.cpp PROPERTIES COMPILE_OPTIONS "-mavx")
    endif()
    target_compile_definitions(adi_mix_deesser PRIVATE ADI_DS_AVX_CLASSIFIER=1)
endif()
set_target_properties(adi_mix_deesser PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(adi_mix_deesser
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../.."
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../ADI-G/Source" "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../ADI-L/Source/Dsp")
target_compile_features(adi_mix_deesser PUBLIC cxx_std_20)

function(adi_deesser_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /fp:precise)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            target_compile_options(${target} PRIVATE /clang:-ffp-contract=off)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror -ffp-contract=off)
    endif()
endfunction()
adi_deesser_warnings(adi_mix_deesser)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    add_executable(adi_mix_deesser_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../../tests/test_mix_deesser.cpp")
    target_link_libraries(adi_mix_deesser_tests PRIVATE adi_mix_deesser)
    adi_deesser_warnings(adi_mix_deesser_tests)
    add_test(NAME adi_mix_deesser_tests COMMAND adi_mix_deesser_tests)
endif()
