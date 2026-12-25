#include "test_main.hpp"

#ifdef PETROL_ENABLE_DIESEL

#include "core/Math/Hash64.hpp"
#include "diesel/formats/DieselShaderResolver.hpp"
#include "render/Shader/ShaderDesc.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace {
std::span<const uint8_t> asBytes(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

std::string buildTemplateXml() {
    static const char* const kTemplates[] = {
        "generic",
        "generic:DIFFUSE_TEXTURE",
        "generic:DIFFUSE_TEXTURE:NORMALMAP",
        "generic:ALPHA_MASKED:CONTOUR:DIFFUSE_TEXTURE:OPACITY_TEXTURE",
        "generic:DIFFUSE_TEXTURE:NORMALMAP:OPACITY_TEXTURE",
        "generic:DIFFUSE_TEXTURE:GSMA_TEXTURE:NORMALMAP",
        "generic:DIFFUSE_TEXTURE:SIMPLE_TINT",
        "generic:DIFFUSE_TEXTURE:SELF_ILLUMINATION",
        "generic:DIFFUSE_TEXTURE:VEGETATION_BENDING",
        "generic:DIFFUSE_TEXTURE:CAMERA_FACING_BILLBOARD",
        "generic:DIFFUSE_TEXTURE:TRANSPARENT",
        "effect:DIFFUSE0_TEXTURE",
        "effect:DIFFUSE0_TEXTURE:BLEND_ADD",
        "effect:DIFFUSE0_TEXTURE:BLEND_MUL",
        "effect:DIFFUSE0_TEXTURE:DOUBLE_SIDED",
        "decal:DIFFUSE_TEXTURE",
        "opacity:DIFFUSE_TEXTURE:NORMALMAP",
        "generic_customizable:DIFFUSE_TEXTURE:GLOSS_FROM_SPEC",
        "landscape:DIFFUSE_TEXTURE",
        "gui:DIFFUSE_TEXTURE",
        "Text",
        "VertexColorTextured",
        "VertexColorTexturedRadial",
        "mystery:UNKNOWN",
    };
    std::string xml = "<diesel_render_system><render_templates>";
    for (const char* name : kTemplates) {
        xml += "<template name=\"";
        xml += name;
        xml += "\"/>";
    }
    xml += "</render_templates></diesel_render_system>";
    return xml;
}

uint64_t nameHash(const std::string& name) {
    return core::math::Hash64::hashString(name, 0);
}

std::string specialization(const render::shader::MaterialShaderDesc& desc, const char* name) {
    for (const auto& spec : desc.specializations) {
        if (spec.typeParamName == name) return spec.concreteType;
    }
    return {};
}

render::shader::MaterialShaderDesc resolveOrFail(const diesel::DieselShaderResolver& resolver,
                                                 const std::string& name) {
    render::shader::ShaderDescQuery query;
    query.legacyTemplateHash = nameHash(name);
    render::shader::MaterialShaderDesc out;
    const bool ok = resolver.resolve(query, out);
    CHECK(ok);
    return out;
}
} // namespace

TEST_CASE(diesel_shader_resolver_maps_generic_material_flags_and_states) {
    diesel::DieselShaderResolver resolver;
    std::string error;
    const std::string xml = buildTemplateXml();
    CHECK(resolver.loadTemplateDatabase(asBytes(xml), &error));

    auto base = resolveOrFail(resolver, "generic");
    CHECK_EQ(base.rootId, std::string("diesel"));
    CHECK_EQ(base.module, std::string("generic"));
    CHECK(base.legacy);
    CHECK(base.legacyKeywordFallback);
    CHECK_EQ(specialization(base, "TMaterial"), std::string("FlatMaterial"));
    CHECK_EQ(specialization(base, "TLighting"), std::string("SimpleLighting"));
    CHECK_EQ(specialization(base, "TTransform"), std::string("StandardTransform"));
    CHECK_EQ(specialization(base, "TOpacity"), std::string("NoOpacity"));
    CHECK(base.hasInlineRenderStates);
    CHECK(base.inlineRenderStates.depthEnable);
    CHECK(base.inlineRenderStates.depthWrite);
    CHECK(!base.inlineRenderStates.blendEnable);
    CHECK_EQ(base.inlineRenderStates.cullMode, std::string("none"));

    auto diffuse = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE");
    CHECK_EQ(specialization(diffuse, "TMaterial"), std::string("DiffuseMaterial"));

    auto normal = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:NORMALMAP");
    CHECK_EQ(specialization(normal, "TMaterial"), std::string("DiffuseNormalMaterial"));

    auto opacity = resolveOrFail(
        resolver, "generic:ALPHA_MASKED:CONTOUR:DIFFUSE_TEXTURE:OPACITY_TEXTURE");
    CHECK_EQ(specialization(opacity, "TMaterial"), std::string("DiffuseOpacityMaterial"));
    CHECK_EQ(specialization(opacity, "TOpacity"), std::string("AlphaMaskDefault"));

    auto normalOpacity = resolveOrFail(
        resolver, "generic:DIFFUSE_TEXTURE:NORMALMAP:OPACITY_TEXTURE");
    CHECK_EQ(specialization(normalOpacity, "TMaterial"),
             std::string("DiffuseNormalOpacityMaterial"));
    CHECK_EQ(specialization(normalOpacity, "TOpacity"), std::string("NoOpacity"));

    auto pbr = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:GSMA_TEXTURE:NORMALMAP");
    CHECK_EQ(specialization(pbr, "TMaterial"), std::string("PBRMaterial"));
    CHECK_EQ(specialization(pbr, "TLighting"), std::string("SpecularLighting"));

    auto tint = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:SIMPLE_TINT");
    CHECK_EQ(specialization(tint, "TMaterial"), std::string("TintedDiffuseMaterial"));

    auto emissive = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:SELF_ILLUMINATION");
    CHECK_EQ(specialization(emissive, "TMaterial"), std::string("EmissiveMaterial"));

    auto vegetation = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:VEGETATION_BENDING");
    CHECK_EQ(specialization(vegetation, "TTransform"), std::string("VegetationTransform"));

    auto billboard = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:CAMERA_FACING_BILLBOARD");
    CHECK_EQ(specialization(billboard, "TTransform"), std::string("BillboardTransform"));

    auto transparent = resolveOrFail(resolver, "generic:DIFFUSE_TEXTURE:TRANSPARENT");
    CHECK(transparent.inlineRenderStates.blendEnable);
    CHECK(!transparent.inlineRenderStates.depthWrite);
    CHECK_EQ(transparent.inlineRenderStates.cullMode, std::string("back"));
}

TEST_CASE(diesel_shader_resolver_maps_categories_and_flat_builtin_templates) {
    diesel::DieselShaderResolver resolver;
    CHECK(resolver.loadTemplateDatabase(asBytes(buildTemplateXml())));

    auto effect = resolveOrFail(resolver, "effect:DIFFUSE0_TEXTURE");
    CHECK_EQ(effect.module, std::string("effect"));
    CHECK_EQ(specialization(effect, "TMaterial"), std::string("DiffuseMaterial"));
    CHECK(effect.inlineRenderStates.blendEnable);
    CHECK_EQ(effect.inlineRenderStates.cullMode, std::string("back"));

    auto add = resolveOrFail(resolver, "effect:DIFFUSE0_TEXTURE:BLEND_ADD");
    CHECK(add.inlineRenderStates.blendEnable);
    CHECK_EQ(add.inlineRenderStates.srcBlend, std::string("src_alpha"));
    CHECK_EQ(add.inlineRenderStates.dstBlend, std::string("one"));

    auto mul = resolveOrFail(resolver, "effect:DIFFUSE0_TEXTURE:BLEND_MUL");
    CHECK_EQ(mul.inlineRenderStates.dstBlend, std::string("one"));

    auto noCull = resolveOrFail(resolver, "effect:DIFFUSE0_TEXTURE:DOUBLE_SIDED");
    CHECK_EQ(noCull.inlineRenderStates.cullMode, std::string("none"));
    CHECK_EQ(noCull.inlineRenderStates.srcBlend, std::string("one"));
    CHECK_EQ(noCull.inlineRenderStates.dstBlend, std::string("one"));

    auto decal = resolveOrFail(resolver, "decal:DIFFUSE_TEXTURE");
    CHECK_EQ(decal.module, std::string("decal"));
    CHECK(decal.inlineRenderStates.blendEnable);
    CHECK(!decal.inlineRenderStates.depthWrite);

    auto opacity = resolveOrFail(resolver, "opacity:DIFFUSE_TEXTURE:NORMALMAP");
    CHECK_EQ(opacity.module, std::string("opacity"));
    CHECK_EQ(specialization(opacity, "TMaterial"), std::string("DiffuseNormalMaterial"));
    CHECK_EQ(specialization(opacity, "TLighting"), std::string("SimpleLighting"));
    CHECK(opacity.inlineRenderStates.blendEnable);

    auto customizable = resolveOrFail(
        resolver, "generic_customizable:DIFFUSE_TEXTURE:GLOSS_FROM_SPEC");
    CHECK_EQ(customizable.module, std::string("generic_customizable"));
    CHECK_EQ(specialization(customizable, "TLighting"), std::string("SpecularLighting"));
    CHECK(!customizable.inlineRenderStates.blendEnable);

    auto landscape = resolveOrFail(resolver, "landscape:DIFFUSE_TEXTURE");
    CHECK_EQ(landscape.module, std::string("landscape"));
    CHECK_EQ(specialization(landscape, "TLighting"), std::string("SimpleLighting"));
    CHECK(landscape.inlineRenderStates.depthWrite);

    auto gui = resolveOrFail(resolver, "gui:DIFFUSE_TEXTURE");
    CHECK_EQ(gui.module, std::string("gui"));
    CHECK(!gui.inlineRenderStates.depthEnable);
    CHECK(gui.inlineRenderStates.blendEnable);
    CHECK_EQ(gui.inlineRenderStates.cullMode, std::string("none"));

    auto text = resolveOrFail(resolver, "Text");
    CHECK(text.legacy);
    CHECK(text.legacyKeywordFallback);
    CHECK_EQ(text.legacyBuiltinPipeline, std::string("text"));
    CHECK_EQ(text.module, std::string(""));

    auto vertexColor = resolveOrFail(resolver, "VertexColorTextured");
    CHECK_EQ(vertexColor.legacyBuiltinPipeline, std::string("vertex_color_textured"));

    auto radial = resolveOrFail(resolver, "VertexColorTexturedRadial");
    CHECK_EQ(radial.legacyBuiltinPipeline, std::string("bitmap_radial"));

    render::shader::ShaderDescQuery unknownQuery;
    unknownQuery.legacyTemplateHash = nameHash("mystery:UNKNOWN");
    render::shader::MaterialShaderDesc unknown;
    CHECK(!resolver.resolve(unknownQuery, unknown));
}

TEST_CASE(diesel_shader_resolver_registration_is_removed_by_owner_on_shutdown) {
    auto resolver = diesel::dieselShaderResolverInstance();
    resolver->clear();
    CHECK(resolver->loadTemplateDatabase(asBytes(buildTemplateXml())));
    diesel::registerDieselShaderResolver();

    render::shader::ShaderDescQuery query;
    query.legacyTemplateHash = nameHash("generic:DIFFUSE_TEXTURE:NORMALMAP");
    render::shader::MaterialShaderDesc out;
    CHECK(render::shader::resolveShaderDescFromResolvers(query, out));
    CHECK_EQ(out.module, std::string("generic"));

    const size_t removed = render::shader::removeShaderDescResolversForOwner("diesel");
    CHECK(removed >= size_t(1));
    CHECK(!render::shader::resolveShaderDescFromResolvers(query, out));
    resolver->clear();
}

#endif // PETROL_ENABLE_DIESEL
