#ifndef PETROLENGINE_SAVETASKTYPE_HPP
#define PETROLENGINE_SAVETASKTYPE_HPP

namespace diesel {
    enum SaveTaskType {
        IDLE_TASK_TYPE = 1,
        LOAD_TASK_TYPE = 2,
        SAVE_TASK_TYPE = 3,
        DELETE_TASK_TYPE = 4,
        CHECK_SPACE_REQUIRED_TASK_TYPE = 5,
        ENUMERATE_SLOTS_TASK_TYPE = 6
    };
}

#endif
