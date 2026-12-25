# LuaJIT/sol2 script VM backend for the external Diesel module.
#
# The engine's neutral scripting lifetime/reference abstractions come from the
# installed PetrolEngine SDK (PetrolEngine::Scripting). LuaJIT and sol2 are
# submodules under third_party/, and LuaJIT-CMake is a locally patched wrapper;
# all are linked into PetrolEngine.Lua.
cmake_minimum_required(VERSION 3.23)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(PetrolLua LANGUAGES C CXX ASM)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(PetrolEngine REQUIRED)

# LuaJIT-CMake reads this cache variable; default is ../LuaJIT/src relative to
# third_party/LuaJIT-CMake. Override with -DLUAJIT_DIR=<path> if needed.
set(LUAJIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/LuaJIT/src"
    CACHE PATH "Location of luajit sources")

set(_petrol_lua_saved_shared "${BUILD_SHARED_LIBS}")
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(third_party/sol2 EXCLUDE_FROM_ALL)
add_subdirectory(third_party/LuaJIT-CMake EXCLUDE_FROM_ALL)
set(BUILD_SHARED_LIBS "${_petrol_lua_saved_shared}")

add_library(PetrolEngine.Lua STATIC
    scripting/ScriptEngine.cpp
    scripting/ScriptEngine.hpp
    scripting/ScriptCallbackLua.cpp
    scripting/ScriptCallbackLua.hpp
    scripting/TypeRegistry.hpp
)
add_library(petrol_lua ALIAS PetrolEngine.Lua)

# sol2 config must be identical across every TU that includes sol, otherwise the exception
# handler / safety trampolines differ per binding and C++ exceptions thrown from bindings get
# swallowed by LuaJIT as an opaque "C++ exception" instead of routing through our handler.
target_compile_definitions(PetrolEngine.Lua PUBLIC
    SOL_ALL_SAFETIES_ON=1
    SOL_LUAJIT=1
    SOL_EXCEPTIONS_SAFE_PROPAGATION=1
)

# Keeps the historical "scripting/..." include spelling working for the Lua backend headers
# (scripting/ScriptEngine.hpp, scripting/ScriptCallbackLua.hpp, scripting/TypeRegistry.hpp).
target_include_directories(PetrolEngine.Lua PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

if(MSVC)
    target_compile_options(PetrolEngine.Lua PRIVATE /utf-8 /W3)
else()
    target_compile_options(PetrolEngine.Lua PRIVATE -Wall -Wextra)
endif()

target_link_libraries(PetrolEngine.Lua
    PUBLIC
        PetrolEngine::Scripting
        LuaJIT
        sol2
)

option(PETROL_LUA_BUILD_TESTS "Build standalone Lua backend tests" OFF)
if(PETROL_LUA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
