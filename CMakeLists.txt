cmake_minimum_required(VERSION 3.23)
project(PetrolEngineModules LANGUAGES C CXX ASM)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose the type of build." FORCE)
endif()

if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
if(NOT CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
if(NOT CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endif()
foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}")
endforeach()
set(PETROL_MODULES_OUTPUT_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}" CACHE PATH
    "Directory where built module plugins (modules/<id>/) and tests are staged")

find_package(PetrolEngine REQUIRED)

# Some older build-tree SDK copies predate the helper being included by
# PetrolEngineConfig.cmake. Load the helper explicitly when petrol_add_module is not yet defined.
if(NOT COMMAND petrol_add_module)
    foreach(_petrol_helper_candidate
            "${PetrolEngine_DIR}/PetrolEngineModuleHelpers.cmake"
            "${PETROL_SDK_LIB_DIR}/cmake/PetrolEngine/PetrolEngineModuleHelpers.cmake"
            "${CMAKE_CURRENT_SOURCE_DIR}/../petrolengine-public/cmake/PetrolEngineModuleHelpers.cmake")
        if(EXISTS "${_petrol_helper_candidate}")
            include("${_petrol_helper_candidate}")
            break()
        endif()
    endforeach()
    if(NOT COMMAND petrol_add_module)
        message(FATAL_ERROR
            "PetrolEngine SDK at '${PetrolEngine_DIR}' does not provide PetrolEngineModuleHelpers.cmake (petrol_add_module).")
    endif()
endif()

option(PETROL_MODULES_BUILD_STEAM "Build the external Steam module" ON)
option(PETROL_MODULES_BUILD_DIESEL "Build the external Diesel/Lua modules" ON)
option(PETROL_MODULES_BUILD_SOURCE "Build the C# Source game mount, viewer and tests (requires dotnet and Petrol.Api.dll)" ON)
option(PETROL_MODULES_BUILD_TESTS "Build external module tests" ON)

if(PETROL_MODULES_BUILD_TESTS)
    enable_testing()
endif()

set(_petrol_all_module_targets)

if(PETROL_MODULES_BUILD_STEAM)
    add_subdirectory(steam)
    if(TARGET petrol_steam)
        list(APPEND _petrol_all_module_targets petrol_steam)
    endif()
endif()

if(PETROL_MODULES_BUILD_DIESEL)
    if(PETROL_MODULES_BUILD_TESTS)
        set(PETROL_LUA_BUILD_TESTS ON CACHE BOOL "Build standalone Lua backend tests" FORCE)
    endif()
    add_subdirectory(lua)
    add_subdirectory(diesel)
    if(TARGET petrol_diesel)
        list(APPEND _petrol_all_module_targets petrol_diesel)
    endif()
endif()

if(PETROL_MODULES_BUILD_TESTS AND PETROL_MODULES_BUILD_DIESEL)
    add_subdirectory(tests)
endif()

if(PETROL_MODULES_BUILD_SOURCE)
    find_program(PETROL_DOTNET dotnet)
    set(PETROL_SOURCE_API_DLL "" CACHE FILEPATH "Path to the Petrol.Api.dll used by the C# Source module")
    if(NOT PETROL_SOURCE_API_DLL OR NOT EXISTS "${PETROL_SOURCE_API_DLL}")
        if(DEFINED PETROL_API_DLL AND EXISTS "${PETROL_API_DLL}")
            set(PETROL_SOURCE_API_DLL "${PETROL_API_DLL}" CACHE FILEPATH
                "Path to the Petrol.Api.dll used by the C# Source module" FORCE)
        endif()
    endif()
    if(NOT PETROL_SOURCE_API_DLL OR NOT EXISTS "${PETROL_SOURCE_API_DLL}")
        foreach(_rel_candidate
                "../petrolengine-public/build/install/release/bin/managed/Petrol.Api.dll"
                "../petrolengine-public/build/install/release/bin/Petrol.Api.dll"
                "../petrolengine-public/build/out/release/bin/managed/Petrol.Api.dll"
                "../petrolengine-public/build/out/release/Petrol.Api.dll")
            get_filename_component(_petrol_api_candidate
                "${CMAKE_CURRENT_SOURCE_DIR}/${_rel_candidate}" ABSOLUTE)
            if(EXISTS "${_petrol_api_candidate}")
                set(PETROL_SOURCE_API_DLL "${_petrol_api_candidate}" CACHE FILEPATH
                    "Path to the Petrol.Api.dll used by the C# Source module" FORCE)
                break()
            endif()
        endforeach()
    endif()
    if(NOT PETROL_DOTNET)
        message(STATUS "C# Source module: disabled — .NET SDK (dotnet) not found.")
    elseif(NOT PETROL_SOURCE_API_DLL OR NOT EXISTS "${PETROL_SOURCE_API_DLL}")
        message(STATUS
            "C# Source module: disabled — Petrol.Api.dll not found. "
            "Build PetrolEngine with PETROL_ENABLE_CSHARP=ON or pass -DPETROL_SOURCE_API_DLL=<path>.")
    else()
        message(STATUS "C# Source module: enabled (${PETROL_SOURCE_API_DLL})")
        add_subdirectory(source)
        if(TARGET PetrolSourceMountBuild)
            list(APPEND _petrol_all_module_targets PetrolSourceMountBuild)
        endif()
    endif()
endif()

# Umbrella target to build all enabled modules in one step (`cmake --build ... --target modules`).
add_custom_target(modules DEPENDS ${_petrol_all_module_targets})
