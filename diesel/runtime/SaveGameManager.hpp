#ifndef PETROLENGINE_SAVEGAMEMANAGER_H
#define PETROLENGINE_SAVEGAMEMANAGER_H

#include <cstdint>
#include <string>
#include <vector>
#include "diesel/formats/SaveDataSerializer.hpp"

namespace diesel {

    class SaveGameManager {
        int m_maxSlots = 100;
        std::string m_savePath;

    public:
        void setMaxNrSlots(int count) { m_maxSlots = count; }
        void setSavePath(const std::string& path) { m_savePath = path; }

        struct SlotData {
            std::string status; // "OK", "FILE_NOT_FOUND", "WRONG_VERSION"
            SaveValue data;
        };

        SlotData load(int slot, const std::string& saveSystem);
        bool save(int slot, const SaveValue& data, const std::string& saveSystem);
        void remove(int slot, const std::string& saveSystem);
        std::vector<int> enumerateSlots(int firstSlot, int lastSlot, const std::string& saveSystem);

    private:
        static constexpr int32_t SAVE_VERSION = 10;
        std::string slotFilePath(int slot, const std::string& saveSystem) const;
    };

}

#endif
