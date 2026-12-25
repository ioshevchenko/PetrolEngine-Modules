#include "engine/EngineModule.hpp"
#include "render/Shader/ShaderDesc.hpp"

#include <cstdio>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef PETROL_DIESEL_MODULE_ROOT
#error "PETROL_DIESEL_MODULE_ROOT must point at the staged modules/ directory"
#endif

namespace {
bool loadDiesel(core::EngineModuleRegistry& registry) {
    registry.configureDynamicModules("", {std::string(PETROL_DIESEL_MODULE_ROOT)});
    const auto errors = registry.loadDynamicModules();
    for (const auto& error : errors)
        std::printf("module load error: %s\n", error.toString().c_str());
    if (!errors.empty()) return false;
    if (!registry.dynamicModuleHost().isInitialized("diesel")) {
        std::printf("diesel module was not initialized\n");
        return false;
    }
    return true;
}
} // namespace

int main() {
#ifdef _WIN32
    // The test executable lives in the modules build directory while the engine DLLs
    // live in the engine output directory; add that directory to the DLL search path so
    // LoadLibraryEx in ModuleHost can resolve petrol_diesel's dependencies.
    if (HMODULE engineDll = GetModuleHandleW(L"PetrolEngine.dll")) {
        wchar_t path[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(engineDll, path, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            std::wstring dir(path, length);
            const size_t slash = dir.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                dir.resize(slash);
                AddDllDirectory(dir.c_str());
            }
        }
    }
#endif
    const render::shader::ShaderDescQuery query{std::string{}, 0x123456789abcdef0ull, {}};
    render::shader::MaterialShaderDesc out;

    // Cycle 1: prove module initialization registers the resolver under owner "diesel".
    {
        core::EngineModuleRegistry registry;
        if (!loadDiesel(registry)) return 1;
        const size_t removed = render::shader::removeShaderDescResolversForOwner("diesel");
        std::printf("[smoke] registered resolver removed=%zu\n", removed);
        if (removed == 0) return 2;
        (void)registry.shutdownDynamicModules();
    }

    // Cycle 2: module shutdown must unregister the resolver before unloading the DLL.
    {
        core::EngineModuleRegistry registry;
        if (!loadDiesel(registry)) return 3;
        (void)registry.shutdownDynamicModules();
        const bool resolved = render::shader::resolveShaderDescFromResolvers(query, out);
        const size_t remaining = render::shader::removeShaderDescResolversForOwner("diesel");
        std::printf("[smoke] after shutdown resolved=%d remaining=%zu\n",
                    resolved ? 1 : 0, remaining);
        if (resolved || remaining != 0) return 4;
    }
    std::printf("[smoke] diesel module shader resolver lifecycle OK\n");
    return 0;
}
