#pragma once

#include "diesel/navigation/NavigationSystem.hpp"

// Навигационное состояние Diesel-модуля (world::navigation::NavigationSystem) теперь живёт
// внутри модуля, а не в core::Scene. Эти ссылки-обёртки сохраняют прежние имена (s_navField и
// компания), которые WorldBinding.cpp и QuadFieldBinding.cpp использовали, когда навигация была
// девятью функциональными статиками в одном файле — перенос состояния и переписывание тел
// биндингов были разными задачами. Раньше каждый из двух TU держал свою копию этого блока
// (макросы не переходят границу translation unit), теперь оба включают этот заголовок.
namespace diesel::navigation {
    inline world::navigation::NavigationSystem& system() {
        static world::navigation::NavigationSystem instance;
        return instance;
    }
}

namespace scripting::bindings {
    inline world::navigation::NavigationSystem& navSys() {
        return diesel::navigation::system();
    }
}
#define s_navField        ::scripting::bindings::navSys().field()
#define s_navSearchService ::scripting::bindings::navSys().searches()
#define s_coverField      ::scripting::bindings::navSys().covers()
#define s_obstacleField   ::scripting::bindings::navSys().obstacles()
#define s_navLinkFilter   ::scripting::bindings::navSys().linkFilter()
