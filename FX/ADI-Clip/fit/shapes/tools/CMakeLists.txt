cmake_minimum_required(VERSION 3.22)
project(ADIClipFitTools VERSION 0.1.0 LANGUAGES C CXX)
# A small tool that dumps the stock JUCE oversampler's impulse responses for
# fit/shapes/run_pipeline.py. Not part of the plug-in build.
#   cmake -S . -B <build folder> -DJUCE_DIR=<JUCE 9.0.6 source>
set(JUCE_DIR "" CACHE PATH "JUCE 9.0.6 source, used as a library only")
if(NOT JUCE_DIR)
    message(FATAL_ERROR "Set JUCE_DIR to a JUCE 9.0.6 source folder")
endif()
add_subdirectory(${JUCE_DIR} juce)
juce_add_console_app(OsDump PRODUCT_NAME "OsDump")
target_sources(OsDump PRIVATE OsDump.cpp)
target_compile_features(OsDump PRIVATE cxx_std_20)
target_compile_definitions(OsDump PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(OsDump PRIVATE juce::juce_dsp juce::juce_recommended_config_flags)
