// Landscape/terrain shader — multi-layer blending.

import engine.material;
import engine.lighting;

type_param TLighting : ILighting;

extern TLighting gLighting;

cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
    float4x4 g_World;
    float4x4 g_WorldIT;
    float3   g_CameraPos;
    float    _pad0;
    float3   g_LightDir;
    float    _pad1;
    float2   detail_fadeout;
    float2   _pad2;
    float3   mask_weight;
    float    _pad3;
};

Texture2D    g_BlendMask      : register(t0);
SamplerState g_BlendSampler   : register(s0);
Texture2D    g_Mat0Diffuse    : register(t1);
SamplerState g_Mat0Sampler    : register(s1);
Texture2D    g_Mat1Diffuse    : register(t2);
SamplerState g_Mat1Sampler    : register(s2);
Texture2D    g_Mat2Diffuse    : register(t3);
SamplerState g_Mat2Sampler    : register(s3);
Texture2D    g_Mat3Diffuse    : register(t4);
SamplerState g_Mat3Sampler    : register(s4);

struct VSInput {
    float3 position : ATTRIB0;
    float3 normal   : ATTRIB1;
    float2 uv0      : ATTRIB2;
    float2 uv1      : ATTRIB3;
};

struct VSOutput {
    float4 pos       : SV_Position;
    float3 worldNorm : TEXCOORD0;
    float3 worldPos  : TEXCOORD1;
    float2 uv0       : TEXCOORD2;
    float2 uv1       : TEXCOORD3;
};

[shader("vertex")]
VSOutput vertexMain(VSInput inp) {
    VSOutput o;
    o.pos = mul(float4(inp.position, 1.0), g_MVP);
    o.worldPos = mul(float4(inp.position, 1.0), g_World).xyz;
    o.worldNorm = normalize(mul(float4(inp.normal, 0.0), g_WorldIT).xyz);
    o.uv0 = inp.uv0;
    o.uv1 = inp.uv1;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOutput inp) : SV_Target {
    float4 mask = g_BlendMask.Sample(g_BlendSampler, inp.uv0);
    float3 albedo = float3(0, 0, 0);
    albedo += g_Mat0Diffuse.Sample(g_Mat0Sampler, inp.uv1).rgb * mask.r;
    albedo += g_Mat1Diffuse.Sample(g_Mat1Sampler, inp.uv1).rgb * mask.g;
    albedo += g_Mat2Diffuse.Sample(g_Mat2Sampler, inp.uv1).rgb * mask.b;
    albedo += g_Mat3Diffuse.Sample(g_Mat3Sampler, inp.uv1).rgb * mask.a;

    SurfaceData surface = defaultSurface();
    surface.albedo = albedo;

    LightContext ctx;
    ctx.lightDir = g_LightDir;
    ctx.cameraPos = g_CameraPos;
    ctx.worldPos = inp.worldPos;
    ctx.worldNormal = normalize(inp.worldNorm);

    float3 color = gLighting.shade(surface, ctx);
    return float4(color, 1.0);
}
