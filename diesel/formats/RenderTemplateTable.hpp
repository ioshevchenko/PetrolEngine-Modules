#ifndef PETROLENGINE_DIESEL_RENDERTEMPLATETABLE_HPP
#define PETROLENGINE_DIESEL_RENDERTEMPLATETABLE_HPP

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace diesel {

    struct ShaderVariable {
        std::string name;
        std::string type;       // "texture", "scalar", "vector3"
        std::string uiName;
        std::string defaultVal;
        bool expectsGammaCorrected = false;
    };

    struct RenderMethod {
        std::string name;
        std::string platforms;
        std::string requiredCaps;
    };

    struct RenderTechnique {
        std::string name;       // "default", "shadow_caster"
        std::vector<RenderMethod> methods;
    };

    struct RenderTemplate {
        std::string fullName;
        std::string category;                    // "generic", "decal", "effect", ...
        std::vector<std::string> featureFlags;
        std::vector<ShaderVariable> variables;
        std::vector<RenderTechnique> techniques;
    };

    class RenderTemplateTable {
    public:
        void add(RenderTemplate tmpl);
        const RenderTemplate* find(uint64_t nameHash) const;
        const RenderTemplate* find(const std::string& name) const;
        const auto& templates() const { return m_templates; }
        size_t count() const { return m_templates.size(); }
        void clear() { m_templates.clear(); }

    private:
        std::unordered_map<uint64_t, RenderTemplate> m_templates;
    };

} // namespace diesel

#endif
