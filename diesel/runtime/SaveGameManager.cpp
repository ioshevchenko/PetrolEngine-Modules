#include "SaveGameManager.hpp"
#include "core/BinaryReader.hpp"
#include "core/Math/MD5.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>

namespace diesel {
    using core::readI32;
    using core::writeI32;

    static constexpr uint8_t XOR_KEY[] = {
        0x74, 0x3E, 0x3F, 0xA4, 0x32, 0x43, 0x26, 0x2E, 0x23, 0x36,
        0x37, 0x6A, 0x6D, 0x3A, 0x48, 0x47, 0x3D, 0x53, 0x2D, 0x63,
        0x41, 0x6B, 0x29, 0x38, 0x6A, 0x68, 0x5F, 0x4D, 0x4A, 0x68,
        0x3C, 0x6E, 0x66, 0xF6
    };

    static constexpr uint8_t HASH_KEY[] = {0x1A, 0x1F, 0x32, 0x2C};

    static std::vector<uint8_t> transformData(const std::vector<uint8_t> &data) {
        std::vector ret(data.begin(), data.end());
        for (size_t i = 0; i < data.size(); ++i) {
            const size_t keyIdx = (data.size() + i) * 7 % sizeof(XOR_KEY);
            ret[i] ^= static_cast<uint8_t>(XOR_KEY[keyIdx] * (data.size() - i));
        }
        return ret;
    }

    static std::array<uint8_t, 16> generateSaveHash(std::vector<uint8_t> data) {
        for (size_t i = 0; i < data.size(); ++i) {
            if ((data[i] + HASH_KEY[i % 4]) % 2 != 0) { data[i] = i % 7; }
        }
        return core::math::md5_bytes(data);
    }

    struct SaveBlock {
        static constexpr int32_t VERSION = 10;
        std::vector<uint8_t> data;

        bool read(const uint8_t *&ptr, const uint8_t *end) {
            if (ptr + 4 > end) return false;
            const auto size = readI32(ptr);

            if (ptr + size > end) return false;
            const auto version = readI32(ptr);
            if (version != VERSION) return false;

            const auto dataLen = size - 4 - 16;
            data.assign(ptr, ptr + dataLen);
            ptr += dataLen;

            std::array<uint8_t, 16> hash;
            std::copy(ptr, ptr + 16, hash.begin());
            ptr += 16;

            return hash == core::math::md5_bytes(data);
        }

        [[nodiscard]] std::vector<uint8_t> write() const {
            std::vector<uint8_t> buf;
            writeI32(buf, static_cast<int32_t>(4 + data.size() + 16));
            writeI32(buf, VERSION);
            buf.insert(buf.end(), data.begin(), data.end());
            auto hash = core::math::md5_bytes(data);
            buf.insert(buf.end(), hash.begin(), hash.end());
            return buf;
        }
    };

    SaveGameManager::SlotData SaveGameManager::load(int slot, const std::string &saveSystem) {
        auto path = std::filesystem::path(slotFilePath(slot, saveSystem));

        if (!std::filesystem::exists(path)) {
            return {"FILE_NOT_FOUND", {}};
        }

        std::ifstream file = std::ifstream{path, std::ios::in | std::ios::binary};
        std::vector<uint8_t> data(
            (std::istreambuf_iterator<char>(file)),
            std::istreambuf_iterator<char>()
        );

        auto decrypted = transformData(data);
        const uint8_t* ptr = decrypted.data();
        const uint8_t* end = ptr + decrypted.size();

        if (ptr + 4 > end) return {"CORRUPT", {}};
        const auto version = readI32(ptr);
        if (version != SAVE_VERSION) return {"WRONG_VERSION", {}};

        SaveBlock header, gamedata, footer;
        if (!header.read(ptr, end)) return {"CORRUPT", {}};
        if (!gamedata.read(ptr, end)) return {"CORRUPT", {}};
        if (!footer.read(ptr, end)) return {"CORRUPT", {}};

        const uint8_t* gptr = gamedata.data.data();
        const uint8_t* gend = gptr + gamedata.data.size();
        std::cout << "[SGM] Loaded slot " << slot << " (" << data.size() << " bytes, gamedata " << gamedata.data.size() << " bytes)" << std::endl;
        return {"OK", deserialize(gptr, gend)};
    }

    bool SaveGameManager::save(int slot, const SaveValue &data, const std::string &saveSystem) {
        auto gameBytes = serialize(data);

        SaveBlock header, gamedata, footer;
        gamedata.data = std::move(gameBytes);

        std::vector<uint8_t> buf;
        writeI32(buf, SAVE_VERSION);
        auto hb = header.write();
        auto gb = gamedata.write();
        auto fb = footer.write();
        buf.insert(buf.end(), hb.begin(), hb.end());
        buf.insert(buf.end(), gb.begin(), gb.end());
        buf.insert(buf.end(), fb.begin(), fb.end());
        buf.resize(buf.size() + 16, 0x00);
        auto fileHash = generateSaveHash(buf);
        buf.insert(buf.end(), fileHash.begin(), fileHash.end());

        auto encrypted = transformData(buf);

        auto path = slotFilePath(slot, saveSystem);
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        std::ofstream file(path, std::ios::binary);
        if (!file) return false;
        file.write(reinterpret_cast<const char*>(encrypted.data()), encrypted.size());
        return file.good();
    }

    void SaveGameManager::remove(int slot, const std::string &saveSystem) {
        std::filesystem::remove(slotFilePath(slot, saveSystem));
    }

    std::string SaveGameManager::slotFilePath(int slot, const std::string &saveSystem) const {
        return std::format("{}/save{:03d}.sav", m_savePath, slot);
    }

    std::vector<int> SaveGameManager::enumerateSlots(int firstSlot, int lastSlot, const std::string &saveSystem) {
        std::vector<int> result;
        for (int slot = firstSlot; slot <= lastSlot; ++slot) {
            if (std::filesystem::exists(slotFilePath(slot, saveSystem)))
                result.push_back(slot);
        }
        return result;
    }
}
