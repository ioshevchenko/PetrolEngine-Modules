cmake_minimum_required(VERSION 3.23)
project(PetrolSteamModules CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
if(NOT CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
if(NOT DEFINED PETROL_MODULES_OUTPUT_DIR)
    set(PETROL_MODULES_OUTPUT_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
endif()
# Multi-config generators: keep DLL/SO and copied dependencies in one place.
foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
endforeach()

find_package(PetrolEngine REQUIRED)

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/PetrolSteamworks.cmake")
petrol_find_steamworks()
if(NOT PETROL_STEAMWORKS_FOUND)
    message(STATUS
        "${PETROL_STEAMWORKS_REASON} — skipping petrol_steam. "
        "Download the Steamworks SDK from https://partner.steamgames.com/ and either "
        "pass -DSTEAMWORKS_SDK_DIR=<path> (or env STEAMWORKS_SDK_DIR) or place it in "
        "steam/third_party/steamworks/.")
    return()
endif()
set(STEAMWORKS_INCLUDE "${PETROL_STEAMWORKS_INCLUDE_DIR}")
set(STEAM_API_LIB "${PETROL_STEAMWORKS_LIBRARY}")
set(STEAM_API_RUNTIME "${PETROL_STEAMWORKS_RUNTIME}")

# ---------------------------------------------------------------------------
# Dynamic Steam plugin built against the PetrolEngine CMake SDK
# (engine/ModuleCpp.hpp + shared PetrolEngine.dll).
# ---------------------------------------------------------------------------
set(_steam_runtime_files)
if(WIN32 AND STEAM_API_RUNTIME)
    list(APPEND _steam_runtime_files "${STEAM_API_RUNTIME}")
endif()
petrol_add_module(petrol_steam
    ID steam
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/petrol_steam.module.json"
    SOURCES plugin/SteamModule.cpp
    RUNTIME_FILES ${_steam_runtime_files}
)
target_include_directories(petrol_steam PRIVATE "${STEAMWORKS_INCLUDE}")
target_link_libraries(petrol_steam PRIVATE "${STEAM_API_LIB}")
if(WIN32)
    target_link_libraries(petrol_steam PRIVATE Advapi32)
endif()
if(MSVC)
    target_compile_options(petrol_steam PRIVATE /utf-8 /W3)
    target_compile_definitions(petrol_steam PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(petrol_steam PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Optional legacy Steam C++ library and tests. This references the base
# PetrolEngine headers/SDL submodule and is OFF by default so the plugin
# target builds completely standalone.
# ---------------------------------------------------------------------------
option(PETROL_STEAM_BUILD_LEGACY "Build legacy Steam C++ library/tests against a PetrolEngine base tree" OFF)
set(PETROL_STEAM_BASE_DIR "" CACHE PATH "Path to the PetrolEngine base checkout (required when PETROL_STEAM_BUILD_LEGACY=ON)")
if(PETROL_STEAM_BUILD_LEGACY)
    if(NOT PETROL_STEAM_BASE_DIR OR NOT EXISTS "${PETROL_STEAM_BASE_DIR}/src/core/Singleton.hpp")
        message(FATAL_ERROR "PETROL_STEAM_BUILD_LEGACY requires PETROL_STEAM_BASE_DIR pointing at PetrolEngine root")
    endif()

    set(STEAM_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/source")
    add_library(PetrolSteamLegacy STATIC
        "${STEAM_SOURCE_DIR}/Steam.cpp"
        "${STEAM_SOURCE_DIR}/Steam.hpp"
        "${STEAM_SOURCE_DIR}/SteamLobby.cpp"
        "${STEAM_SOURCE_DIR}/SteamLobby.hpp"
        "${STEAM_SOURCE_DIR}/LobbyBrowser.cpp"
        "${STEAM_SOURCE_DIR}/LobbyBrowser.hpp"
        "${STEAM_SOURCE_DIR}/InventoryHandler.cpp"
        "${STEAM_SOURCE_DIR}/InventoryHandler.hpp"
        "${STEAM_SOURCE_DIR}/LBHandler.cpp"
        "${STEAM_SOURCE_DIR}/LBHandler.hpp"
        "${STEAM_SOURCE_DIR}/SAHandler.cpp"
        "${STEAM_SOURCE_DIR}/SAHandler.hpp"
        "${STEAM_SOURCE_DIR}/VoiceBackend.cpp"
        "${STEAM_SOURCE_DIR}/VoiceBackend.hpp"
        "${STEAM_SOURCE_DIR}/VoipHandler.cpp"
        "${STEAM_SOURCE_DIR}/VoipHandler.hpp"
        "${STEAM_SOURCE_DIR}/SteamP2PTransport.cpp"
        "${STEAM_SOURCE_DIR}/SteamP2PTransport.hpp"
        "${STEAM_SOURCE_DIR}/SteamGameDiscovery.cpp"
        "${STEAM_SOURCE_DIR}/SteamGameDiscovery.hpp"
    )
    target_include_directories(PetrolSteamLegacy PUBLIC
        "${PETROL_STEAM_BASE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${STEAMWORKS_INCLUDE}"
    )
    # SDL3 headers are needed by VoiceBackend.cpp.
    find_path(PETROL_SDL3_INCLUDE_DIR SDL3/SDL.h
        HINTS "${PETROL_STEAM_BASE_DIR}/third_party/SDL3/include"
              "${PETROL_STEAM_BASE_DIR}/lib/SDL3/include")
    if(PETROL_SDL3_INCLUDE_DIR)
        target_include_directories(PetrolSteamLegacy PRIVATE "${PETROL_SDL3_INCLUDE_DIR}")
    endif()
    set(PETROL_STEAM_SDL3_LIB "" CACHE FILEPATH "SDL3 library used by legacy VoiceBackend/tests")
    if(NOT PETROL_STEAM_SDL3_LIB)
        find_library(PETROL_STEAM_SDL3_LIB_AUTO NAMES SDL3
            HINTS "${PETROL_STEAM_BASE_DIR}/build/presets/relwithdebinfo/third_party/SDL3"
                  "${PETROL_STEAM_BASE_DIR}/build/presets/release/third_party/SDL3"
                  "${PETROL_STEAM_BASE_DIR}/build/presets/debug/third_party/SDL3"
                  "${PETROL_STEAM_BASE_DIR}/build/relwithdebinfo/lib/SDL3"
                  "${PETROL_STEAM_BASE_DIR}/build/release/lib/SDL3"
                  "${PETROL_STEAM_BASE_DIR}/build/debug/lib/SDL3")
        if(PETROL_STEAM_SDL3_LIB_AUTO)
            set(PETROL_STEAM_SDL3_LIB "${PETROL_STEAM_SDL3_LIB_AUTO}" CACHE FILEPATH "SDL3 library used by legacy VoiceBackend/tests" FORCE)
        endif()
    endif()
    target_link_libraries(PetrolSteamLegacy PRIVATE "${STEAM_API_LIB}")
    if(PETROL_STEAM_SDL3_LIB)
        target_link_libraries(PetrolSteamLegacy PUBLIC "${PETROL_STEAM_SDL3_LIB}")
    endif()
    if(WIN32)
        target_link_libraries(PetrolSteamLegacy PRIVATE Advapi32)
    endif()
    target_compile_features(PetrolSteamLegacy PUBLIC cxx_std_20)

    add_executable(PetrolSteamLegacyTests
        tests/test_main.cpp
        tests/steam_completion_test.cpp
        tests/voice_handler_test.cpp
    )
    target_include_directories(PetrolSteamLegacyTests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${PETROL_STEAM_BASE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${STEAMWORKS_INCLUDE}"
    )
    target_link_libraries(PetrolSteamLegacyTests PRIVATE PetrolSteamLegacy)
    target_compile_features(PetrolSteamLegacyTests PRIVATE cxx_std_20)
endif()
