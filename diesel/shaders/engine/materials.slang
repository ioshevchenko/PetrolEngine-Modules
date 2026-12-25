// Concrete material implementations.
module materials;

import material;

public struct FlatMaterial : IMaterial {
    public SurfaceData evaluate(float2 uv) {
        return defaultSurface();
    }
};

public struct DiffuseMaterial : IMaterial {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 tex = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = tex.rgb;
        s.alpha = tex.a;
        return s;
    }
};

public struct DiffuseNormalMaterial : IMaterial {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;
    public Texture2D    normalTexture;
    public SamplerState normalSampler;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 tex = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = tex.rgb;
        s.alpha = tex.a;
        s.normal = normalTexture.Sample(normalSampler, uv).xyz * 2.0 - 1.0;
        return s;
    }
};

// Opacity without a normal map. mat_contour on the drill is exactly this combination
// (generic:ALPHA_MASKED:CONTOUR:DIFFUSE_TEXTURE:OPACITY_TEXTURE): with only the
// normal-mapped variant available, it fell through to DiffuseMaterial, its opacity texture
// was never sampled, and a mesh meant to be fully transparent drew as solid white.
public struct DiffuseOpacityMaterial : IMaterial {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;
    public Texture2D    opacityTexture;
    public SamplerState opacitySampler;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 tex = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = tex.rgb;
        s.alpha = tex.a;
        float2 op = opacityTexture.Sample(opacitySampler, uv).rg;
        s.alpha *= op.r;
        return s;
    }
};

public struct DiffuseNormalOpacityMaterial : IMaterial {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;
    public Texture2D    normalTexture;
    public SamplerState normalSampler;
    public Texture2D    opacityTexture;
    public SamplerState opacitySampler;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 tex = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = tex.rgb;
        s.alpha = tex.a;
        s.normal = normalTexture.Sample(normalSampler, uv).xyz * 2.0 - 1.0;
        float2 op = opacityTexture.Sample(opacitySampler, uv).rg;
        s.alpha *= op.r;
        return s;
    }
};

public struct PBRMaterial : IMaterial {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;
    public Texture2D    normalTexture;
    public SamplerState normalSampler;
    public Texture2D    gsmaTexture;
    public SamplerState gsmaSampler;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 diff = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = diff.rgb;
        s.alpha = diff.a;
        s.normal = normalTexture.Sample(normalSampler, uv).xyz * 2.0 - 1.0;
        float4 gsma = gsmaTexture.Sample(gsmaSampler, uv);
        s.glossiness = gsma.r;
        s.specular = gsma.g;
        s.metalness = gsma.b;
        s.alpha *= gsma.a;
        return s;
    }
};

public struct TintedDiffuseMaterial : IMaterial, ITintable {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;
    public float3       tintColor;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 tex = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = tex.rgb * tintColor * 2.0;
        s.alpha = tex.a;
        return s;
    }

    public float3 getTint() { return tintColor; }
};

public struct EmissiveMaterial : IMaterial, IEmissive {
    public Texture2D    diffuseTexture;
    public SamplerState diffuseSampler;
    public Texture2D    emissiveTexture;
    public SamplerState emissiveSampler;
    public float3       emissionTint;
    public float        emissionMultiplier;

    public SurfaceData evaluate(float2 uv) {
        SurfaceData s = defaultSurface();
        float4 tex = diffuseTexture.Sample(diffuseSampler, uv);
        s.albedo = tex.rgb;
        s.alpha = tex.a;
        s.emission = getEmission(uv);
        return s;
    }

    public float3 getEmission(float2 uv) {
        float3 il = emissiveTexture.Sample(emissiveSampler, uv).rgb;
        return il * emissionTint * emissionMultiplier;
    }
};
