# Standalone Lua backend tests: link the built petrol_lua static library and
# exercise the real LuaJIT/sol2 state plus the neutral callback seam.

add_executable(petrol_lua_teardown_probe script_teardown_probe.cpp)
target_link_libraries(petrol_lua_teardown_probe PRIVATE petrol_lua)
if(MSVC)
    target_compile_options(petrol_lua_teardown_probe PRIVATE /utf-8 /W3)
endif()
add_test(NAME lua_teardown_probe COMMAND petrol_lua_teardown_probe)

add_executable(petrol_lua_smoke lua_smoke_test.cpp)
target_link_libraries(petrol_lua_smoke PRIVATE petrol_lua)
if(MSVC)
    target_compile_options(petrol_lua_smoke PRIVATE /utf-8 /W3)
endif()
add_test(NAME lua_backend_smoke COMMAND petrol_lua_smoke)
petrol_configure_test_runtime(lua_teardown_probe lua_backend_smoke)
