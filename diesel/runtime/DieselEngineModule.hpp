#pragma once

#include "engine/ModuleCpp.hpp"

namespace core {
    class EngineModuleRegistry;
}

namespace diesel {
    // Dynamic C++ module entry point (petrol_diesel.dll / libpetrol_diesel.so).
    // Registers all Diesel-specific wiring on the neutral module registry.
    class DieselEngineModule final : public core::IEngineModule {
    public:
        bool initialize(core::EngineModuleRegistry* modules) override;
        void shutdown() override;
    };

    // Registers all Diesel-specific wiring (mounts, launch arguments, profile selection,
    // runtime factory, engine providers and overlay rendering) on the neutral module registry.
    void registerDieselModule(core::EngineModuleRegistry& modules);
}
