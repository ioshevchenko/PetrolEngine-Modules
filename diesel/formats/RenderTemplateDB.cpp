#include "RenderTemplateDB.hpp"

#include "core/XmlReader.hpp"
#include <cstdio>

namespace diesel {

    static void parseTemplate(const core::xml::XmlNode& node, RenderTemplate& tmpl) {
        tmpl.fullName = node.attribute("name");

        // Split "generic:DIFFUSE_TEXTURE:NORMALMAP" -> category + flags
        size_t firstColon = tmpl.fullName.find(':');
        if (firstColon == std::string::npos) {
            tmpl.category = tmpl.fullName;
        } else {
            tmpl.category = tmpl.fullName.substr(0, firstColon);
            std::string flags = tmpl.fullName.substr(firstColon + 1);
            size_t pos = 0;
            while (pos < flags.size()) {
                size_t next = flags.find(':', pos);
                if (next == std::string::npos) next = flags.size();
                tmpl.featureFlags.push_back(flags.substr(pos, next - pos));
                pos = next + 1;
            }
        }

        const auto decl = node.child("shader_input_declaration");
        if (decl.valid()) {
            for (auto varNode : decl) {
                if (varNode.name() != "variable") continue;
                ShaderVariable var;
                var.name = varNode.attribute("name");
                var.type = varNode.attribute("type");
                var.uiName = varNode.attribute("ui_name");
                var.defaultVal = varNode.attribute("default");
                const auto gamma = varNode.attribute("expects_gamma_corrected");
                var.expectsGammaCorrected = gamma == "true" || gamma == "1";
                tmpl.variables.push_back(std::move(var));
            }
        }

        for (auto techNode : node) {
            if (techNode.name() != "technique") continue;
            RenderTechnique tech;
            tech.name = techNode.attribute("name");
            for (auto methodNode : techNode) {
                if (methodNode.name() != "method") continue;
                RenderMethod method;
                method.name = methodNode.attribute("name");
                method.platforms = methodNode.attribute("platforms");
                method.requiredCaps = methodNode.attribute("required_caps");
                tech.methods.push_back(std::move(method));
            }
            tmpl.techniques.push_back(std::move(tech));
        }
    }

    bool parseDieselRenderTemplateDB(std::span<const uint8_t> data,
                                     RenderTemplateTable& out) {
        const auto doc = core::xml::parseXmlOrBinary(data);
        if (!doc.valid()) {
            std::printf("[RenderTemplateDB] XML parse error\n");
            return false;
        }

        // parseXmlOrBinary returns the document's root element, so for the normal
        // <diesel_render_system> document `doc` already IS that element. Also accept a
        // wrapper node (and leading comment/processing siblings) for scriptdata callers.
        core::xml::XmlNode system;
        if (doc.name() == "diesel_render_system") {
            system = doc;
        } else {
            for (auto node = doc; node.valid(); node = node.nextSibling()) {
                if (node.name() == "diesel_render_system") {
                    system = node;
                    break;
                }
            }
            if (!system.valid()) system = doc.child("diesel_render_system");
        }
        const auto root = system.valid() ? system.child("render_templates") : core::xml::XmlNode();
        if (!root.valid()) {
            std::printf("[RenderTemplateDB] Missing <diesel_render_system>/<render_templates>\n");
            return false;
        }

        for (auto node : root) {
            if (node.name() != "template") continue;
            RenderTemplate tmpl;
            parseTemplate(node, tmpl);
            out.add(std::move(tmpl));
        }
        return true;
    }

}
