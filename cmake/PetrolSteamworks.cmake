include_guard()

# Resolves Valve's Steamworks SDK from (in order):
#   1. -DSTEAMWORKS_SDK_DIR=<path>
#   2. $ENV{STEAMWORKS_SDK_DIR}
#   3. <repo>/steam/third_party/steamworks
#
# Supports both the official Valve layout (public/steam + redistributable_bin)
# and the local layout (include + win64/linux64).
#
# Sets:
#   PETROL_STEAMWORKS_FOUND       TRUE if headers and import library were found
#   PETROL_STEAMWORKS_INCLUDE_DIR Path to steam_api.h directory
#   PETROL_STEAMWORKS_LIBRARY     Path to steam_api64.lib / libsteam_api.so
#   PETROL_STEAMWORKS_RUNTIME     Path to steam_api64.dll on Windows (empty on Linux)
#   PETROL_STEAMWORKS_ROOT        Resolved SDK root directory
#   PETROL_STEAMWORKS_REASON      Human-readable reason when not found
function(petrol_find_steamworks)
    set(STEAMWORKS_SDK_DIR "" CACHE PATH
        "Path to Valve Steamworks SDK (root containing public/steam or include/)")

    if(STEAMWORKS_SDK_DIR)
        set(_root "${STEAMWORKS_SDK_DIR}")
    elseif(DEFINED ENV{STEAMWORKS_SDK_DIR} AND NOT "$ENV{STEAMWORKS_SDK_DIR}" STREQUAL "")
        set(_root "$ENV{STEAMWORKS_SDK_DIR}")
    else()
        get_filename_component(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../steam/third_party/steamworks" ABSOLUTE)
    endif()

    set(_found FALSE)
    set(_include "")
    set(_lib "")
    set(_runtime "")
    set(_reason "")
    set(_official OFF)

    if(EXISTS "${_root}/public/steam/steam_api.h")
        set(_include "${_root}/public/steam")
        set(_official ON)
    elseif(EXISTS "${_root}/sdk/public/steam/steam_api.h")
        set(_root "${_root}/sdk")
        set(_include "${_root}/public/steam")
        set(_official ON)
    elseif(EXISTS "${_root}/include/steam_api.h")
        set(_include "${_root}/include")
        set(_official OFF)
    else()
        set(_reason "Steamworks SDK headers not found at '${_root}'")
    endif()

    if(NOT _reason)
        if(WIN32)
            if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
                set(_reason "Steam integration requires a 64-bit build (steam_api64)")
            elseif(_official)
                set(_lib "${_root}/redistributable_bin/win64/steam_api64.lib")
                set(_runtime "${_root}/redistributable_bin/win64/steam_api64.dll")
            else()
                set(_lib "${_root}/win64/lib/steam_api64.lib")
                set(_runtime "${_root}/win64/bin/steam_api64.dll")
            endif()
        elseif(UNIX AND NOT APPLE)
            if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
                set(_reason "Steam integration requires a 64-bit build")
            elseif(_official)
                set(_lib "${_root}/redistributable_bin/linux64/libsteam_api.so")
            else()
                set(_lib "${_root}/linux64/lib/libsteam_api.so")
            endif()
        else()
            set(_reason "Steam integration currently supports Windows and Linux x64 only")
        endif()
    endif()

    if(NOT _reason)
        if(_lib AND EXISTS "${_lib}")
            set(_found TRUE)
        else()
            set(_reason "Steamworks library not found at '${_lib}'")
        endif()
    endif()

    set(PETROL_STEAMWORKS_FOUND "${_found}" PARENT_SCOPE)
    set(PETROL_STEAMWORKS_INCLUDE_DIR "${_include}" PARENT_SCOPE)
    set(PETROL_STEAMWORKS_LIBRARY "${_lib}" PARENT_SCOPE)
    set(PETROL_STEAMWORKS_RUNTIME "${_runtime}" PARENT_SCOPE)
    set(PETROL_STEAMWORKS_ROOT "${_root}" PARENT_SCOPE)
    set(PETROL_STEAMWORKS_REASON "${_reason}" PARENT_SCOPE)
endfunction()
