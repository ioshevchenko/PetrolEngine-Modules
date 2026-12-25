#pragma once

#include "input/InputLayout.hpp"

namespace diesel {
    // Builds the input naming/index layout expected by the PD2 controller_settings and
    // InputBinding Lua surface (keyboard aliases, mouse button ordering/wheel ids, gamepad
    // names/aliases/numeric indexes and axis names).
    [[nodiscard]] input::InputLayout makePd2InputLayout();

    // Installs that layout as the process-wide input layout. Must run before InputSystem (and its
    // controllers) are constructed; the Diesel bootstrap startup hook does this.
    void registerPd2InputLayout();
}
