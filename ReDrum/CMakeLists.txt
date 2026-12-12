cmake_minimum_required(VERSION 3.22)
project(ReDrum VERSION 0.1.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.6
    GIT_SHALLOW ON)
FetchContent_MakeAvailable(JUCE)

option(REDRUM_COPY "Copiar el plugin al sistema tras compilar" ON)
option(REDRUM_TESTS "Compilar la prueba del analizador" OFF)

juce_add_plugin(ReDrum
    COMPANY_NAME "ReDrum"
    PLUGIN_MANUFACTURER_CODE Rdrm
    PLUGIN_CODE Rd01
    FORMATS VST3 Standalone
    PRODUCT_NAME "ReDrum"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    COPY_PLUGIN_AFTER_BUILD ${REDRUM_COPY}
    VST3_CATEGORIES Fx Tools)

target_sources(ReDrum PRIVATE
    Source/Analyzer.cpp
    Source/Separator.cpp
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp)

target_compile_definitions(ReDrum PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_compile_options(ReDrum PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

target_link_libraries(ReDrum
    PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags)

if(REDRUM_TESTS)
    juce_add_console_app(AnalyzerTest PRODUCT_NAME "AnalyzerTest")
    target_sources(AnalyzerTest PRIVATE Tests/AnalyzerTest.cpp Source/Analyzer.cpp Source/Separator.cpp)
    target_compile_definitions(AnalyzerTest PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(AnalyzerTest
        PRIVATE juce::juce_audio_formats juce::juce_dsp
        PUBLIC juce::juce_recommended_config_flags)

    juce_add_gui_app(PluginTest PRODUCT_NAME "PluginTest")
    target_sources(PluginTest PRIVATE Tests/PluginTest.cpp Source/Analyzer.cpp Source/Separator.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
    target_compile_definitions(PluginTest PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_MP3AUDIOFORMAT=1
        JucePlugin_Name="ReDrum" JUCE_MODAL_LOOPS_PERMITTED=1)
    target_link_libraries(PluginTest
        PRIVATE juce::juce_audio_utils juce::juce_dsp
        PUBLIC juce::juce_recommended_config_flags)
endif()
