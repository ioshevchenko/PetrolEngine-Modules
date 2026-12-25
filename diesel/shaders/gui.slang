// GUI shader — simple 2D, optional texture + vertex color.

import engine.material;
import engine.materials;

type_param TMaterial : IMaterial;

extern TMaterial gMaterial;

cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
};

struct VSInput {
    float3 position : ATTRIB0;
    float2 uv0      : ATTRIB1;
    float4 color     : ATTRIB2;
};

struct VSOutput {
    float4 pos    : SV_Position;
    float2 uv0    : TEXCOORD0;
    float4 vcolor : TEXCOORD1;
};

[shader("vertex")]
VSOutput vertexMain(VSInput inp) {
    VSOutput o;
    o.pos = mul(float4(inp.position, 1.0), g_MVP);
    o.uv0 = inp.uv0;
    o.vcolor = inp.color;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOutput inp) : SV_Target {
    SurfaceData surface = gMaterial.evaluate(inp.uv0);
    return float4(surface.albedo, surface.alpha) * inp.vcolor;
}
