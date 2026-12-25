// Effect/particle shader.

import engine.material;
import engine.materials;

type_param TMaterial : IMaterial;

extern TMaterial gMaterial;

// Unified per-frame constants — must match render::MaterialConstants (C++) and the
// PerFrame layout in the other category shaders so a single constant buffer fits all.
cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
    float4x4 g_World;
    float4x4 g_WorldIT;
    float4   g_CameraPos;   // .xyz
    float4   g_LightDir;    // .xyz
    float4   g_Params;      // .x = time, .y = intensity
};

struct VSInput {
    float3 position : ATTRIB0;
    float3 normal   : ATTRIB1;
    float2 uv0      : ATTRIB2;
};

struct VSOutput {
    float4 pos      : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float2 uv0      : TEXCOORD2;
};

[shader("vertex")]
VSOutput vertexMain(VSInput inp) {
    VSOutput o;
    o.pos = mul(float4(inp.position, 1.0), g_MVP);
    o.worldPos = mul(float4(inp.position, 1.0), g_World).xyz;
    o.normal = normalize(mul(float4(inp.normal, 0.0), g_World).xyz);
    o.uv0 = inp.uv0;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOutput inp) : SV_Target {
    SurfaceData surface = gMaterial.evaluate(inp.uv0);
    float intensity = g_Params.y;
    return float4(surface.albedo * intensity, surface.alpha);
}
