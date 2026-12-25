#ifndef PETROLENGINE_QUADFIELDBINDING_HPP
#define PETROLENGINE_QUADFIELDBINDING_HPP
#include <sol/sol.hpp>

namespace core { class Scene; }

namespace scripting::bindings {
    // Регистрирует методы quad_field на переданной метатаблице. Выделено из
    // WorldBinding.cpp: сам движковый слой живёт в world::navigation::NavigationSystem,
    // а здесь остаётся только склейка с Lua — разбор variadic_args, конверсия id
    // число<->строка, сборка таблиц трекеров/линков/путей и обёртка колбэков.
    void registerQuadField(sol::state_view& lua, core::Scene& w, sol::table& mt);

    // s_navLinkObjects (Lua-таблицы нав-линков) переехал сюда вместе с add_nav_link,
    // но clearWorldStubs() в WorldBinding.cpp по-прежнему обязан его сбрасывать при
    // выгрузке уровня — статик файловый, поэтому доступ только через эту функцию.
    void clearNavLinkObjects();
}

#endif
