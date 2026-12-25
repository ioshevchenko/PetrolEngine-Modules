#ifndef PETROLENGINE_DIESEL_SHADERRESOLVER_HPP
#define PETROLENGINE_DIESEL_SHADERRESOLVER_HPP

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "RenderTemplateTable.hpp"
#include "render/Shader/ShaderDesc.hpp"

namespace diesel {

    class DieselShaderResolver final : public render::shader::IShaderDescResolver {
    public:
        bool loadTemplateDatabase(std::span<const uint8_t> data, std::string* error = nullptr);
        void addTemplateTable(RenderTemplateTable table);
        void clear();

        bool resolve(const render::shader::ShaderDescQuery& query,
                     render::shader::MaterialShaderDesc& out) const override;

        static std::vector<render::shader::TypeSpecialization> resolveSpecializations(
            const std::string& category,
            const std::vector<std::string>& featureFlags);
        static std::string resolveMaterialType(const std::vector<std::string>& flags);
        static std::string resolveLightingType(const std::vector<std::string>& flags);
        static std::string resolveTransformType(const std::vector<std::string>& flags);
        static std::string resolveStatesForTemplate(const std::string& category,
                                                    const std::vector<std::string>& featureFlags,
                                                    const std::string& technique = "default");
        static const render::shader::RenderStateDesc* renderStatePreset(const std::string& name);

    private:
        mutable std::mutex m_mutex;
        RenderTemplateTable m_templates;
    };

    // Process-local singleton owned by the Diesel module; shared with the neutral resolver
    // registry while the module is loaded and removed on module shutdown.
    std::shared_ptr<DieselShaderResolver> dieselShaderResolverInstance();
    void registerDieselShaderResolver();

} // namespace diesel

#endif
