# External Diesel module.
#
# Built out-of-tree against the installed PetrolEngine CMake SDK:
#   find_package(PetrolEngine REQUIRED)
#   target_link_libraries(petrol_diesel PRIVATE PetrolEngine::Engine ...)
#
# zlib and pugixml are exposed by the installed PetrolEngine SDK as
# PetrolEngine::zlib and PetrolEngine::pugixml; no third_party/zlib copy is
# vendored by this repository.
find_package(PetrolEngine REQUIRED)

if(NOT DEFINED PETROL_MODULES_OUTPUT_DIR)
    set(PETROL_MODULES_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
endif()

# Generic Diesel format/mount kernel. Kept as PetrolEngine.Diesel for existing tests/tools that
# only need formats, package sources and game mount builders.
add_library(PetrolEngine.Diesel STATIC
    runtime/Application.cpp
    runtime/Application.h
    runtime/Configs.hpp
    runtime/SystemInfo.cpp
    runtime/SystemInfo.hpp
    formats/ContextConfig.hpp
    formats/SaveDataSerializer.cpp
    formats/SaveDataSerializer.hpp
    formats/SaveTaskType.hpp
    formats/Distribution.cpp
    formats/Distribution.hpp
    formats/DistributionConfig.cpp
    formats/DistributionConfig.hpp
    formats/DistributionCredentials.cpp
    formats/DistributionCredentials.hpp
    formats/ContextLoader.cpp
    formats/ContextLoader.hpp
    formats/DieselAnimationAssetDecoder.cpp
    formats/DieselAnimationAssetDecoder.hpp
    formats/DieselAnimExpression.cpp
    formats/DieselAnimExpression.hpp
    formats/DieselAnimationDecoder.cpp
    formats/DieselAnimationDecoder.hpp
    formats/DieselModelLoader.cpp
    formats/DieselModelLoader.hpp
    formats/ModelHeader.hpp
    formats/FontParser.cpp
    formats/FontParser.hpp
    formats/FontHeader.hpp
    formats/RenderTemplateTable.cpp
    formats/RenderTemplateTable.hpp
    formats/RenderTemplateDB.cpp
    formats/RenderTemplateDB.hpp
    formats/DieselShaderResolver.cpp
    formats/DieselShaderResolver.hpp
    formats/LightIntensityDB.cpp
    formats/LightIntensityDB.hpp
    formats/RpcSettingsScriptData.cpp
    formats/RpcSettingsScriptData.hpp
    formats/StringsParser.cpp
    formats/StringsParser.hpp
    formats/ScriptDataParser.cpp
    formats/ScriptDataParser.hpp
    formats/PhysicEffectResource.cpp
    formats/PhysicEffectResource.hpp
    formats/ScriptDataWriter.cpp
    formats/ScriptDataWriter.hpp
    formats/ScriptDataXml.cpp
    formats/ScriptDataXml.hpp
    formats/DieselXmlCompat.cpp
    formats/DieselXmlCompat.hpp
    network/BitStream.hpp
    network/Compression.cpp
    network/Compression.hpp
    network/DeferredDispatch.hpp
    network/HostUnitSpawn.hpp
    network/LoadingKeepalive.hpp
    network/LuaValue.hpp
    network/NetworkSpawn.hpp
    network/Quantization.hpp
    network/RpcCodec.cpp
    network/RpcCodec.hpp
    network/RpcConnection.cpp
    network/RpcConnection.hpp
    network/RpcManager.cpp
    network/RpcManager.hpp
    network/RpcRegistry.cpp
    network/RpcRegistry.hpp
    network/RpcSettingsParsing.hpp
    network/RpcValue.hpp
    network/SnapshotReceiver.hpp
    network/UnitDataBlob.hpp
    network/UnitNetworkManager.cpp
    network/UnitNetworkManager.h
    network/WorldStream.hpp
    network/WorldSyncCodec.hpp
    network/WorldSyncProfile.hpp
    world/UnitExtensionSpec.hpp
    world/UnitMoverSpec.cpp
    world/UnitMoverSpec.hpp
    world/UnitDependencySpec.cpp
    world/UnitDependencySpec.hpp
    world/UnitNetworkSpec.cpp
    world/UnitNetworkSpec.hpp
    world/DieselUnitMetadata.cpp
    world/DieselUnitMetadata.hpp
    mount/Bundle.cpp
    mount/Bundle.hpp
    mount/BundleFormat.hpp
    mount/BundleDatabase.cpp
    mount/BundleDatabase.hpp
    mount/BundleDatabaseFormat.hpp
    mount/MultiBundle.cpp
    mount/MultiBundle.hpp
    mount/BundlePackageSource.cpp
    mount/BundlePackageSource.hpp
    mount/BundleDecrypt.hpp
    mount/CrateFormat.cpp
    mount/CrateFormat.hpp
    mount/CratePackageSource.cpp
    mount/CratePackageSource.hpp
    mount/PackageSourceFactory.cpp
    mount/PackageSourceFactory.hpp
    mount/DieselGameMount.cpp
    mount/DieselGameMount.hpp
)

target_include_directories(PetrolEngine.Diesel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(PetrolEngine.Diesel PUBLIC PetrolEngine::Core PRIVATE PetrolEngine::Render PetrolEngine::Network PetrolEngine::zlib PetrolEngine::pugixml)

# Generic Diesel UI (widgets/overlay); independent of any game profile.
add_library(PetrolEngine.DieselUI STATIC
    ui/BaseWidget.cpp
    ui/BaseWidget.hpp
    ui/PanelWidget.cpp
    ui/PanelWidget.hpp
    ui/BitmapWidget.cpp
    ui/BitmapWidget.hpp
    ui/MultiBitmapWidget.cpp
    ui/MultiBitmapWidget.hpp
    ui/RectWidget.cpp
    ui/RectWidget.hpp
    ui/PolygonWidget.cpp
    ui/PolygonWidget.hpp
    ui/PolylineWidget.cpp
    ui/PolylineWidget.hpp
    ui/TextWidget.cpp
    ui/TextWidget.hpp
    ui/TextLayout.cpp
    ui/TextLayout.hpp
    ui/VideoWidget.cpp
    ui/VideoWidget.hpp
    ui/Gui.cpp
    ui/Gui.hpp
    ui/Workspace.cpp
    ui/Workspace.hpp
    ui/Overlay.cpp
    ui/Overlay.hpp
    ui/Rect.hpp
    ui/DieselWorldGui.cpp
    ui/DieselWorldGui.hpp
)
target_include_directories(PetrolEngine.DieselUI PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(PetrolEngine.DieselUI
    PUBLIC
        PetrolEngine::Core
        PetrolEngine::Render
        PetrolEngine::Input
        PetrolEngine::Video
)

# Generic Diesel runtime: format/world/network adapters, engine provider registration,
# profile-agnostic DieselRuntime and generic Lua bindings. No PD2 profile or RmlUi dependency.
add_library(PetrolEngine.DieselCore STATIC
    runtime/DieselUnitRegistry.cpp
    runtime/DieselUnitRegistry.hpp
    runtime/DieselTimers.cpp
    runtime/DieselTimers.hpp
    formats/DieselMaterialConfig.cpp
    formats/DieselMaterialConfig.hpp
    formats/DieselPhysicsSettings.cpp
    formats/DieselPhysicsSettings.hpp
    formats/DieselEngineProviders.cpp
    formats/DieselEngineProviders.hpp
    world/UnitSnapshotAdapter.cpp
    world/UnitSnapshotAdapter.hpp
    world/DieselWorldState.cpp
    world/DieselWorldState.hpp
    world/DieselPhysicsMetadata.cpp
    world/DieselPhysicsMetadata.hpp
    world/DieselCharacterMover.cpp
    world/DieselCharacterMover.hpp
    world/DieselWorldLoader.cpp
    world/DieselWorldLoader.hpp
    navigation/NavField.cpp
    navigation/NavField.hpp
    navigation/NavigationSystem.cpp
    navigation/NavigationSystem.hpp
    navigation/NavSearchService.cpp
    navigation/NavSearchService.hpp
    navigation/CoverField.cpp
    navigation/CoverField.hpp
    navigation/ObstacleField.cpp
    navigation/ObstacleField.hpp
    navigation/NavLinkFilter.cpp
    navigation/NavLinkFilter.hpp
    navigation/NavTrackerState.hpp
    network/SnapshotApply.hpp
    runtime/AsyncUnitLoader.cpp
    runtime/IDieselGameProfile.hpp
    runtime/DieselRuntime.cpp
    runtime/SaveGameManager.cpp
    runtime/SaveGameManager.hpp
    runtime/DieselLua.cpp
    runtime/DieselLua.hpp
    runtime/PhysicsEffectManager.cpp
    runtime/PhysicsEffectManager.hpp
    runtime/bindings/HttpCurlBinding.cpp
    runtime/bindings/HttpCurlBinding.hpp
    runtime/bindings/ScriptCallbackBinding.hpp
    runtime/bindings/IdstringBinding.cpp
    runtime/bindings/IdstringBinding.hpp
    runtime/bindings/Vector3Binding.cpp
    runtime/bindings/Vector3Binding.hpp
    runtime/bindings/PolarBinding.cpp
    runtime/bindings/PolarBinding.hpp
    runtime/bindings/SystemInfoBinding.cpp
    runtime/bindings/SystemInfoBinding.hpp
    runtime/bindings/Utf8Binding.cpp
    runtime/bindings/Utf8Binding.hpp
    runtime/bindings/ApplicationBinding.cpp
    runtime/bindings/ApplicationBinding.hpp
    runtime/bindings/ColorBinding.cpp
    runtime/bindings/ColorBinding.hpp
    runtime/bindings/RotationBinding.cpp
    runtime/bindings/RotationBinding.hpp
    runtime/bindings/EffectManagerBinding.cpp
    runtime/bindings/EffectManagerBinding.hpp
    runtime/bindings/WorldBinding.cpp
    runtime/bindings/WorldBinding.hpp
    runtime/bindings/NavSystemAccess.hpp
    runtime/bindings/QuadFieldBinding.cpp
    runtime/bindings/QuadFieldBinding.hpp
    runtime/bindings/GuiBinding.cpp
    runtime/bindings/GuiBinding.hpp
    runtime/bindings/LightIntensityDBBinding.cpp
    runtime/bindings/LightIntensityDBBinding.hpp
    runtime/bindings/UtilityBinding.cpp
    runtime/bindings/UtilityBinding.hpp
    runtime/bindings/MainDBBinding.cpp
    runtime/bindings/MainDBBinding.hpp
    runtime/bindings/TimerManagerBinding.cpp
    runtime/bindings/TimerManagerBinding.hpp
    runtime/bindings/LocalizerBinding.cpp
    runtime/bindings/LocalizerBinding.hpp
    runtime/bindings/InputBinding.cpp
    runtime/bindings/InputBinding.hpp
    runtime/bindings/PackageManagerBinding.cpp
    runtime/bindings/PackageManagerBinding.hpp
    runtime/bindings/MathBinding.cpp
    runtime/bindings/MathBinding.hpp
    runtime/bindings/TextureCacheBinding.cpp
    runtime/bindings/TextureCacheBinding.hpp
    runtime/bindings/SoundDeviceBinding.cpp
    runtime/bindings/SoundDeviceBinding.hpp
    runtime/bindings/LoadingEnvironmentBinding.cpp
    runtime/bindings/LoadingEnvironmentBinding.hpp
    runtime/bindings/SaveGameManagerBinding.cpp
    runtime/bindings/SaveGameManagerBinding.hpp
    runtime/bindings/RenderSettingsBinding.cpp
    runtime/bindings/RenderSettingsBinding.hpp
    runtime/bindings/SteamBinding.hpp
    runtime/bindings/SteamStubBinding.cpp
    runtime/bindings/NetworkBinding.cpp
    runtime/bindings/NetworkBinding.hpp
    runtime/bindings/AnimationManagerBinding.cpp
    runtime/bindings/AnimationManagerBinding.hpp
    runtime/bindings/SystemFSBinding.cpp
    runtime/bindings/SystemFSBinding.hpp
    runtime/bindings/EventManagerBinding.cpp
    runtime/bindings/EventManagerBinding.hpp
    runtime/bindings/PetrolBinding.cpp
    runtime/bindings/PetrolBinding.hpp
    runtime/bindings/ScriptDataBridge.cpp
    runtime/bindings/ScriptDataBridge.hpp
)
# Real Steam backend (legacy Steam C++ classes + Steamworks SDK) compiled into the
# Diesel module. The separate petrol_steam module provides game discovery and the
# platform language provider through the neutral module registry.
#
# Steamworks SDK is not redistributed with this repository. Resolve it from
# STEAMWORKS_SDK_DIR (cache/env) or a local steam/third_party/steamworks drop.
# If it is absent, fall back to SteamStubBinding.cpp so Diesel still builds.
set(STEAM_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../steam/source")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/PetrolSteamworks.cmake")
petrol_find_steamworks()

set(PETROL_DIESEL_STEAM_BACKEND OFF)
set(STEAMWORKS_INCLUDE "${PETROL_STEAMWORKS_INCLUDE_DIR}")
set(STEAM_API_LIB "${PETROL_STEAMWORKS_LIBRARY}")
set(STEAM_API_RUNTIME "${PETROL_STEAMWORKS_RUNTIME}")
if(PETROL_STEAMWORKS_FOUND)
    set(PETROL_DIESEL_STEAM_BACKEND ON)
    message(STATUS "Diesel Steam backend: enabled (${STEAM_API_LIB})")
else()
    message(STATUS
        "Diesel Steam backend: disabled — ${PETROL_STEAMWORKS_REASON}. "
        "Pass -DSTEAMWORKS_SDK_DIR=<path> or set STEAMWORKS_SDK_DIR; "
        "Diesel builds with Steam stub bindings.")
endif()

if(PETROL_DIESEL_STEAM_BACKEND)
    add_library(petrol_steam_backend STATIC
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
    )
    target_include_directories(petrol_steam_backend PUBLIC
        "${STEAM_SOURCE_DIR}"
        "${STEAMWORKS_INCLUDE}"
    )
    target_link_libraries(petrol_steam_backend
        PUBLIC
            PetrolEngine::Core
            PetrolEngine::Network
        PRIVATE
            PetrolEngine::SDL3
            "${STEAM_API_LIB}"
    )
    if(WIN32)
        target_link_libraries(petrol_steam_backend PRIVATE Advapi32)
    endif()
    if(MSVC)
        if(MSVC_IDE)
            target_compile_options(petrol_steam_backend PRIVATE /MP)
        endif()
        target_compile_definitions(petrol_steam_backend PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
        set_target_properties(petrol_steam_backend PROPERTIES
            ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}"
        )
    endif()
endif()

target_include_directories(PetrolEngine.DieselCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
if(MSVC)
    target_compile_options(PetrolEngine.DieselCore PRIVATE /bigobj)
    target_compile_options(PetrolEngine.DieselUI PRIVATE /bigobj)
    if(MSVC_IDE)
        target_compile_options(PetrolEngine.DieselCore PRIVATE /MP)
        target_compile_options(PetrolEngine.DieselUI PRIVATE /MP)
    endif()
endif()
target_link_libraries(PetrolEngine.DieselCore
    PUBLIC
        PetrolEngine.Diesel
        PetrolEngine.DieselUI
        PetrolEngine.Lua
    PRIVATE
        PetrolEngine::Scripting
        PetrolEngine::Network
        PetrolEngine::Render
        PetrolEngine::Input
        PetrolEngine::Other
        PetrolEngine::Physics
)
if(PETROL_DIESEL_STEAM_BACKEND)
    target_sources(PetrolEngine.DieselCore PRIVATE
        runtime/bindings/SteamBinding.cpp
        runtime/bindings/SteamLuaApi.cpp
    )
    target_compile_definitions(PetrolEngine.DieselCore PUBLIC PETROL_ENABLE_STEAM)
    target_link_libraries(PetrolEngine.DieselCore PUBLIC petrol_steam_backend)
endif()
set(PETROL_DIESEL_STEAM_API_RUNTIME "${STEAM_API_RUNTIME}" CACHE INTERNAL
    "Steam API runtime DLL for Diesel tests (empty if Steam backend disabled)")

# PD2 mount factories and PD2 override policy. Depends only on the generic Diesel mount kernel
# so lightweight tests/tools can use PD2 mounts without the DieselCore runtime dependency graph.
add_library(PetrolEngine.DieselPd2Mounts STATIC
    profiles/pd2/Pd2Mounts.cpp
    profiles/pd2/Pd2Mounts.hpp
)
target_include_directories(PetrolEngine.DieselPd2Mounts PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(PetrolEngine.DieselPd2Mounts PUBLIC PetrolEngine.Diesel)

# PD2 profile + PD2-specific bindings + the Diesel module bootstrap. Depends on DieselCore;
# DieselCore never depends back on this target.
add_library(PetrolEngine.DieselPd2 STATIC
    runtime/input/Pd2InputLayout.cpp
    runtime/input/Pd2InputLayout.hpp
    profiles/pd2/Pd2Profile.cpp
    profiles/pd2/Pd2Profile.hpp
    profiles/pd2/bindings/DiscordBinding.cpp
    profiles/pd2/bindings/DiscordBinding.hpp
    profiles/pd2/bindings/SocialHubFriendsBinding.cpp
    profiles/pd2/bindings/SocialHubFriendsBinding.hpp
    profiles/pd2/bindings/LightFXBinding.cpp
    profiles/pd2/bindings/LightFXBinding.hpp
    profiles/pd2/bindings/ModWorkshopBinding.cpp
    profiles/pd2/bindings/ModWorkshopBinding.hpp
    profiles/pd2/bindings/DistributionBinding.cpp
    profiles/pd2/bindings/DistributionBinding.hpp
)
target_include_directories(PetrolEngine.DieselPd2 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
if(MSVC)
    target_compile_options(PetrolEngine.DieselPd2 PRIVATE /bigobj)
    if(MSVC_IDE)
        target_compile_options(PetrolEngine.DieselPd2 PRIVATE /MP)
    endif()
endif()
target_link_libraries(PetrolEngine.DieselPd2
    PUBLIC
        PetrolEngine.DieselCore
        PetrolEngine.DieselPd2Mounts
        PetrolEngine::Input
    PRIVATE
        PetrolEngine::Scripting
        PetrolEngine::Network
)

# Compatibility umbrella target for existing executables/tests/probes.
add_library(PetrolEngine.DieselRuntime INTERFACE)
target_include_directories(PetrolEngine.DieselRuntime INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(PetrolEngine.DieselRuntime
    INTERFACE
        PetrolEngine.DieselCore
        PetrolEngine.DieselPd2
        PetrolEngine.DieselUI
)

# Dynamic C++ module loaded by the engine through ModuleHost
# (diesel.module.json + petrol_diesel.dll / libpetrol_diesel.so).
set(_diesel_runtime_files)
# The separate steam module already ships steam_api64.dll in modules/steam/; avoid
# duplicating it into modules/diesel/ when that module is part of the build.
if(WIN32 AND PETROL_DIESEL_STEAM_BACKEND AND STEAM_API_RUNTIME AND NOT TARGET petrol_steam)
    list(APPEND _diesel_runtime_files "${STEAM_API_RUNTIME}")
endif()
petrol_add_module(petrol_diesel
    ID diesel
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/diesel.module.json"
    SOURCES
        runtime/DieselEngineModule.cpp
        runtime/DieselEngineModule.hpp
    ASSETS_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/modes"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
    RUNTIME_FILES ${_diesel_runtime_files}
)
target_include_directories(petrol_diesel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(petrol_diesel PRIVATE PetrolEngine.Lua PetrolEngine.DieselRuntime)
