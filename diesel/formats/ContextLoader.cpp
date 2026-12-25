#include "ContextLoader.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include <pugixml.hpp>
#include <cstdio>
#include <fstream>
#include <vector>

namespace diesel {
    ContextConfig parseContext(std::span<const uint8_t> xml) {
        ContextConfig c;
        pugi::xml_document doc;
        if (auto res = doc.load_buffer(xml.data(), xml.size()); !res) {
            std::printf("[context] parse failed: %s\n", res.description());
            return c;
        }
        pugi::xml_node ctx = doc.child("context");
        pugi::xml_node gn = ctx.child("game_name");
        c.gameNameShort = gn.attribute("short_name").value();
        c.gameNameLong  = gn.attribute("long_name").value();
        c.gameNameFull  = gn.attribute("full_name").value();
        pugi::xml_node sc = ctx.child("script");
        c.scriptExec = sc.attribute("exec").value();
        c.coreName   = sc.attribute("core").value();
        c.threadedRenderer = ctx.child("threaded_renderer").attribute("value").as_bool(false);
        pugi::xml_node d = ctx.child("distribution");
        c.distribution            = d.attribute("distribution").value();
        c.matchmakingDistribution = d.attribute("matchmaking_distribution").value();
        c.steamAppId = ctx.child("steam").attribute("id").value();
        pugi::xml_node e = ctx.child("epic");
        c.epic.productName  = e.attribute("product_name").value();
        c.epic.productId    = e.attribute("product_id").value();
        c.epic.clientId     = e.attribute("client_id").value();
        c.epic.clientSecret = e.attribute("client_secret").value();
        c.epic.sandboxId    = e.attribute("sandbox_id").value();
        c.epic.deploymentId = e.attribute("deployment_id").value();
        return c;
    }

    ContextConfig loadContextFromFile(const std::filesystem::path& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            const auto utf8 = path.u8string();
            std::printf("[context] cannot open %s\n", reinterpret_cast<const char*>(utf8.c_str()));
            return {};
        }
        std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), {});
        return parseContext(buf);
    }

    ContextConfig loadContext(core::manager::PackageManager& pm, const std::filesystem::path& localPath) {
        if (pm.format() == core::package::PackageFormat::Crate) {
            // Confirmed path (the engine notes signature records + the
            // pre-existing resolveFromGameConfig in DistributionConfig.cpp): the asset's
            // full path is "settings/game_config", name_id/ext is "game_config".
            uint64_t path = core::math::Hash64::hashString("settings/game_config", 0);
            uint64_t ext  = core::math::Hash64::hashString("game_config", 0);
            if (auto data = pm.read(path, ext); data && !data->empty())
                return parseContext(*data);
            const auto utf8 = localPath.u8string();
            std::printf("[context] settings/game_config not found; falling back to %s\n",
                        reinterpret_cast<const char*>(utf8.c_str()));
        }
        return loadContextFromFile(localPath);
    }
}
