#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/formats/DieselModelLoader.hpp"
#include "diesel/formats/ScriptDataParser.hpp"
#include "diesel/formats/ScriptDataXml.hpp"
#include "diesel/mount/PackageSourceFactory.hpp"
#include "render/Model/ModelLoader.hpp"
#include <cstdio>
#include <cstdlib>
#include <functional>

// Read-only inspection of packaged mission data; no renderer or game session required.
int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: mission_asset_inspect ASSET_DIRECTORY RESOURCE_PATH EXTENSION\n");
        return 2;
    }
    core::manager::PackageManager packages(core::package::makePackageSource(argv[1]));
    const auto bytes = packages.read(core::math::Hash64::hashString(argv[2], 0),
                                    core::math::Hash64::hashString(argv[3], 0));
    if (!bytes) { std::fprintf(stderr, "resource missing\n"); return 1; }
    if (std::string(argv[3]) == "model") {
        diesel::registerDieselModelDecoder();
        const auto model = render::model::decodeModelBytes(*bytes);
        if (!model) return 1;
        const auto dumpObject = [&](const auto& object) {
            if (object.animSectionIds.empty()) return;
            std::printf("node=%016llx parent=%u\n", (unsigned long long)object.hashName, object.parentId);
            for (auto id : object.animSectionIds) {
                const auto it = model->animTracks.find(id);
                if (it == model->animTracks.end()) continue;
                const auto& track = it->second;
                const bool rotation = !track.rotationKeys.empty();
                const size_t keys = rotation ? track.rotationKeys.size() : track.positionKeys.size();
                std::printf("  track=%u rotation=%d enabled=%d loop=%d start=%.6f end=%.6f keys=%zu\n", id,
                            (int)rotation, (int)track.enabled, (int)track.loop,
                            track.startTime, track.duration, keys);
                if (rotation) {
                    for (size_t i = 0; i < track.rotationKeys.size() && i < 6; ++i) {
                        const auto& k = track.rotationKeys[i];
                        std::printf("    %.6f: %.6f %.6f %.6f %.6f\n", k.time, k.x, k.y, k.z, k.w);
                    }
                } else {
                    for (size_t i = 0; i < track.positionKeys.size() && i < 6; ++i) {
                        const auto& k = track.positionKeys[i];
                        std::printf("    %.6f: %.6f %.6f %.6f\n", k.time, k.x, k.y, k.z);
                    }
                }
            }
        };
        for (const auto& [id, object] : model->objects) dumpObject(object);
        for (const auto& [id, section] : model->models) dumpObject(section.object3d);
    } else if (!bytes->empty() && (*bytes)[0] == '<') {
        std::fwrite(bytes->data(), 1, bytes->size(), stdout);
    } else {
        const auto root = core::package::parseScriptData(*bytes);
        if (!root) { std::fprintf(stderr, "cannot decode scriptdata\n"); return 1; }
        std::function<void(const core::package::ScriptDataValue&, int)> dump;
        dump = [&](const auto& value, int depth) {
            if (const auto* table = std::get_if<core::package::SDTable>(&value.v)) {
                std::printf("%*s[%s]\n", depth, "", table->meta.c_str());
                for (const auto& [key, entry] : table->entries) {
                    std::printf("%*s%s: ", depth + 2, "", key.c_str());
                    if (entry) dump(*entry, depth + 2);
                }
            } else {
                std::printf("%s\n", core::xml::scriptDataToAttributeString(value).c_str());
            }
        };
        dump(*root, 0);
    }
    std::fflush(stdout);
    return 0;
}
