// Generic shader — parametric over material, lighting, vertex transform, opacity.
// Slang specializes this at compile time for each render template combination.

import engine.material;
import engine.materials;
import engine.vertex;
import engine.lighting;
import engine.opacity_modifiers;

// Type parameters — ShaderManager sets these via Slang's specialization API
type_param TMaterial    : IMaterial;
type_param TLighting    : ILighting;
type_param TTransform   : IVertexTransform;
type_param TOpacity     : IOpacityController;

// Bound resources
extern TMaterial   gMaterial;
extern TLighting   gLighting;
extern TTransform  gTransform;
extern TOpacity    gOpacity;

// Unified per-frame constants — must match render::MaterialConstants (C++) and the
// PerFrame layout in the other category shaders so a single constant buffer fits all.
cbuffer PerFrame : register(b0) {
    float4x4 g_MVP;
    float4x4 g_World;
    float4x4 g_WorldIT;
    float4   g_CameraPos;   // .xyz
    float4   g_LightDir;    // .xyz
    float4   g_Params;      // .x = time, .y = intensity, .z = alpha_ref
};

// Skinning constants — register(b1), must match engine::SkinningConstants in C++
cbuffer SkinningCB : register(b1) {
    float4x4 g_BonePalette[128];
    int g_SkinningEnabled;
    int _pad0, _pad1, _pad2;
};

struct VSInput {
    float3 position : ATTRIB0;
    float3 normal   : ATTRIB1;
    float2 uv0      : ATTRIB2;
    uint4 boneIndices : ATTRIB3;
    float4 boneWeights : ATTRIB4;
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

    float3 pos = inp.position;
    float3 norm = inp.normal;

    if (g_SkinningEnabled) {
        float3 skinnedPos = float3(0, 0, 0);
        float3 skinnedNorm = float3(0, 0, 0);
        uint4 bi = inp.boneIndices;
        float4 bw = inp.boneWeights;
        skinnedPos += bw.x * mul(float4(pos, 1.0), g_BonePalette[bi.x]).xyz;
        skinnedPos += bw.y * mul(float4(pos, 1.0), g_BonePalette[bi.y]).xyz;
        skinnedPos += bw.z * mul(float4(pos, 1.0), g_BonePalette[bi.z]).xyz;
        skinnedPos += bw.w * mul(float4(pos, 1.0), g_BonePalette[bi.w]).xyz;
        skinnedNorm += bw.x * mul(float4(norm, 0.0), g_BonePalette[bi.x]).xyz;
        skinnedNorm += bw.y * mul(float4(norm, 0.0), g_BonePalette[bi.y]).xyz;
        skinnedNorm += bw.z * mul(float4(norm, 0.0), g_BonePalette[bi.z]).xyz;
        skinnedNorm += bw.w * mul(float4(norm, 0.0), g_BonePalette[bi.w]).xyz;
        pos = skinnedPos;
        norm = skinnedNorm;
    }

    FrameData frame;
    frame.mvp = g_MVP;
    frame.world = g_World;
    frame.worldIT = g_WorldIT;
    frame.cameraPos = g_CameraPos.xyz;
    frame.lightDir = g_LightDir.xyz;
    frame.time = g_Params.x;

    o.pos = gTransform.transformPosition(pos, frame);
    o.worldPos = mul(float4(pos, 1.0), g_World).xyz;
    o.worldNorm = normalize(mul(float4(norm, 0.0), g_WorldIT).xyz);
    o.uv0 = inp.uv0;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOutput inp) : SV_Target {
    SurfaceData surface = gMaterial.evaluate(inp.uv0);

    LightContext ctx;
    ctx.lightDir = g_LightDir.xyz;
    ctx.cameraPos = g_CameraPos.xyz;
    ctx.worldPos = inp.worldPos;
    ctx.worldNormal = normalize(inp.worldNorm);

    // ALPHA_MASKED materials cut out rather than blend: the controller returns a negative
    // alpha for fragments below the reference and we drop them here. Without this the alpha
    // was computed and then thrown away by an opaque blend state, so a cutout mesh drew solid.
    float alpha = gOpacity.modifyAlpha(surface.alpha, inp.worldPos, g_CameraPos.xyz, g_Params.z);
    if (alpha < 0.0)
        discard;

    float3 color = gLighting.shade(surface, ctx);

    return float4(color, alpha);
}
