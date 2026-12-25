// Opacity modifiers — distance fade, alpha masking, etc.
module opacity_modifiers;

import material;

public struct NoOpacity : IOpacityController {
    public float modifyAlpha(float baseAlpha, float3 worldPos, float3 cameraPos, float externalAlphaRef) {
        return baseAlpha;
    }
};

public struct AlphaMask : IOpacityController {
    public float alphaRef;

    public float modifyAlpha(float baseAlpha, float3 worldPos, float3 cameraPos, float externalAlphaRef) {
        return (baseAlpha >= externalAlphaRef) ? baseAlpha : -1.0; // negative = discard
    }
};

// Specializations are selected by name only; the material instance's authored alpha_ref is
// supplied through the shared per-draw constants rather than an unbound struct field.
public struct AlphaMaskDefault : IOpacityController {
    public float modifyAlpha(float baseAlpha, float3 worldPos, float3 cameraPos, float externalAlphaRef) {
        return (baseAlpha >= externalAlphaRef) ? baseAlpha : -1.0; // negative = discard
    }
};

public struct DistanceFade : IOpacityController {
    public float fadeStart;
    public float fadeEnd;

    public float modifyAlpha(float baseAlpha, float3 worldPos, float3 cameraPos, float externalAlphaRef) {
        float dist = length(worldPos - cameraPos);
        float fade = saturate((fadeEnd - dist) / max(fadeEnd - fadeStart, 0.001));
        return baseAlpha * fade;
    }
};

public struct AlphaMaskDistanceFade : IOpacityController {
    public float alphaRef;
    public float fadeStart;
    public float fadeEnd;

    public float modifyAlpha(float baseAlpha, float3 worldPos, float3 cameraPos, float externalAlphaRef) {
        float dist = length(worldPos - cameraPos);
        float fade = saturate((fadeEnd - dist) / max(fadeEnd - fadeStart, 0.001));
        float a = baseAlpha * fade;
        return (a >= externalAlphaRef) ? a : -1.0;
    }
};
