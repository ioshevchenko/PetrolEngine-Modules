# PetrolEngine external modules

Out-of-tree dynamic C++ modules for PetrolEngine. Modules use the lightweight
`engine/ModuleCpp.hpp` contract (`core::IEngineModule` + exported
`petrol_module_descriptor()` carrying `PETROL_BUILD_ID`) and are built against
the installed PetrolEngine CMake SDK via `find_package(PetrolEngine REQUIRED)`.

## Layout

- `diesel/` - the Diesel runtime module (`petrol_diesel` + `diesel.module.json`).
  It depends on the `steam` module for game discovery/language, compiles the
  real Steam backend (Steamworks SDK + `steam/source`) when the SDK is available,
  and links `zlib` through the PetrolEngine SDK target `PetrolEngine::zlib`.
- `lua/` - the LuaJIT/sol2 scripting backend (`PetrolEngine.Lua` static
  library) used by Diesel. LuaJIT and sol2 are tracked as git submodules under
  `lua/third_party/`; the small CMake wrapper in `lua/third_party/LuaJIT-CMake`
  carries local MSVC/Windows fixes.
- `steam/` - the Steam integration module (`petrol_steam` +
  `petrol_steam.module.json`). Valve's Steamworks SDK is not committed; it is
  loaded locally from a git-ignored directory or external path.
- `tests/` - migrated Diesel/Lua tests and probes built against the local
  modules and the PetrolEngine SDK.

## Build

Clone with submodules (`LuaJIT` and `sol2`):

```bash
git clone --recursive https://github.com/ioshevchenko/PetrolEngine-Modules.git
cd PetrolEngine-Modules
```

Build and install the PetrolEngine SDK first (for example from the sibling
`petrolengine-public` checkout; the `release` preset installs it under
`../petrolengine-public/build/install/release/`), with Slang and FFmpeg available
as described in the engine README. Then configure the modules with Ninja or a
Visual Studio generator, passing the installed SDK config directory and,
optionally, the local Steamworks SDK location:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DPetrolEngine_DIR=<path-to>/petrolengine-sdk/lib/cmake/PetrolEngine `
  -DSTEAMWORKS_SDK_DIR=<path-to>/steamworks-sdk
cmake --build build
```

`PetrolEngine_DIR` may point at `../petrolengine-public/build/install/release/lib/cmake/PetrolEngine`
(the `release` CMake preset already supplies the matching engine and test
`PATH` defaults). `STEAMWORKS_SDK_DIR` is optional and may also be supplied via
the `STEAMWORKS_SDK_DIR` environment variable; if neither is set, CMake looks
for a local unpacked SDK in `steam/third_party/steamworks/` (git-ignored). It
must contain either the official Valve layout (`public/steam/` +
`redistributable_bin/`) or the local layout (`include/` + `win64/`/`linux64/`).
If the SDK is missing, `petrol_steam` is skipped and the Diesel/Lua modules
still build using the Steam stub bindings.

Outputs are staged under `build/bin/modules/<id>/`:
- `modules/diesel/petrol_diesel.dll`, `diesel.module.json` and `modes/payday2.json`
- `modules/steam/petrol_steam.dll`, `petrol_steam.module.json` and
  `steam_api64.dll` (Windows)

Copy a module's folder into `<PetrolEngine exe dir>/modules/` (or pass
`--module-dir <folder>`), then run `PetrolEngine --mode payday2` (or
`--list-modes` / `--list-mounts`). The module must be built with the same
compiler and configuration as the engine so `PETROL_BUILD_ID` matches.

## Tests

```powershell
ctest --test-dir build --output-on-failure
```

The test suite links the local Diesel/Lua module libraries and the imported
PetrolEngine SDK targets.

## License

Licensed under the [MIT License](LICENSE). Third-party submodules and external SDKs
(such as Valve's Steamworks SDK) retain their own licenses.
