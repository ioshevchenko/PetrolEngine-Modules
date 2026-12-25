#include "LBHandler.hpp"

namespace network::steam {
    static LBHandler s_instance;
    LBHandler& lbHandler() { return s_instance; }
}
