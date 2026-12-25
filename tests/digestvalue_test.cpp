// Application:digest_value — обфускация, через которую игра хранит уровень, ранг infamy, деньги и
// опыт. Любая асимметрия encode/decode тихо превращает сохранённое значение в 0, а не в ошибку,
// поэтому round-trip проверяется здесь, а не ловится по симптомам в меню.
#include "test_main.hpp"
#include "diesel/runtime/Application.h"
#include "diesel/formats/SaveDataSerializer.hpp"

#include <locale>
#include <string>

using core::Application;

TEST_CASE(digest_roundtrip_preserves_integers) {
    // Уровень и ранг — целые; это основной путь.
    for (const double v : {0.0, 1.0, 7.0, 42.0, 99.0, 100.0, 145.0, 1000.0}) {
        const std::string enc = Application::digestEncode(v);
        CHECK_EQ(Application::digestDecode(enc), v);
    }
}

TEST_CASE(digest_roundtrip_preserves_fractions) {
    // Дробные значения — те, что ломались при ru-локали: '0,2' парсится как 0.
    CHECK_EQ(Application::digestDecode(Application::digestEncode(0.2)), 0.2);
    CHECK_EQ(Application::digestDecode(Application::digestEncode(0.5)), 0.5);
}

TEST_CASE(digest_roundtrip_survives_numeric_locale) {
    // main() специально не трогает setlocale, но модуль обязан быть устойчив сам по себе:
    // encode форматирует, decode парсит, и оба должны игнорировать LC_NUMERIC.
    const std::locale previous = std::locale::global(std::locale::classic());
    try {
        std::locale::global(std::locale("de-DE"));  // десятичный разделитель — запятая
    } catch (...) {
        // Локали нет в системе — проверять нечего, тест вырождается в round-trip выше.
    }
    const double decoded = Application::digestDecode(Application::digestEncode(0.2));
    std::locale::global(previous);
    CHECK_EQ(decoded, 0.2);
}

TEST_CASE(digest_encoded_form_is_not_the_plain_number) {
    // Смысл digest — что в сейве лежит не читаемое число. Если encode вдруг станет
    // тождественным, сохранения будут совместимы «сами с собой» и молча разойдутся с игрой.
    const std::string enc = Application::digestEncode(42.0);
    CHECK(enc != "42");
    CHECK(enc.size() > 2);
}

TEST_CASE(digest_decode_of_garbage_is_zero_not_a_crash) {
    // Сейв от другой сборки/повреждённый — decode обязан вернуть 0, а не упасть.
    CHECK_EQ(Application::digestDecode(""), 0.0);
    CHECK_EQ(Application::digestDecode("zz"), 0.0);
}

// Формат сейва строки НЕ обфусцирует. Схема «0xFE минус символ плюс бегущий ключ» существует в
// бинарнике игры ровно один раз — это Application:digest_value, и работает она на уровне скрипта:
// менеджер обфусцирует число и отдаёт результат как обычную строку, которую сейв пишет как есть.
// Раньше здесь гадали по байтам, снимали с digest-значений лишний слой и обнуляли уровень, ранг,
// деньги и опыт. Признак был в длине: у digest-результата она всегда чётная.
TEST_CASE(save_strings_are_stored_verbatim) {
    diesel::SaveValue::Dict dict;
    dict.emplace_back(diesel::SaveValue{std::string("user_id")},
                      diesel::SaveValue{std::string("76561198144171764")});
    const auto bytes = diesel::serialize(diesel::SaveValue{dict});

    const uint8_t* p = bytes.data();
    const auto round = diesel::deserialize(p, bytes.data() + bytes.size());
    const auto& out = std::get<diesel::SaveValue::Dict>(round.v);
    CHECK_EQ(std::get<std::string>(out[0].second.v), std::string("76561198144171764"));
}

TEST_CASE(digested_number_survives_a_save_roundtrip) {
    // Тот самый путь, что ломался: число -> digest -> строка в сейве -> чтение -> digest обратно.
    // Один лишний раунд расшифровки в сейве превращал это в 0.
    for (const double value : {0.0, 1.0, 42.0, 145.0}) {
        const std::string digested = Application::digestEncode(value);

        diesel::SaveValue::Dict dict;
        dict.emplace_back(diesel::SaveValue{std::string("level")}, diesel::SaveValue{digested});
        const auto bytes = diesel::serialize(diesel::SaveValue{dict});

        const uint8_t* p = bytes.data();
        const auto round = diesel::deserialize(p, bytes.data() + bytes.size());
        const auto& out = std::get<diesel::SaveValue::Dict>(round.v);
        const auto& stored = std::get<std::string>(out[0].second.v);

        CHECK_EQ(stored.size() % 2, static_cast<size_t>(0));  // digest всегда чётной длины
        CHECK_EQ(Application::digestDecode(stored), value);
    }
}
