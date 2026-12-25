// ObjRef — тег сейва, которым формат носит шесть движковых значений: Vector3, Polar, Color,
// Rotation, Idstring, SlotMask. Оба конца конвертации в Lua раньше были заглушками (чтение давало
// nil, запись — Nil), так что значение не просто терялось при загрузке, а стиралось при следующем
// сохранении. Симметричность и делала потерю невидимой.
//
// Здесь проверяется слой формата: полезная нагрузка обязана пережить serialize→deserialize
// побайтово, иначе любая правильная конвертация наверху всё равно приедет испорченной.
#include "test_main.hpp"
#include "core/BinaryReader.hpp"
#include "diesel/formats/SaveDataSerializer.hpp"

#include <cstring>
#include <vector>

using diesel::ObjRef;
using diesel::ObjRefType;
using diesel::SaveValue;

namespace {
    std::vector<uint8_t> bytesOf(const std::initializer_list<float> fs) {
        std::vector<uint8_t> d;
        for (const float f : fs) {
            const size_t at = d.size();
            d.resize(at + 4);
            std::memcpy(d.data() + at, &f, 4);
        }
        return d;
    }

    std::vector<uint8_t> bytesOf(const uint64_t v) {
        std::vector<uint8_t> d(8);
        std::memcpy(d.data(), &v, 8);
        return d;
    }

    SaveValue roundtrip(const SaveValue &in) {
        const std::vector<uint8_t> buf = diesel::serialize(in);
        const uint8_t *p = buf.data();
        return diesel::deserialize(p, p + buf.size());
    }
}

TEST_CASE(objref_payload_survives_roundtrip_for_every_type) {
    // Размеры (12/12/16/16/8/8) взяты из таблицы диспетчеризации оригинала. Если какой-то из них
    // разойдётся, deserialize съедет по потоку и испортит ВСЁ, что лежит после — поэтому каждый
    // тип проверяется отдельно, а не одним общим случаем.
    const std::vector<std::pair<ObjRefType, std::vector<uint8_t>>> cases = {
        {ObjRefType::Vector3,  bytesOf({1.5f, -2.25f, 1024.0f})},
        {ObjRefType::Polar,    bytesOf({3.0f, 45.0f, -90.0f})},
        {ObjRefType::Color,    bytesOf({0.25f, 0.5f, 0.75f, 1.0f})},
        {ObjRefType::Rotation, bytesOf({0.0f, 0.0f, 0.70710678f, 0.70710678f})},
        {ObjRefType::Idstring, bytesOf(uint64_t{0x0123456789ABCDEFull})},
        {ObjRefType::SlotMask, bytesOf(uint64_t{(1ull << 1) | (1ull << 14) | (1ull << 39)})},
    };

    for (const auto &[type, payload]: cases) {
        ObjRef ref;
        ref.typeId = type;
        ref.data = payload;

        const SaveValue out = roundtrip(SaveValue{ref});
        CHECK(std::holds_alternative<ObjRef>(out.v));
        const auto &got = std::get<ObjRef>(out.v);
        CHECK(got.typeId == type);
        CHECK(got.data == payload);
    }
}

TEST_CASE(objref_inside_a_dictionary_does_not_desync_the_stream) {
    // Настоящий сейв — один большой словарь, и ObjRef в нём всегда окружён другими значениями.
    // Здесь ловится именно рассинхрон: если ObjRef прочитан на байт короче или длиннее, пострадает
    // не он сам, а следующий ключ — а такую порчу по симптомам не отличить от «свежего профиля».
    ObjRef pos;
    pos.typeId = ObjRefType::Vector3;
    pos.data = bytesOf({10.0f, 20.0f, 30.0f});

    SaveValue::Dict dict;
    dict.emplace_back(SaveValue{std::string("before")}, SaveValue{std::string("plain")});
    dict.emplace_back(SaveValue{std::string("position")}, SaveValue{pos});
    dict.emplace_back(SaveValue{std::string("after")}, SaveValue{static_cast<int16_t>(1234)});

    const SaveValue out = roundtrip(SaveValue{dict});
    CHECK(std::holds_alternative<SaveValue::Dict>(out.v));

    const auto &got = std::get<SaveValue::Dict>(out.v);
    CHECK_EQ(got.size(), size_t{3});
    CHECK_EQ(std::get<std::string>(got[0].first.v), std::string("before"));
    CHECK_EQ(std::get<std::string>(got[1].first.v), std::string("position"));
    CHECK(std::get<ObjRef>(got[1].second.v).data == pos.data);
    // Ключ и значение ПОСЛЕ ObjRef — то самое, что съезжает при неверном размере.
    CHECK_EQ(std::get<std::string>(got[2].first.v), std::string("after"));
    CHECK_EQ(std::get<int16_t>(got[2].second.v), static_cast<int16_t>(1234));
}

TEST_CASE(unknown_objref_type_does_not_run_off_the_end) {
    // Неизвестный тип читать нечем — размер неизвестен. Проверяем, что deserialize сдаётся тихо,
    // а не уносит указатель за буфер.
    std::vector<uint8_t> buf;
    core::writeU8(buf, static_cast<uint8_t>(diesel::SaveDataType::ObjRef));
    core::writeU32(buf, 0xDEADBEEFu);

    const uint8_t *p = buf.data();
    const SaveValue out = diesel::deserialize(p, p + buf.size());
    CHECK(std::holds_alternative<std::nullptr_t>(out.v));
    CHECK(p <= buf.data() + buf.size());
}
