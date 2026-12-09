cmake_minimum_required(VERSION 3.22)

# Optionnel : binaire universel Mac (Apple Silicon + Intel). A decommenter pour distribuer.
# set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")

project(SawtchRoom VERSION 0.2.0)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.4            # si ce tag n'existe pas chez toi, essaie 8.0.6 ou 7.0.12
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

# En local on copie le plugin dans ~/Library ; sur GitHub (variable CI) on ne copie pas
if(DEFINED ENV{CI})
    set(SAWTCH_COPY FALSE)
else()
    set(SAWTCH_COPY TRUE)
endif()

# La HRTF est embarquee dans le plugin
juce_add_binary_data(SawtchRoomData SOURCES Resources/hrtf_sadie_d2_48k.bin)

juce_add_plugin(SawtchRoom
    COMPANY_NAME "SAWTCH"
    PRODUCT_NAME "SAWTCH ROOM"
    PLUGIN_MANUFACTURER_CODE Sawt
    PLUGIN_CODE Sroo
    FORMATS VST3 AU Standalone
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    VST3_CATEGORIES Fx Spatial
    AU_MAIN_TYPE kAudioUnitType_Effect
    COPY_PLUGIN_AFTER_BUILD ${SAWTCH_COPY})

target_sources(SawtchRoom PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginProcessor.h
    Source/PannerCore.h
    Source/RoomCore.h
    Source/SpatialEngine.h)

target_compile_definitions(SawtchRoom PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(SawtchRoom
    PRIVATE
        SawtchRoomData
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
