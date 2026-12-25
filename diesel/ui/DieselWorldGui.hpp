#ifndef PETROLENGINE_DIESEL_WORLDGUI_HPP
#define PETROLENGINE_DIESEL_WORLDGUI_HPP

namespace ui::gui { class Gui; }

namespace diesel {

// Process-wide world-space GUI used by World:newgui()/World:gui().
::ui::gui::Gui& worldGui();

} // namespace diesel

#endif
