#include "test_main.hpp"

#ifdef PETROL_ENABLE_DIESEL

#include "diesel/formats/RenderTemplateDB.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {
std::span<const uint8_t> asBytes(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}
} // namespace

TEST_CASE(render_template_db_parses_root_element_and_template_fields) {
    constexpr std::string_view kXml = R"(<?xml version="1.0" encoding="utf-8"?>
<diesel_render_system>
  <render_templates>
    <template name="generic:DIFFUSE_TEXTURE:NORMALMAP">
      <shader_input_declaration>
        <variable name="diffuse_texture" type="texture" ui_name="Diffuse" default="textures/white" expects_gamma_corrected="true"/>
      </shader_input_declaration>
      <technique name="default">
        <method name="main" platforms="pc" required_caps=""/>
      </technique>
    </template>
  </render_templates>
</diesel_render_system>
)";

    diesel::RenderTemplateTable table;
    CHECK(diesel::parseDieselRenderTemplateDB(asBytes(kXml), table));
    CHECK_EQ(table.count(), size_t(1));
    const auto* tmpl = table.find("generic:DIFFUSE_TEXTURE:NORMALMAP");
    CHECK(tmpl != nullptr);
    if (!tmpl) return;
    CHECK_EQ(tmpl->category, std::string("generic"));
    CHECK_EQ(tmpl->featureFlags.size(), size_t(2));
    if (tmpl->featureFlags.size() == 2) {
        CHECK_EQ(tmpl->featureFlags[0], std::string("DIFFUSE_TEXTURE"));
        CHECK_EQ(tmpl->featureFlags[1], std::string("NORMALMAP"));
    }
    CHECK_EQ(tmpl->variables.size(), size_t(1));
    if (!tmpl->variables.empty()) {
        CHECK_EQ(tmpl->variables[0].name, std::string("diffuse_texture"));
        CHECK(tmpl->variables[0].expectsGammaCorrected);
    }
    CHECK_EQ(tmpl->techniques.size(), size_t(1));
    if (!tmpl->techniques.empty()) {
        CHECK_EQ(tmpl->techniques[0].name, std::string("default"));
        CHECK_EQ(tmpl->techniques[0].methods.size(), size_t(1));
    }
}

TEST_CASE(render_template_db_rejects_missing_render_templates) {
    constexpr std::string_view kXml = "<diesel_render_system></diesel_render_system>";
    diesel::RenderTemplateTable table;
    CHECK(!diesel::parseDieselRenderTemplateDB(asBytes(kXml), table));
    CHECK_EQ(table.count(), size_t(0));
}

TEST_CASE(render_template_db_parses_real_corpus_database_when_present) {
    const std::filesystem::path path =
        std::filesystem::path(PETROL_SOURCE_DIR) / "from_diesel" / "settings" / "shaders" /
        "base.render_template_database";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return;

    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
    diesel::RenderTemplateTable table;
    CHECK(diesel::parseDieselRenderTemplateDB(bytes, table));
    CHECK(table.count() > 0);
    CHECK(table.find("decal") != nullptr);
}

#endif // PETROL_ENABLE_DIESEL
