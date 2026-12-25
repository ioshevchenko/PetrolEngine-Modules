#ifndef PETROLENGINE_DIESEL_RENDERTEMPLATEDB_HPP
#define PETROLENGINE_DIESEL_RENDERTEMPLATEDB_HPP

#include <cstdint>
#include <span>

#include "RenderTemplateTable.hpp"

namespace diesel {

    // Parses a Diesel render_template_database XML/scriptdata buffer into a
    // diesel::RenderTemplateTable.
    bool parseDieselRenderTemplateDB(std::span<const uint8_t> data,
                                     RenderTemplateTable& out);

} // namespace diesel

#endif
