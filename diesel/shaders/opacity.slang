// Opacity/transparent shader — always alpha-blended.

import engine.material;
import engine.materials;
import engine.lighting;

type_param TMaterial : IMaterial;
type_param TLighting : ILighting;

extern TMaterial gMaterial;
extern TLighting gLighting;

cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
    float4x4 g_World;
    float4x4 g_WorldIT;
    float3   g_CameraPos;
    float    _pad0;
    float3   g_LightDir;
    float    _pad1;
};

struct VSInput {
    float3 position : ATTRIB0;
    float3 normal   : ATTRIB1;
    float2 uv0      : ATTRIB2;
};

struct VSOutput {
    float4 pos       : SV_Position;
    float3 worldNorm : TEXCOORD0;
    float3 worldPos  : TEXCOORD1;
    float2 uv0       : TEXCOORD2;
};

[shader("vertex")]
VSOutput vertexMain(VSInput inp) {
    VSOutput o;
    o.pos = mul(float4(inp.position, 1.0), g_MVP);
    o.worldPos = mul(float4(inp.position, 1.0), g_World).xyz;
    o.worldNorm = normalize(mul(float4(inp.normal, 0.0), g_WorldIT).xyz);
    o.uv0 = inp.uv0;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOutput inp) : SV_Target {
    SurfaceData surface = gMaterial.evaluate(inp.uv0);

    LightContext ctx;
    ctx.lightDir = g_LightDir;
    ctx.cameraPos = g_CameraPos;
    ctx.worldPos = inp.worldPos;
    ctx.worldNormal = normalize(inp.worldNorm);

    float3 color = gLighting.shade(surface, ctx);
    return float4(color, surface.alpha);
}
