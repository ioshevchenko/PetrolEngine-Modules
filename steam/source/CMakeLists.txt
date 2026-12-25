add_library(PetrolEngine.Steam STATIC
    Steam.cpp
    Steam.hpp
    SteamLobby.cpp
    SteamLobby.hpp
    LobbyBrowser.cpp
    LobbyBrowser.hpp
    InventoryHandler.cpp
    InventoryHandler.hpp
    LBHandler.cpp
    LBHandler.hpp
    SAHandler.cpp
    SAHandler.hpp
    VoiceBackend.cpp
    VoiceBackend.hpp
    VoipHandler.cpp
    VoipHandler.hpp
    SteamP2PTransport.cpp
    SteamP2PTransport.hpp
    SteamGameDiscovery.cpp
    SteamGameDiscovery.hpp
)

set(STEAM_ROOT "${PROJECT_SOURCE_DIR}/external/${PLATFORM}/steam/${CMAKE_HOST_SYSTEM_PROCESSOR}")
target_include_directories(PetrolEngine.Steam PUBLIC
    "${PROJECT_SOURCE_DIR}/modules"
    "${PROJECT_SOURCE_DIR}/external/include/steam"
)
target_link_libraries(PetrolEngine.Steam
    PUBLIC PetrolEngine.Core
    PRIVATE SDL3::SDL3 "${STEAM_ROOT}/lib/steam_api64.lib"
)

if(WIN32)
    add_custom_target(SteamCopy
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${STEAM_ROOT}/bin/steam_api64.dll" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        COMMENT "Copying Steam API DLL"
        VERBATIM
    )
    add_dependencies(PetrolEngine.Steam SteamCopy)
endif()
