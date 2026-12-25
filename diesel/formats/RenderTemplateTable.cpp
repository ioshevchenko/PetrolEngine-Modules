#include "RenderTemplateTable.hpp"

#include "core/Math/Hash64.hpp"

namespace diesel {

    void RenderTemplateTable::add(RenderTemplate tmpl) {
        const uint64_t hash = core::math::Hash64::hashString(tmpl.fullName, 0);
        m_templates.emplace(hash, std::move(tmpl));
    }

    const RenderTemplate* RenderTemplateTable::find(uint64_t nameHash) const {
        auto it = m_templates.find(nameHash);
        return it != m_templates.end() ? &it->second : nullptr;
    }

    const RenderTemplate* RenderTemplateTable::find(const std::string& name) const {
        return find(core::math::Hash64::hashString(name, 0));
    }

} // namespace diesel
