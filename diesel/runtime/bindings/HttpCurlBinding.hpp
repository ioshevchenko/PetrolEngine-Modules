#ifndef PETROLENGINE_HTTPCURLBINDING_HPP
#define PETROLENGINE_HTTPCURLBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerHttpCurl(sol::state_view &lua);
}

#endif
