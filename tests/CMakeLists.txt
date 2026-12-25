# Diesel/Lua module test suite migrated from the PetrolEngine base repository.
# Everything here links the local module targets and the installed PetrolEngine SDK.

set(PETROL_ENGINE_SOURCE_DIR "" CACHE PATH
    "Optional path to a PetrolEngine checkout for optional corpus-backed checks")

set(PETROL_DIESEL_TEST_SOURCES
    test_main.cpp
    diesel_character_mover_test.cpp
    digestvalue_test.cpp
    objref_test.cpp
    rpc_transport_test.cpp
    network_audit_test.cpp
    vector3_descriptor_test.cpp
    rpc_numeric_format_test.cpp
    rpc_loading_state_test.cpp
    network_lifecycle_test.cpp
    network_peers_test.cpp
    network_qos_test.cpp
    network_manager_test.cpp
    distribution_config_test.cpp
    worldsync_test.cpp
    worldsync3_test.cpp
    network_userdata_tag2_test.cpp
    worldsync_host_test.cpp
    scriptdata_writer_test.cpp
    scriptdataxml_test.cpp
    diesel_animation_import_test.cpp
    diesel_model_import_test.cpp
    render_template_db_test.cpp
    diesel_shader_resolver_test.cpp
    physics_effect_test.cpp
    context_config_test.cpp
    crateformat_test.cpp
    cratesource_test.cpp
    bundlesource_test.cpp
    factory_test.cpp
    packagemanager_test.cpp
    textlayout_test.cpp
    lightintensitydb_test.cpp
    animblender_test.cpp
    animation_driving_test.cpp
    animation_composite_test.cpp
    animstatemachine_test.cpp
    stateinstance_test.cpp
    modifier_test.cpp
    anim_expression_test.cpp
    input_layout_test.cpp
    unitmover_test.cpp
    unit_dependencies_network_test.cpp
    gamemounts_test.cpp
    xml_reader_tolerance_test.cpp
    diesel_timers_test.cpp
    navfield_test.cpp
    navigationsystem_test.cpp
    navsearchservice_test.cpp
    coverfield_test.cpp
    obstaclefield_test.cpp
    navlinkfilter_test.cpp
    navtrackerstate_test.cpp
)

add_executable(PetrolDieselTests ${PETROL_DIESEL_TEST_SOURCES})
target_compile_features(PetrolDieselTests PRIVATE cxx_std_20)
target_include_directories(PetrolDieselTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}"
)
target_compile_definitions(PetrolDieselTests PRIVATE
    PETROL_ENABLE_DIESEL
    PETROL_SOURCE_DIR="${PETROL_ENGINE_SOURCE_DIR}"
)
target_link_libraries(PetrolDieselTests PRIVATE
    PetrolEngine.DieselRuntime
    PetrolEngine::Engine
    PetrolEngine::zlib
)
add_test(NAME diesel_unit COMMAND PetrolDieselTests)
petrol_configure_test_runtime(diesel_unit)

# Lua/nav integration probe + embedded diesel runtime probes.
add_executable(PetrolDieselNavLuaProbe
    nav_lua_probe_main.cpp
    diesel_runtime_probe.cpp
)
target_compile_features(PetrolDieselNavLuaProbe PRIVATE cxx_std_20)
target_include_directories(PetrolDieselNavLuaProbe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}"
)
target_compile_definitions(PetrolDieselNavLuaProbe PRIVATE
    PETROL_ENABLE_DIESEL
    PETROL_SOURCE_DIR="${PETROL_ENGINE_SOURCE_DIR}"
)
target_link_libraries(PetrolDieselNavLuaProbe PRIVATE
    PetrolEngine.DieselRuntime
    PetrolEngine::Engine
    PetrolEngine::zlib
)
add_test(NAME nav_lua_probe COMMAND PetrolDieselNavLuaProbe)
add_test(NAME diesel_runtime_completion COMMAND PetrolDieselNavLuaProbe --diesel-completion)
add_test(NAME diesel_runtime_exec COMMAND PetrolDieselNavLuaProbe --diesel-exec)
add_test(NAME petrol_bindings COMMAND PetrolDieselNavLuaProbe --petrol-bindings)
petrol_configure_test_runtime(nav_lua_probe diesel_runtime_completion diesel_runtime_exec petrol_bindings)

add_executable(PetrolDieselDBModsProbe db_mods_probe.cpp)
target_compile_features(PetrolDieselDBModsProbe PRIVATE cxx_std_20)
target_include_directories(PetrolDieselDBModsProbe PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(PetrolDieselDBModsProbe PRIVATE PetrolEngine.DieselRuntime)
add_test(NAME db_mod_overrides COMMAND PetrolDieselDBModsProbe)
petrol_configure_test_runtime(db_mod_overrides)

add_executable(PetrolDieselScriptTeardownProbe script_teardown_probe.cpp)
target_compile_features(PetrolDieselScriptTeardownProbe PRIVATE cxx_std_20)
target_link_libraries(PetrolDieselScriptTeardownProbe PRIVATE PetrolEngine.Lua)
add_test(NAME script_teardown COMMAND PetrolDieselScriptTeardownProbe)
petrol_configure_test_runtime(script_teardown)

add_executable(PetrolDieselMissionAssetInspect mission_asset_inspect.cpp)
target_compile_features(PetrolDieselMissionAssetInspect PRIVATE cxx_std_20)
target_include_directories(PetrolDieselMissionAssetInspect PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(PetrolDieselMissionAssetInspect PRIVATE
    PetrolEngine.Diesel
    PetrolEngine::Render
)

if(TARGET petrol_diesel AND TARGET petrol_steam)
    add_executable(PetrolDieselModuleSmoke diesel_module_smoke_test.cpp)
    target_compile_features(PetrolDieselModuleSmoke PRIVATE cxx_std_20)
    target_include_directories(PetrolDieselModuleSmoke PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}"
    )
    target_compile_definitions(PetrolDieselModuleSmoke PRIVATE
        PETROL_DIESEL_MODULE_ROOT="${PETROL_MODULES_OUTPUT_DIR}/modules"
    )
    target_link_libraries(PetrolDieselModuleSmoke PRIVATE PetrolEngine::Engine)
    add_dependencies(PetrolDieselModuleSmoke petrol_diesel petrol_steam)
    add_test(NAME diesel_module_smoke COMMAND PetrolDieselModuleSmoke)
    petrol_configure_test_runtime(diesel_module_smoke)
    if(MSVC)
        target_compile_options(PetrolDieselModuleSmoke PRIVATE /bigobj)
        if(MSVC_IDE)
            target_compile_options(PetrolDieselModuleSmoke PRIVATE /MP)
        endif()
    endif()
endif()

if(MSVC)
    foreach(_target PetrolDieselTests PetrolDieselNavLuaProbe
                     PetrolDieselDBModsProbe PetrolDieselScriptTeardownProbe
                     PetrolDieselMissionAssetInspect)
        target_compile_options(${_target} PRIVATE /bigobj)
        if(MSVC_IDE)
            target_compile_options(${_target} PRIVATE /MP)
        endif()
    endforeach()
endif()

if(WIN32 AND PETROL_DIESEL_STEAM_API_RUNTIME)
    set(_petrol_steam_api_runtime "${PETROL_DIESEL_STEAM_API_RUNTIME}")
    if(EXISTS "${_petrol_steam_api_runtime}")
        foreach(_target PetrolDieselTests PetrolDieselNavLuaProbe
                         PetrolDieselDBModsProbe PetrolDieselMissionAssetInspect)
            add_custom_command(TARGET ${_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${_petrol_steam_api_runtime}"
                        "$<TARGET_FILE_DIR:${_target}>/steam_api64.dll"
                COMMENT "Staging steam_api64.dll beside ${_target}"
            )
        endforeach()
    endif()
endif()
