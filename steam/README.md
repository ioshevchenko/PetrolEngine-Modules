# PetrolEngine Steam module

## Dynamic plugin (`petrol_steam`)

- Module id: `steam`
- Version: `1.0.0`
- ABI: lightweight C++ module contract (`engine/ModuleCpp.hpp`),
  `core::IEngineModule` + exported `petrol_module_descriptor()` carrying
  `PETROL_BUILD_ID`.
- Manifest: `petrol_steam.module.json` (`entry`: `petrol_module_descriptor`).

`initialize()` registers through `core::EngineModuleRegistry`:

- game discovery provider id `steam` with `config_root_key="steamRoot"`:
  - `discoverLibraryRoots` emits the configured/default Steam root and every
    numeric entry from `steamapps/libraryfolders.vdf` (nested `{ "path" ... }`
    and legacy string entries), plus Windows registry / Linux / macOS default
    root fallbacks.
  - `findAppDirectory` validates `appmanifest_<id>.acf` `AppState`
    `appid`/`installdir`, rejects path traversal (`..`, `.`, separators, `:`),
    and resolves `steamapps/common/<installdir>`.
- platform language provider returning the Steam client's current game
  language when Steamworks initialized successfully, otherwise empty.
- mode-selected hook that reads `extensions.steam.app_id` from the chosen mode
  manifest (falling back to `steam_app_id`), exports `SteamAppId`/`SteamGameId`
  when not already configured, and then initializes Steamworks once.

`initialize()` itself does not call `SteamAPI_Init()`, so discovery-only commands
and modes without a Steam app id never touch Steamworks. The module pumps
`SteamAPI_RunCallbacks()` in `pump()` only while it owns the API and calls
`SteamAPI_Shutdown()` once during `shutdown()`. If the Steam client is not
running, initialization still succeeds and language queries return empty.

## Layout

- `plugin/SteamModule.cpp` - dynamic module implementation.
- `petrol_steam.module.json` - module manifest.
- `source/` - legacy Steam C++ classes kept for reference.
- `tests/` - legacy Steam tests (`steam_completion_test.cpp`,
  `voice_handler_test.cpp`) with a vendored `test_main.hpp/.cpp` harness.
- `third_party/steamworks/` - local-only Steamworks SDK drop location
  (git-ignored; Valve's Steamworks SDK license prohibits redistributing SDK
  headers and binaries in public repositories).

## Build

The Steamworks SDK is **not** included in this repository. Download it from
`https://partner.steamgames.com/` and either:

- pass `-DSTEAMWORKS_SDK_DIR=<path to extracted sdk>` (or set the
  `STEAMWORKS_SDK_DIR` environment variable) — supports both the official Valve
  SDK layout (`public/steam/` + `redistributable_bin/`) and the local layout
  (`include/` + `win64/`/`linux64/`); or
- unpack it into `steam/third_party/steamworks/`.

If the SDK is not present, CMake skips `petrol_steam` with a status message so
the rest of `petrolengine-modules` (Diesel/Lua) still builds cleanly.

The module is built as part of the top-level `petrolengine-modules` project
against the installed PetrolEngine SDK (`-DPetrolEngine_DIR=<path>/cmake/PetrolEngine`,
`find_package(PetrolEngine REQUIRED)`, linking `PetrolEngine::Engine`). Optional
legacy library/tests are built only
when `PETROL_STEAM_BUILD_LEGACY=ON` and `PETROL_STEAM_BASE_DIR=<PetrolEngine
root>` is provided. The legacy tests also need an `SDL3.dll`/`libSDL3.so` on
the runtime search path; pass `PETROL_STEAM_SDL3_LIB=<path to SDL3 lib>` if
auto-detection does not find one in the base tree's build output.
