// Customizable material shader (weapon skins, patterns, wear & tear).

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
    float3   pattern_tweak;
    float    _pad2;
    float3   pattern_pos;
    float    wear_tear_value;
};

Texture2D    g_PatternGradient : register(t3);
SamplerState g_PatternSampler  : register(s3);
Texture2D    g_WearTearMask    : register(t4);
SamplerState g_WearTearSampler : register(s4);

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

    // Pattern overlay
    float2 patUV = inp.uv0 * pattern_tweak.x + pattern_pos.xy;
    float patVal = g_PatternGradient.Sample(g_PatternSampler, patUV).r;
    surface.albedo = lerp(surface.albedo, surface.albedo * patVal, 0.5);

    // Wear & tear
    float wear = g_WearTearMask.Sample(g_WearTearSampler, inp.uv0).r;
    if (wear < wear_tear_value) {
        surface.albedo *= 0.6;
    }

    LightContext ctx;
    ctx.lightDir = g_LightDir;
    ctx.cameraPos = g_CameraPos;
    ctx.worldPos = inp.worldPos;
    ctx.worldNormal = normalize(inp.worldNorm);

    float3 color = gLighting.shade(surface, ctx);
    return float4(color, 1.0);
}
