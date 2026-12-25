// Lighting models.
module lighting;

import material;

public struct LightContext {
    public float3 lightDir;
    public float3 cameraPos;
    public float3 worldPos;
    public float3 worldNormal;
};

public interface ILighting {
    float3 shade(SurfaceData surface, LightContext ctx);
};

public struct SimpleLighting : ILighting {
    public float3 shade(SurfaceData surface, LightContext ctx) {
        float ndl = saturate(dot(ctx.worldNormal, -ctx.lightDir));
        float3 lit = surface.albedo * (ndl * 0.7 + 0.3);
        return lit + surface.emission;
    }
};

public struct SpecularLighting : ILighting {
    public float3 shade(SurfaceData surface, LightContext ctx) {
        float ndl = saturate(dot(ctx.worldNormal, -ctx.lightDir));
        float3 diffuse = surface.albedo * (ndl * 0.7 + 0.3);

        float3 V = normalize(ctx.cameraPos - ctx.worldPos);
        float3 H = normalize(V + (-ctx.lightDir));
        float ndh = saturate(dot(ctx.worldNormal, H));
        float specPow = max(surface.glossiness * 256.0, 1.0);
        float spec = pow(ndh, specPow) * surface.specular;

        return diffuse + float3(spec, spec, spec) + surface.emission;
    }
};
