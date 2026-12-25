// Material interfaces for the render template system.
module material;

public struct SurfaceData {
    public float3 albedo;
    public float  alpha;
    public float3 normal;
    public float  glossiness;
    public float  specular;
    public float  metalness;
    public float3 emission;
};

public SurfaceData defaultSurface() {
    SurfaceData s;
    s.albedo = float3(0.8, 0.8, 0.8);
    s.alpha = 1.0;
    s.normal = float3(0, 0, 1);
    s.glossiness = 0.0;
    s.specular = 0.0;
    s.metalness = 0.0;
    s.emission = float3(0, 0, 0);
    return s;
}

public interface IMaterial {
    SurfaceData evaluate(float2 uv);
};

public interface IDualUVMaterial {
    SurfaceData evaluate(float2 uv0, float2 uv1);
};

public interface ITintable {
    float3 getTint();
};

public interface IOpacityController {
    float modifyAlpha(float baseAlpha, float3 worldPos, float3 cameraPos, float externalAlphaRef);
};

public interface IEmissive {
    float3 getEmission(float2 uv);
};
