#pragma once

namespace network::steam {

    class LBHandler {
    public:
        void registerStorageDoneCallback() {}
        void registerMappingsDoneCallback() {}
        void requestStorage() {}
        void requestUpload() {}
    };

    LBHandler& lbHandler();
}
