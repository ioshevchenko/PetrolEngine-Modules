#include "DieselShaderResolver.hpp"

#include "RenderTemplateDB.hpp"
#include "render/Shader/ShaderDesc.hpp"

#include <algorithm>
#include <cstdio>
#include <unordered_map>
#include <utility>

namespace diesel {
    namespace {
        struct CategoryDesc {
            const char* module;
            const char* defaultStates;
            const char* shadowStates;
            std::vector<std::pair<const char*, const char*>> flagStates;
        };

        const std::unordered_map<std::string, CategoryDesc>& categories() {
            static const std::unordered_map<std::string, CategoryDesc> table = {
                {"generic", {"generic", "opaque", "shadow",
                             {{"TRANSPARENT", "transparent"}}}},
                {"generic_customizable", {"generic_customizable", "opaque", "shadow", {}}},
                {"decal", {"decal", "transparent", nullptr, {}}},
                {"effect", {"effect", "transparent", nullptr,
                            {{"BLEND_ADD", "additive"},
                             {"BLEND_MUL", "additive"},
                             {"DOUBLE_SIDED", "additive_no_cull"}}}},
                {"opacity", {"opacity", "transparent", nullptr, {}}},
                {"gui", {"gui", "gui", nullptr, {}}},
                {"landscape", {"landscape", "opaque", "shadow", {}}},
            };
            return table;
        }

        const std::unordered_map<std::string, render::shader::RenderStateDesc>& statePresets() {
            using render::shader::RenderStateDesc;
            static const std::unordered_map<std::string, RenderStateDesc> table = {
                {"opaque", RenderStateDesc{true, true, "less_equal", "none", false, "one", "zero", true, 0.f, 0.f}},
                {"opaque_no_cull", RenderStateDesc{true, true, "less_equal", "none", false, "one", "zero", true, 0.f, 0.f}},
                {"transparent", RenderStateDesc{true, false, "less_equal", "back", true, "src_alpha", "inv_src_alpha", true, 0.f, 0.f}},
                {"additive", RenderStateDesc{true, false, "less_equal", "back", true, "src_alpha", "one", true, 0.f, 0.f}},
                {"additive_no_cull", RenderStateDesc{true, false, "less_equal", "none", true, "one", "one", true, 0.f, 0.f}},
                {"gui", RenderStateDesc{false, false, "less_equal", "none", true, "src_alpha", "inv_src_alpha", true, 0.f, 0.f}},
                {"gui_add", RenderStateDesc{false, false, "less_equal", "none", true, "src_alpha", "one", true, 0.f, 0.f}},
                {"gui_mul", RenderStateDesc{false, false, "less_equal", "none", true, "dest_color", "zero", true, 0.f, 0.f}},
                {"gui_opaque", RenderStateDesc{false, false, "less_equal", "none", false, "one", "zero", true, 0.f, 0.f}},
                {"gui_depth", RenderStateDesc{true, false, "less_equal", "none", true, "src_alpha", "inv_src_alpha", true, 0.f, 0.f}},
                {"transparent_no_cull", RenderStateDesc{true, false, "less_equal", "none", true, "src_alpha", "inv_src_alpha", true, 0.f, 0.f}},
                {"shadow", RenderStateDesc{true, true, "less_equal", "back", false, "one", "zero", false, 4.f, 1.5f}},
            };
            return table;
        }

        const char* builtinPipelineForFlatCategory(const std::string& category) {
            if (category == "Text") return "text";
            if (category == "VertexColorTextured") return "vertex_color_textured";
            if (category == "VertexColorTexturedRadial") return "bitmap_radial";
            return nullptr;
        }

        bool hasFlag(const std::vector<std::string>& flags, const char* flag) {
            return std::find(flags.begin(), flags.end(), flag) != flags.end();
        }
    } // namespace

    bool DieselShaderResolver::loadTemplateDatabase(std::span<const uint8_t> data, std::string* error) {
        RenderTemplateTable parsed;
        if (!parseDieselRenderTemplateDB(data, parsed)) {
            if (error) *error = "failed to parse render_template_database";
            return false;
        }
        addTemplateTable(std::move(parsed));
        if (error) error->clear();
        return true;
    }

    void DieselShaderResolver::addTemplateTable(RenderTemplateTable table) {
        std::lock_guard lock(m_mutex);
        for (const auto& [hash, tmpl] : table.templates()) {
            (void)hash;
            m_templates.add(tmpl);
        }
    }

    void DieselShaderResolver::clear() {
        std::lock_guard lock(m_mutex);
        m_templates.clear();
    }

    const render::shader::RenderStateDesc* DieselShaderResolver::renderStatePreset(const std::string& name) {
        const auto& table = statePresets();
        const auto it = table.find(name);
        return it != table.end() ? &it->second : nullptr;
    }

    std::string DieselShaderResolver::resolveMaterialType(const std::vector<std::string>& flags) {
        const bool hasDiffuse = hasFlag(flags, "DIFFUSE_TEXTURE") || hasFlag(flags, "DIFFUSE0_TEXTURE");
        const bool hasNormal = hasFlag(flags, "NORMALMAP");
        const bool hasOpacity = hasFlag(flags, "OPACITY_TEXTURE");
        const bool hasGsma = hasFlag(flags, "GSMA_TEXTURE");
        const bool hasTint = hasFlag(flags, "SIMPLE_TINT");
        const bool hasSelfIllum = hasFlag(flags, "SELF_ILLUMINATION");

        if (hasSelfIllum && hasDiffuse) return "EmissiveMaterial";
        if (hasTint && hasDiffuse) return "TintedDiffuseMaterial";
        if (hasGsma && hasNormal && hasDiffuse) return "PBRMaterial";
        if (hasOpacity && hasNormal && hasDiffuse) return "DiffuseNormalOpacityMaterial";
        if (hasOpacity && hasDiffuse) return "DiffuseOpacityMaterial";
        if (hasNormal && hasDiffuse) return "DiffuseNormalMaterial";
        if (hasDiffuse) return "DiffuseMaterial";
        return "FlatMaterial";
    }

    std::string DieselShaderResolver::resolveLightingType(const std::vector<std::string>& flags) {
        const bool hasGsma = hasFlag(flags, "GSMA_TEXTURE");
        const bool hasGloss = hasFlag(flags, "GLOSS_FROM_SPEC");
        return (hasGsma || hasGloss) ? "SpecularLighting" : "SimpleLighting";
    }

    std::string DieselShaderResolver::resolveTransformType(const std::vector<std::string>& flags) {
        if (hasFlag(flags, "VEGETATION_BENDING")) return "VegetationTransform";
        if (hasFlag(flags, "CAMERA_FACING_BILLBOARD")) return "BillboardTransform";
        return "StandardTransform";
    }

    std::vector<render::shader::TypeSpecialization> DieselShaderResolver::resolveSpecializations(
            const std::string& category,
            const std::vector<std::string>& featureFlags) {
        std::vector<render::shader::TypeSpecialization> specs;
        specs.push_back({"TMaterial", resolveMaterialType(featureFlags)});

        if (category == "generic") {
            specs.push_back({"TLighting", resolveLightingType(featureFlags)});
            specs.push_back({"TTransform", resolveTransformType(featureFlags)});
            specs.push_back({"TOpacity",
                hasFlag(featureFlags, "ALPHA_MASKED") ? "AlphaMaskDefault" : "NoOpacity"});
        } else if (category == "opacity" || category == "generic_customizable" ||
                   category == "landscape") {
            specs.push_back({"TLighting", resolveLightingType(featureFlags)});
        }
        return specs;
    }

    std::string DieselShaderResolver::resolveStatesForTemplate(
            const std::string& category,
            const std::vector<std::string>& featureFlags,
            const std::string& technique) {
        const auto& cats = categories();
        const auto catIt = cats.find(category);
        if (catIt == cats.end()) return "opaque";
        const auto& cat = catIt->second;

        std::string states;
        if (technique == "shadow_caster" && cat.shadowStates) {
            states = cat.shadowStates;
        } else {
            states = cat.defaultStates ? cat.defaultStates : "opaque";
        }
        for (const auto& flag : featureFlags) {
            for (const auto& [name, overrideState] : cat.flagStates) {
                if (flag == name) states = overrideState;
            }
        }
        return states;
    }

    bool DieselShaderResolver::resolve(const render::shader::ShaderDescQuery& query,
                                       render::shader::MaterialShaderDesc& out) const {
        if (query.legacyTemplateHash == 0 || !query.shaderName.empty()) return false;

        std::lock_guard lock(m_mutex);
        const RenderTemplate* tmpl = m_templates.find(query.legacyTemplateHash);
        if (!tmpl) return false;

        render::shader::MaterialShaderDesc desc;
        desc.name = tmpl->fullName;
        desc.rootId = "diesel";
        desc.vertexEntry = "vertexMain";
        desc.fragmentEntry = "fragmentMain";
        desc.vertexLayout = "mesh";
        desc.legacy = true;
        desc.legacyKeywordFallback = true;

        const auto& cats = categories();
        if (const auto catIt = cats.find(tmpl->category); catIt != cats.end()) {
            const auto& cat = catIt->second;
            desc.module = cat.module;
            desc.specializations = resolveSpecializations(tmpl->category, tmpl->featureFlags);
            const std::string states = resolveStatesForTemplate(tmpl->category, tmpl->featureFlags);
            desc.renderStatePreset = states;
            const auto* preset = renderStatePreset(states);
            if (!preset) return false;
            desc.hasInlineRenderStates = true;
            desc.inlineRenderStates = *preset;
        } else if (const char* pipe = builtinPipelineForFlatCategory(tmpl->category)) {
            desc.legacyBuiltinPipeline = pipe;
            desc.renderStatePreset = "opaque";
            if (const auto* preset = renderStatePreset("opaque")) {
                desc.hasInlineRenderStates = true;
                desc.inlineRenderStates = *preset;
            }
        } else {
            return false;
        }

        out = std::move(desc);
        return true;
    }

    std::shared_ptr<DieselShaderResolver> dieselShaderResolverInstance() {
        static auto instance = std::make_shared<DieselShaderResolver>();
        return instance;
    }

    void registerDieselShaderResolver() {
        render::shader::registerShaderDescResolver(
            "diesel", dieselShaderResolverInstance(), 0, "diesel");
    }

} // namespace diesel
