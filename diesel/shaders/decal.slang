// Decal shader — projected onto scene geometry.

import engine.material;
import engine.materials;
import engine.lighting;

type_param TMaterial : IMaterial;

extern TMaterial gMaterial;

cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
    float4x4 g_World;
    float3   g_LightDir;
    float    _pad0;
    float    g_Time;
    float3   _pad1;
};

struct VSInput {
    float3 position : ATTRIB0;
    float3 normal   : ATTRIB1;
    float2 uv0      : ATTRIB2;
};

struct VSOutput {
    float4 pos    : SV_Position;
    float3 normal : TEXCOORD0;
    float2 uv0    : TEXCOORD1;
};

[shader("vertex")]
VSOutput vertexMain(VSInput inp) {
    VSOutput o;
    o.pos = mul(float4(inp.position, 1.0), g_MVP);
    o.normal = normalize(mul(float4(inp.normal, 0.0), g_World).xyz);
    o.uv0 = inp.uv0;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOutput inp) : SV_Target {
    SurfaceData surface = gMaterial.evaluate(inp.uv0);
    float ndl = saturate(dot(normalize(inp.normal), -g_LightDir));
    float3 lit = surface.albedo * (ndl * 0.7 + 0.3);
    return float4(lit, surface.alpha);
}
