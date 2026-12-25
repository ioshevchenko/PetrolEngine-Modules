using System.Globalization;
using System.Text;

namespace Petrol.SourceMount;

public sealed class VmtMaterial
{
    public string ShaderName { get; set; } = "LightmappedGeneric";
    public bool IsPatch { get; set; }
    public Dictionary<string, string> Properties { get; } = new(StringComparer.OrdinalIgnoreCase);

    public string? Get(string key) => Properties.TryGetValue(key, out var value) ? value : null;
}

public static class VmtParser
{
    public static VmtMaterial Parse(string text, Func<string, string?>? includeResolver = null)
    {
        var root = ValveKeyValuesParser.Parse(text);
        return Resolve(root, includeResolver, depth: 0);
    }

    private static VmtMaterial Resolve(ValveKeyValues root, Func<string, string?>? includeResolver, int depth)
    {
        if (depth > 16)
            throw new InvalidDataException("VMT Patch include nesting is too deep.");

        if (!root.Name.Equals("Patch", StringComparison.OrdinalIgnoreCase))
        {
            var material = new VmtMaterial { ShaderName = root.Name };
            foreach (var pair in root.Values)
                material.Properties[pair.Key] = pair.Value;
            return material;
        }

        VmtMaterial? baseMaterial = null;
        var include = root.Get("include");
        if (!string.IsNullOrWhiteSpace(include) && includeResolver is not null)
        {
            var includedText = includeResolver(include);
            if (includedText is not null)
            {
                var includedRoot = ValveKeyValuesParser.Parse(includedText);
                baseMaterial = Resolve(includedRoot, includeResolver, depth + 1);
            }
        }

        baseMaterial ??= new VmtMaterial();
        baseMaterial.IsPatch = true;

        foreach (var pair in root.Values)
        {
            if (pair.Key.Equals("include", StringComparison.OrdinalIgnoreCase)) continue;
            baseMaterial.Properties[pair.Key] = pair.Value;
        }

        foreach (var block in root.Blocks)
        {
            if (!block.Name.Equals("replace", StringComparison.OrdinalIgnoreCase) &&
                !block.Name.Equals("insert", StringComparison.OrdinalIgnoreCase))
                continue;
            foreach (var pair in block.Values)
                baseMaterial.Properties[pair.Key] = pair.Value;
        }

        return baseMaterial;
    }

    public static string NormalizeMaterialResourcePath(string path, bool stripExtension = true)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(path);
        var normalized = path.Replace('\\', '/').Trim().TrimStart('/').ToLowerInvariant();
        if (stripExtension && normalized.EndsWith(".vmt", StringComparison.Ordinal))
            normalized = normalized[..^4];
        if (!normalized.StartsWith("materials/", StringComparison.Ordinal))
            normalized = "materials/" + normalized;
        return normalized;
    }

    // Maps a $basetexture-style VMT value (relative to materials/, no extension) to the
    // registered VTF resource path ("materials/...").
    public static string? NormalizeTextureResourcePath(string? value)
    {
        if (string.IsNullOrWhiteSpace(value)) return null;
        var normalized = value.Trim().Replace('\\', '/').TrimStart('/');
        if (normalized.StartsWith("materials/", StringComparison.OrdinalIgnoreCase))
            normalized = normalized["materials/".Length..];
        if (normalized.EndsWith(".vtf", StringComparison.OrdinalIgnoreCase))
            normalized = normalized[..^4];
        else if (normalized.EndsWith(".vmt", StringComparison.OrdinalIgnoreCase))
            normalized = normalized[..^4];
        normalized = normalized.Trim('/').ToLowerInvariant();
        if (normalized.Length == 0) return null;
        // Runtime-generated / special texture references are not VTF assets.
        if (normalized.StartsWith('#') || normalized.StartsWith("_rt_", StringComparison.Ordinal))
            return null;
        return "materials/" + normalized;
    }

    public static bool IsTruthy(string? value)
    {
        if (string.IsNullOrWhiteSpace(value)) return false;
        var trimmed = value.Trim();
        if (trimmed.Equals("true", StringComparison.OrdinalIgnoreCase) ||
            trimmed.Equals("yes", StringComparison.OrdinalIgnoreCase))
            return true;
        if (trimmed.Equals("false", StringComparison.OrdinalIgnoreCase) ||
            trimmed.Equals("no", StringComparison.OrdinalIgnoreCase))
            return false;
        if (float.TryParse(trimmed, NumberStyles.Float, CultureInfo.InvariantCulture, out var number))
            return number != 0f;
        return true;
    }

    public static MaterialBuilder ParseMaterial(string text, string? materialName = null,
        Func<string, string?>? includeResolver = null)
    {
        var material = Parse(text, includeResolver);
        return ToMaterialBuilder(material, materialName);
    }

    public static MaterialBuilder LoadMaterial(SourceFileSystem fileSystem, string vmtPath,
        string? materialName = null)
    {
        ArgumentNullException.ThrowIfNull(fileSystem);
        var resourcePath = NormalizeMaterialResourcePath(vmtPath);
        var diskPath = resourcePath + ".vmt";
        var bytes = fileSystem.ReadAllBytes(diskPath)
            ?? throw new FileNotFoundException($"VMT '{diskPath}' was not found.");
        var text = Encoding.UTF8.GetString(bytes);
        // Strip UTF-8 BOM if present.
        if (text.Length > 0 && text[0] == '\uFEFF') text = text[1..];

        var visited = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { diskPath };
        string? ResolveInclude(string include)
        {
            var includePath = NormalizeMaterialResourcePath(include) + ".vmt";
            if (!visited.Add(includePath)) return null;
            var includeBytes = fileSystem.ReadAllBytes(includePath);
            if (includeBytes is null) return null;
            var includeText = Encoding.UTF8.GetString(includeBytes);
            if (includeText.Length > 0 && includeText[0] == '\uFEFF') includeText = includeText[1..];
            return includeText;
        }

        return ParseMaterial(text, materialName ?? resourcePath, ResolveInclude);
    }

    public static MaterialBuilder ToMaterialBuilder(VmtMaterial material, string? materialName = null)
    {
        ArgumentNullException.ThrowIfNull(material);
        var builder = new MaterialBuilder(materialName ?? material.ShaderName);

        var shader = material.ShaderName.ToLowerInvariant() switch
        {
            "vertexlitgeneric" => "source/vertexlit",
            "unlitgeneric" => "source/unlit",
            _ => "source/lightmapped",
        };
        builder.SetShader(shader);

        var baseTexture = NormalizeTextureResourcePath(material.Get("$basetexture"));
        var bumpMap = NormalizeTextureResourcePath(material.Get("$bumpmap"));
        var detail = NormalizeTextureResourcePath(material.Get("$detail"));
        var translucent = IsTruthy(material.Get("$translucent"));
        var alphaTest = IsTruthy(material.Get("$alphatest"));
        var noCull = IsTruthy(material.Get("$nocull"));
        var selfIllum = IsTruthy(material.Get("$selfillum"));
        var selfIllumTexture = NormalizeTextureResourcePath(
            material.Get("$selfillumtexture") ?? material.Get("$selfillum_mask"));

        if (alphaTest) builder.SetFlag("ALPHA_TEST");
        if (translucent) builder.SetFlag("TRANSLUCENT");
        if (noCull) builder.SetFlag("NO_CULL");

        if (baseTexture is not null)
            builder.SetTexture("diffuse_texture", baseTexture);
        if (bumpMap is not null)
            builder.SetTexture("bump_normal_texture", bumpMap);
        if (detail is not null)
            builder.SetTexture("detail_texture", detail);
        if (selfIllum && (selfIllumTexture ?? baseTexture) is { } emissiveTexture)
            builder.SetTexture("self_illumination_texture", emissiveTexture);

        var alphaRef = 0.5f;
        var alphaRefValue = material.Get("$alphatestreference");
        if (!string.IsNullOrWhiteSpace(alphaRefValue) &&
            float.TryParse(alphaRefValue, NumberStyles.Float, CultureInfo.InvariantCulture, out var parsedAlpha))
            alphaRef = parsedAlpha;
        builder.SetAlphaRef(alphaRef);
        builder.SetParameter("alphaRef", alphaRef);

        var detailScale = 1.0f;
        var detailScaleValue = material.Get("$detailscale");
        if (!string.IsNullOrWhiteSpace(detailScaleValue) &&
            float.TryParse(detailScaleValue, NumberStyles.Float, CultureInfo.InvariantCulture,
                out var parsedDetailScale) && float.IsFinite(parsedDetailScale))
            detailScale = parsedDetailScale;
        builder.SetParameter("detailScale", detailScale);

        var detailBlendModeValue = material.Get("$detailblendmode");
        if (!string.IsNullOrWhiteSpace(detailBlendModeValue) &&
            float.TryParse(detailBlendModeValue, NumberStyles.Float, CultureInfo.InvariantCulture,
                out var detailBlendMode) && float.IsFinite(detailBlendMode))
            builder.SetParameter("detailBlendMode", detailBlendMode);

        builder.SetIntensity(1.0f);
        builder.SetColorPass(true);
        return builder;
    }
}
