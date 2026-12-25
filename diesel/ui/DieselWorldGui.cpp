#include "DieselWorldGui.hpp"

#include "Gui.hpp"

namespace diesel {

ui::gui::Gui& worldGui() {
    static ::ui::gui::Gui gui;
    return gui;
}

} // namespace diesel
