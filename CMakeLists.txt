cmake_minimum_required(VERSION 3.22)

# Optionnel : binaire universel Mac (Apple Silicon + Intel). A decommenter pour distribuer.
# set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")

# version : 0.4.<numero du build GitHub> (visible dans l'interface et dans le Plug-in Manager du DAW) ; 0.4.0 en local
set(SAWTCH_BUILD 0)
if("$ENV{GITHUB_RUN_NUMBER}" MATCHES "^[0-9]+$")
    set(SAWTCH_BUILD $ENV{GITHUB_RUN_NUMBER})
endif()
project(Sawtch VERSION 0.4.${SAWTCH_BUILD})
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.4            # si ce tag n'existe pas chez toi, essaie 8.0.6
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

# En local on copie les plugins dans ~/Library ; sur GitHub (variable CI) on ne copie pas
if(DEFINED ENV{CI})
    set(SAWTCH_COPY FALSE)
else()
    set(SAWTCH_COPY TRUE)
endif()

# ---- donnees embarquees : HRTF (Panner) et interface HTML (les deux plugins)
juce_add_binary_data(SawtchHrtfData HEADER_NAME HrtfData.h NAMESPACE HrtfData SOURCES Resources/hrtf_sadie_d2_48k.bin)

set(SAWTCH_JUCE_JS "${juce_SOURCE_DIR}/modules/juce_gui_extra/native/javascript/index.js")
set(SAWTCH_JUCE_JS_CHECK "${juce_SOURCE_DIR}/modules/juce_gui_extra/native/javascript/check_native_interop.js")
if(APPLE AND EXISTS "${SAWTCH_JUCE_JS}" AND EXISTS "${SAWTCH_JUCE_JS_CHECK}")
    juce_add_binary_data(SawtchUiData HEADER_NAME UIData.h NAMESPACE UIData SOURCES plugins/ui/index.html "${SAWTCH_JUCE_JS}" "${SAWTCH_JUCE_JS_CHECK}")
    set(SAWTCH_UI TRUE)
    set(SAWTCH_WEB NEEDS_WEB_BROWSER TRUE)
else()
    message(STATUS "Interface HTML (WebView) desactivee : editeur generique JUCE utilise")
    set(SAWTCH_UI FALSE)
    set(SAWTCH_WEB "")
endif()

# ---- fabrique un plugin (VST3 + AU)
function(sawtch_add_plugin target product code source cats)
    juce_add_plugin(${target}
        COMPANY_NAME "SAWTCH"
        PRODUCT_NAME "${product}"
        PLUGIN_MANUFACTURER_CODE Sawt
        PLUGIN_CODE ${code}
        FORMATS VST3 AU
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT FALSE
        VST3_CATEGORIES ${cats}
        AU_MAIN_TYPE kAudioUnitType_Effect
        COPY_PLUGIN_AFTER_BUILD ${SAWTCH_COPY}
        ${SAWTCH_WEB})

    target_sources(${target} PRIVATE
        plugins/${source}
        plugins/WebEditor.cpp
        plugins/WebEditor.h
        plugins/ChannelInfo.cpp
        plugins/ChannelInfo.h
        plugins/PluginCommon.h
        plugins/License.h
        plugins/LayoutUtil.h
        core/PannerCore.h
        core/HrtfTone.h
        core/HrtfBank.h
        core/StereoCentre.h
        core/RoomCore.h
        core/SpatialEngine.h
        core/HeadphoneEQ.h
        core/SharedRegistry.h
        core/BedCore.h
        core/BedMotion.h
        core/SpeakerRoom.h
        core/LfeSend.h
        core/LicensePublicKey.h)
    target_include_directories(${target} PRIVATE core)

    target_compile_definitions(${target} PUBLIC
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

    if(NOT SAWTCH_UI)
        target_compile_definitions(${target} PUBLIC SAWTCH_NO_WEBUI=1)
    else()
        target_link_libraries(${target} PRIVATE SawtchUiData)
    endif()

    target_link_libraries(${target}
        PRIVATE
            juce::juce_audio_utils
            juce::juce_cryptography
            juce::juce_gui_extra
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_lto_flags
            juce::juce_recommended_warning_flags)
endfunction()

# 1) SAWTCH PANNER : 1 par piste
sawtch_add_plugin(SawtchPanner "SAWTCH PANNER" Spnr PannerProcessor.cpp "Spatial;Fx")
target_link_libraries(SawtchPanner PRIVATE SawtchHrtfData)
# Nuendo ne propose un plugin comme panner de voie (mono/stereo -> 5.1, 7.1.4...) que si sa categorie est "Spatial|Fx",
# dans cet ordre. JUCE 8.0.4 remet toujours Fx en premier : on retablit l'ordre, et le build s'arrete si ce n'est plus possible.
foreach(prop COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
    get_target_property(defs SawtchPanner ${prop})
    string(REPLACE "Fx|Spatial" "Spatial|Fx" defs "${defs}")
    if(NOT defs MATCHES "JucePlugin_Vst3Category=\"Spatial\\|Fx\"")
        message(FATAL_ERROR "SAWTCH PANNER : categorie VST3 Spatial|Fx introuvable (${prop})")
    endif()
    set_target_properties(SawtchPanner PROPERTIES ${prop} "${defs}")
endforeach()

# 2) SAWTCH 8D ROOM : sur le bus master
sawtch_add_plugin(SawtchRoom8D "SAWTCH 8D ROOM" Smst MasterProcessor.cpp "Fx")
target_link_libraries(SawtchRoom8D PRIVATE SawtchHrtfData)

# ---- SAWTCH ADM RENDERER : outil en ligne de commande, hors-ligne (ADM BWF -> binaural).
#      Pas dans le build par defaut :  cmake --build build --target sawtch_adm
add_executable(sawtch_adm EXCLUDE_FROM_ALL tools/adm/sawtch_adm.cpp)
target_include_directories(sawtch_adm PRIVATE core core/adm)
target_compile_features(sawtch_adm PRIVATE cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(sawtch_adm PRIVATE Threads::Threads)
if(MSVC)
    target_compile_definitions(sawtch_adm PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
