#ifndef PETROLENGINE_DIESELPHYSICSSETTINGS_HPP
#define PETROLENGINE_DIESELPHYSICSSETTINGS_HPP

#include "world/PhysicsTemplateSettings.hpp"

namespace diesel {
    // Lazily parses settings/physics_settings from the mounted packages into neutral
    // body templates and collision-class settings.
    const core::PhysicsSettings& dieselPhysicsSettings();
}

#endif
