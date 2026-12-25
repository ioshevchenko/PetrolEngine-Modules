# Petrol Source Module (`modules/source/`)

External **C# Source game mount + viewer mode** packaged as a single content/managed
dynamic module (`source.module.json`, no native C++ DLL). It supports Half-Life 2,
Counter-Strike: Source, Portal and Team Fortress 2 on top of the `Petrol.Api`
managed mount SDK from `petrolengine-public`.

## Package layout

After building, everything is staged into one self-contained directory:

```text
source/modules/source/          (or <PETROL_MODULES_OUTPUT_DIR>/modules/source/)
  source.module.json
  mounts/
    Petrol.SourceMount.dll
  modes/
    source_viewer.json
    Petrol.SourceViewer.dll
```

`Petrol.SourceMount.dll` exists **only once** in `mounts/`; the viewer mode in
`modes/` resolves it from `../mounts/` through the mode assembly resolver.

## Layout

- `Petrol.SourceMount/` — `net8.0` class library exposing:
  - `SourceGameMount`, `HalfLife2Mount` (`hl2`, app 220),
    `CounterStrikeSourceMount` (`cstrike`, app 240), `PortalMount`
    (`portal`, app 400), `TeamFortress2Mount` (`tf2`, app 440).
  - `VpkArchive` (VPK v1/v2), `SourceFileSystem` (loose files > embedded BSP
    pakfile ZIP > `*_dir.vpk`), `VtfDecoder` (VTF 7.1–7.5, RGBA8888/ABGR8888/
    RGB888/BGR888/BGRA8888/BGRX8888/DXT1/DXT1_ONEBITALPHA/DXT3/DXT5),
    `VmtParser` (Valve KeyValues, comments, quotes, includes, `Patch`
    replace/insert), `BspSceneLoader` (VBSP v19/v20/v21: entities, texdata,
    vertices, texinfo, faces, edges, surfedges, string table, pakfile).
- `Petrol.SourceViewer/` — C# `GameMode` that mounts an installed Source mount
  and loads a BSP map via `Scene.Spawn("maps/<map>")` with a free-fly camera
  starting at `info_player_start`.
- `Petrol.SourceMount.Tests/` — MSTest tests over synthetic in-memory
  VPK/VTF/VMT/BSP fixtures (no game installation required).
- `source.module.json` — managed/content module manifest (no `entry`; optional
  dependency on `steam` for game discovery).
- `modes/source_viewer.json` — viewer mode manifest.

## Build

Projects reference `Petrol.Api.dll` via the `PetrolApiPath` MSBuild property. By
default it points at
`..\..\..\petrolengine-public\build\out\release\Petrol.Api.dll`; override it if
your engine output lives elsewhere:

```powershell
cd source
dotnet build Petrol.SourceMount\Petrol.SourceMount.csproj -c Release
dotnet build Petrol.SourceViewer\Petrol.SourceViewer.csproj -c Release
dotnet test  Petrol.SourceMount.Tests\Petrol.SourceMount.Tests.csproj -c Release
# or pass -p:PetrolApiPath=C:\path\to\Petrol.Api.dll on any command
```

Building `Petrol.SourceViewer` stages the package into `source/modules/source/`.
If restore has no network access and your SDK ships offline packages, use
`dotnet restore ... --source "<VS offline NuGetPackages dir>"` first and then
`dotnet test ... --no-restore`.

Convenience solution-level build/test:

```powershell
cd source
dotnet build Petrol.SourceMount\Petrol.SourceMount.csproj -c Release
dotnet build Petrol.SourceViewer\Petrol.SourceViewer.csproj -c Release
dotnet test Petrol.SourceMount.Tests\Petrol.SourceMount.Tests.csproj -c Release
```

Optional CMake integration in `petrolengine-modules` (off by default, uses
`source/CMakeLists.txt`):

```powershell
cmake -S . -B build -DPETROL_MODULES_BUILD_SOURCE=ON `
  -DPETROL_SOURCE_API_DLL=<path>/Petrol.Api.dll
cmake --build build --target PetrolSourceMountBuild
cmake --build build --target PetrolSourceMountTests
```

`PetrolSourceStage` copies the package to
`${PETROL_MODULES_OUTPUT_DIR}/modules/source/`.

## Install into PetrolEngine

**One step**: copy the whole `modules/source/` folder into
`<PetrolEngine exe dir>/modules/`:

```powershell
Copy-Item -Recurse -Force source\modules\source "<PetrolEngine exe dir>\modules\"
```

Alternatively pass the package directory directly without copying:

```powershell
PetrolEngine_win32_release.exe --module-dir "C:\path\to\petrolengine-modules\source\modules\source" --list-modules
```

`source.module.json` has no `entry`, so the engine treats it as a managed/content
module: its directory is initialized (with `optionalDepends: ["steam"]` for game
discovery), `modules/source/mounts/` is scanned for C# game mounts, and
`modules/source/modes/*.json` is discovered automatically.

Verify discovery:

```powershell
PetrolEngine_win32_release.exe --list-modules
PetrolEngine_win32_release.exe --list-modes
PetrolEngine_win32_release.exe --list-mounts
```

`--list-modules` shows `source`, `--list-modes` shows `source_viewer`, and
`--list-mounts` lists Source game mounts found in `modules/source/mounts/`
(when a Source game is installed; Steam discovery comes from the optional
`steam` module, or use `mounts.json` with an explicit `path`).

## Run the viewer

```powershell
PetrolEngine_win32_release.exe --mode source_viewer
PetrolEngine_win32_release.exe --mode source_viewer --map d1_trainstation_01
PetrolEngine_win32_release.exe --mode source_viewer --map cs_office
PetrolEngine_win32_release.exe --mode source_viewer --game-dir "<...>/hl2" --map d1_trainstation_01
```

`--map` accepts a map name with or without `maps/` and `.bsp`; when omitted the
first non-background BSP found under `maps/` is used. When `--map` is given,
the viewer picks whichever installed Source game contains that map. `--game`
selects a specific mount id (`hl2`, `cstrike`, `portal`, `tf2`). If Steam
discovery is not available, pass `--game-dir <content folder or app root>` or
set `PETROL_SOURCE_DIR` (or `PETROL_SOURCE_HL2_DIR` /
`PETROL_SOURCE_CSTRIKE_DIR` / ...).

Free-fly controls: mouse look, `W/A/S/D` move, `Space`/`Left Ctrl` up/down,
`Left Shift` boost, `Esc`/window close to quit.

## Conventions and limits

- Source positions are Z-up inches; the loader scales them to PetrolEngine
  centimetres (`2.54`). Source face winding (clockwise viewed from the front)
  already matches PetrolEngine's authored-mesh convention, so winding is kept
  and the shading normal is the visible face (~ `-cross(b-a, c-a)`).
- UVs follow `textureVecs`: `u = (dot(pos, s.xyz) + s.w) / texdata.width`,
  `v = (dot(pos, t.xyz) + t.w) / texdata.height`.
- Resource paths are normalized lowercase: VTF `materials/foo/bar.vtf` is
  registered as `materials/foo/bar` (`Texture`), VMT
  `materials/foo/bar.vmt` as `materials/foo/bar` (`Material`), BSP
  `maps/foo.bsp` as `maps/foo` (`Scene`). `$basetexture "foo/bar"` maps to the
  same `materials/foo/bar` path.
- BSP `tools/*` materials listed in the task (nodraw, skybox, clip, trigger,
  invisible, playerclip, hint, skip) are discarded. Displacements are rendered
  as their flat base faces in this first slice.
- Loose files override VPK entries; an embedded `LUMP_PAKFILE` ZIP is searched
  before VPKs and after loose files. Map-local VMT patches from the pakfile are
  parsed inline so their base textures resolve from the game VPKs. `Unmount()`
  disposes open VPK streams and embedded pak archives.
