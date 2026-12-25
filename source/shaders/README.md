# Source module shaders (Stage 1/3 contract)

This directory is staged to `modules/source/shaders/` next to `source.module.json`.
The engine discovers it through `ModuleHost::initializedModuleDirectories()` and loads
`shaders.json` when the owner provides it. Until `shaders.json` exists, materials that
request `source/*` fall back to the core `engine/standard` shader with a one-time warning.

## Shader ids expected by `VmtParser`

| VMT shader        | `shaders.json` name |
|-------------------|---------------------|
| `LightmappedGeneric` | `source/lightmapped` |
| `VertexLitGeneric`   | `source/vertexlit` |
| `UnlitGeneric`       | `source/unlit` |
| unknown              | `source/lightmapped` (fallback) |

`VmtParser` emits:

- flags: `ALPHA_TEST`, `TRANSLUCENT`, `NO_CULL`;
- texture slots: `diffuse_texture`, `bump_normal_texture`, `detail_texture`,
  `self_illumination_texture`;
- BSP world materials additionally bind `lightmap_texture` to the dynamic
  `maps/<map>_lightmap` atlas when the map has lighting data;
- `PerMaterial` parameters via `MaterialBuilder.SetParameter`: `alphaRef` (float),
  `detailScale` (float), and `detailBlendMode` when `$detailblendmode` is numeric.
  `intensity` and `alphaRef` from the legacy material fields are also used as fallback
  values when the shader declares same-named fields.

## Minimal `shaders.json` shape

```json
{
  "version": 1,
  "module": "source",
  "shaders": [
    {
      "name": "source/lightmapped",
      "module": "lightmapped.slang",
      "vertexEntry": "vertexMain",
      "fragmentEntry": "fragmentMain",
      "vertexLayout": "mesh_ext",
      "renderStates": "opaque",
      "variants": [
        { "when": ["TRANSLUCENT"], "renderStates": "transparent" },
        { "when": ["NO_CULL"], "renderStates": { "cull_mode": "none" } },
        { "when": ["ALPHA_TEST"], "defines": ["ALPHA_TEST"] }
      ],
      "textures": [
        { "slot": "diffuse_texture", "resource": "g_DiffuseTexture", "sampler": "aniso_wrap", "fallback": "white" },
        { "slot": "bump_normal_texture", "resource": "g_NormalTexture", "sampler": "aniso_wrap", "fallback": "flatNormal" },
        { "slot": "detail_texture", "resource": "g_DetailTexture", "sampler": "aniso_wrap", "fallback": "white" },
        { "slot": "self_illumination_texture", "resource": "g_SelfIllumTexture", "sampler": "aniso_wrap", "fallback": "black" },
        { "slot": "lightmap_texture", "resource": "g_LightmapTexture", "sampler": "linear_clamp", "fallback": "white" }
      ],
      "materialParams": {
        "cbuffer": "PerMaterial",
        "register": "b2",
        "fields": [
          { "name": "alphaRef", "type": "float", "offset": 0, "default": 0.5 },
          { "name": "detailScale", "type": "float", "offset": 4, "default": 1.0 },
          { "name": "detailBlendMode", "type": "float", "offset": 8, "default": 0.0 }
        ]
      }
    }
  ]
}
```

### Naming contract

- `.slang` module names are relative to `modules/source/shaders/`.
- Texture resources are matched by exact `TextureSlotDesc::resource` name.
- The per-slot sampler variable is matched by convention from the texture resource:
  `g_DiffuseTexture` -> `g_DiffuseSampler` (also accepted: `<resource>_sampler`,
  `<resource>Sampler`). The `sampler` JSON field is a `pipelines.xml` sampler preset
  name (`aniso_wrap`, `linear_wrap`, `linear_clamp`, `point_clamp`).
- `materialParams` declares a `PerMaterial` cbuffer (`register(b2)` by default). On PSO
  creation the engine validates through shader reflection that the cbuffer exists and
  that every declared field name/offset fits; a mismatch fails PSO creation with a
  diagnostic instead of silently shifting parameters.
- `"vertexLayout": "mesh"` keeps the legacy 52-byte VB0 layout:
  `ATTRIB0` position (3f), `ATTRIB1` normal (3f), `ATTRIB2` uv0 (2f),
  `ATTRIB3` blend indices (4 x u8), `ATTRIB4` blend weights (4f).
- `"vertexLayout": "mesh_ext"` adds a second 48-byte vertex buffer (VB1) while preserving
  `ATTRIB0..4` in BufferSlot 0 exactly as `"mesh"`:
  - BufferSlot 1: `ATTRIB5` uv1 (2f), `ATTRIB6` color0 (4f), `ATTRIB7` tangent (3f),
    `ATTRIB8` binormal (3f).
  - Meshes without extension data are drawn with neutral VB1 defaults:
    uv1 `(0, 0)`, color0 `(1, 1, 1, 1)`, tangent `(1, 0, 0)`, binormal `(0, 1, 0)`.
  - Source BSP faces with lighting receive UV1 into the shelf-packed RGBA8 atlas at
    `maps/<map>_lightmap`; `lightmap_texture` points at that dynamic texture. Faces or maps
    without lighting use UV1 `(0, 0)` and leave `lightmap_texture` unbound.

## `PerFrame` contract

New shaders import `engine.frame` (`import engine.frame;`). It provides:

```slang
cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
    float4x4 g_World;
    float4x4 g_WorldIT;
    float4   g_CameraPos; // xyz world-space camera position
    float4   g_LightDir;  // xyz primary light direction
    float4   g_Time;      // x scene time in seconds
    float4   g_Params;    // x material intensity, y alpha reference
};
```

The engine writes real `g_CameraPos` and scene `g_Time` for Stage-1 shaders. Legacy
Diesel category shaders keep their old `PerFrame`/`MaterialConstants` layout unchanged.
