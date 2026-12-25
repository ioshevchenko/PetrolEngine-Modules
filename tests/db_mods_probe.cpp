#include "core/Manager/PackageManager.hpp"
#include "diesel/profiles/pd2/Pd2Mounts.hpp"
#include "diesel/runtime/bindings/MainDBBinding.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace {
    namespace fs = std::filesystem;

    class Fixture {
    public:
        Fixture() {
            const auto temp = fs::temp_directory_path();
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            for (unsigned attempt = 0; ; ++attempt) {
                root = temp / ("petrol-db-mods-" + std::to_string(stamp) + "-" + std::to_string(attempt));
                if (fs::create_directory(root)) break;
            }
        }

        ~Fixture() {
            std::error_code error;
            fs::remove_all(root, error);
        }

        void write(const fs::path& relative, std::string_view contents) const {
            const auto path = root / relative;
            fs::create_directories(path.parent_path());
            std::ofstream file(path, std::ios::binary);
            if (!file.write(contents.data(), static_cast<std::streamsize>(contents.size())))
                throw std::runtime_error("Could not write DB mods fixture");
        }

        fs::path root;
    };

    void run(sol::state& lua, std::string_view script) {
        const auto result = lua.safe_script(script, sol::script_pass_on_error);
        if (!result.valid()) throw result.get<sol::error>();
    }
}

int main() try {
    Fixture fixture;
    fixture.write("crates.properties", std::string_view("YURI\0\0\0\0\0\0\0\0", 12));
    fixture.write("assets/mod_overrides/Mod B/Lib/Shared.TEXTURE", "B");
    fixture.write("assets/mod_overrides/Mod A/Lib/Shared.TEXTURE", "A");
    fixture.write("assets/mod_overrides/Mod A/Lib/Ignored.LUA", "ignored");

    sol::state lua;
    lua.open_libraries(sol::lib::base);
    sol::state_view view(lua);
    scripting::bindings::registerDB(view);
    run(lua, "assert(next(DB:mods()) == nil); DB:reload_override_mods()");

    core::manager::PackageManager packages(core::package::makePd2Mounts(fixture.root, 0));
    run(lua, R"(
        local mods = DB:mods()
        local count = 0
        for name, data in pairs(mods) do
            assert(name == "Mod A" or name == "Mod B")
            assert(data.enabled == true and #data.files == 1)
            assert(data.files[1] == "lib/shared.texture")
            count = count + 1
        end
        assert(count == 2)
        assert(not DB:has("lua", "lib/ignored"))

        function shared()
            return DB:open("texture", "lib/shared"):read()
        end

        assert(shared() == "A")
        assert(select("#", DB:set_mod_enabled("Mod A", false)) == 0)
        assert(DB:mods()["Mod A"].enabled == false and shared() == "B")
        DB:set_mod_enabled("missing mod", false)
        DB:set_mod_enabled("Mod A", 0)
        assert(DB:mods()["Mod A"].enabled == true and shared() == "A")
        DB:set_mod_enabled("Mod A", false)
    )");

    fixture.write("assets/mod_overrides/Mod C/Lib/New.TEXTURE", "C");
    run(lua, R"(
        assert(DB:mods()["Mod C"] == nil)
        assert(select("#", DB:reload_override_mods()) == 0)
        local mods = DB:mods()
        assert(mods["Mod C"].enabled and mods["Mod C"].files[1] == "lib/new.texture")
        assert(DB:open("texture", "lib/new"):read() == "C")
        assert(mods["Mod A"].enabled == true and shared() == "A")
    )");

    fs::remove_all(fixture.root / "assets/mod_overrides/Mod A");
    run(lua, R"(
        DB:reload_override_mods()
        assert(DB:mods()["Mod A"] == nil and shared() == "B")
    )");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
