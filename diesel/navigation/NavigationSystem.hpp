#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/Math/Vector3.hpp"
#include "diesel/navigation/CoverField.hpp"
#include "diesel/navigation/NavField.hpp"
#include "diesel/navigation/NavLinkFilter.hpp"
#include "diesel/navigation/NavSearchService.hpp"
#include "diesel/navigation/NavTrackerState.hpp"
#include "diesel/navigation/ObstacleField.hpp"

namespace world::navigation {
    // Идентичность трекера для Lua-стороны. 0 — невалидный. Числовой хендл вместо
    // адреса Lua-таблицы: он позволяет этому классу не знать про Lua вовсе, и его
    // нельзя случайно переиспользовать под другой объект.
    using NavTrackerHandle = std::uint64_t;
    // Откуда берутся кандидаты в укрытия. Инжектится владельцем: в проде это скан
    // юнитов слота 36, в тестах — готовый вектор. Так NavigationSystem не знает про
    // core::Scene (иначе цикл: Scene владеет системой, система лезет в Scene).
    using CoverCandidateProvider = std::function<std::vector<CoverSlot>()>;
    // Владелец всего навигационного/AI-состояния движка. До этого класса оно жило
    // девятью функциональными статиками в scripting/bindings/WorldBinding.cpp, что
    // делало его непригодным для тестов и ставило корректность конструирования в
    // зависимость от порядка объявления внутри одного TU (NavSearchService держит
    // ссылку на NavField).
    //
    // Класс НЕ знает ни про sol2, ни про core::Scene — это и правило проекта, и
    // условие тестируемости. Источник кандидатов в укрытия инжектится владельцем
    // (см. CoverCandidateProvider), Lua-объекты адресуются хендлами.
    class NavigationSystem {
    public:
        NavigationSystem() : searches_(field_), covers_(field_), obstacles_(field_) {}

        NavigationSystem(const NavigationSystem&) = delete;
        NavigationSystem& operator=(const NavigationSystem&) = delete;

        [[nodiscard]] NavField& field() { return field_; }
        [[nodiscard]] const NavField& field() const { return field_; }
        [[nodiscard]] NavSearchService& searches() { return searches_; }
        [[nodiscard]] CoverField& covers() { return covers_; }
        [[nodiscard]] ObstacleField& obstacles() { return obstacles_; }
        [[nodiscard]] NavLinkFilter& linkFilter() { return linkFilter_; }
        [[nodiscard]] const NavLinkFilter& linkFilter() const { return linkFilter_; }

        // C++-часть nav-linkʼа. Lua-объект (sol::table со script_data) остаётся в слое
        // скриптов: он нужен, чтобы вернуть в путь ТУ ЖЕ таблицу, которую Lua держит
        // в start_nav_seg.neighbours.
        struct LinkRecord {
            core::math::Vector3 startPos;
            core::math::Vector3 endPos;
            std::uint64_t startSeg = 0;
            std::uint64_t endSeg = 0;
            std::uint64_t access = 0;    // численная конвенция маски доступа
            float delayTime = 0.f;
            std::uint8_t chance = 255;   // quantised add_nav_link `chance`; see NavLinkEdge
        };

        void upsertLink(std::int64_t id, const LinkRecord& rec);
        void removeLink(std::int64_t id);
        void clearLinks();
        [[nodiscard]] LinkRecord* link(std::int64_t id);
        [[nodiscard]] bool hasLink(std::int64_t id) const { return links_.contains(id); }

        void setCoverCandidateProvider(CoverCandidateProvider p) { coverProvider_ = std::move(p); }

        // Перезаливает CoverField из провайдера, НО не чаще одного раза за кадр: повторные
        // вызовы внутри одного кадра читают уже построенное поле. Провайдер обходит всех юнитов
        // мира и резолвит сегмент каждого кандидата, а find_cover зовётся каждым копом по
        // нескольку раз в секунду — без этого кеша выходило O(юниты x комнаты) на КАЖДЫЙ запрос
        // укрытия. Грязным поле помечают update() (граница кадра, движок зовёт его сам) и
        // reset() (смена уровня). Плата — кадр устаревания: юнит, заспавненный уже после
        // перестроения в этом кадре, попадёт в кандидаты со следующего; оригинальный движок и
        // сам сводит топологию раз в кадр. Без провайдера — молчаливый no-op.
        void refreshCovers();

        // Создаёт трекер, отрезолвив его комнату так же, как это делает
        // move() оригинального движка: сначала строгий point-in-room с фильтром
        // enabled-сегмента, и только
        // на промахе — снап к ближайшей комнате, помечающий трекер lost.
        NavTrackerHandle createTracker(const core::math::Vector3& p);

        // Молчаливый no-op на неизвестный хендл — та же пермиссивная дисциплина, что
        // и у остального навигационного слоя.
        void destroyTracker(NavTrackerHandle h);

        // nullptr на неизвестный/уничтоженный хендл.
        [[nodiscard]] world::nav::NavTrackerState* tracker(NavTrackerHandle h);

        // Сколько трекеров сейчас живо. Диагностика утечек: у LuaJIT-таблиц нет __gc,
        // поэтому трекер, брошенный без destroy_nav_tracker, остаётся здесь навсегда —
        // счётчик даёт это увидеть.
        [[nodiscard]] std::size_t trackerCount() const { return trackers_.size(); }

        // Размер клетки, которым load_nav_data разквантовывает границы комнат и дверей.
        [[nodiscard]] float gridSize() const { return gridSize_; }
        void setGridSize(float v) { gridSize_ = v; }

        // Сегмент, которым отвечают лукапы, когда ничего другого не нашлось.
        [[nodiscard]] std::uint64_t firstSegment() const { return firstSegment_; }
        void setFirstSegment(std::uint64_t id) { firstSegment_ = id; }

        // Дренаж очереди поисков — ровно один раз за кадр движка. QuadField::update
        // оригинального движка делает это сам; у него нет
        // Lua-видимого метода update, поэтому драйвит ДВИЖОК, а не Lua-менеджер.
        void update() {
            searches_.update();
            // Граница кадра: следующий запрос укрытия обязан увидеть актуальный набор юнитов.
            coversDirty_ = true;
        }

        // Сброс на exec/level swap. Поиски гасятся БЕЗ вызова колбэков: Lua-стейт,
        // которому они принадлежат, сносится сразу после (ScriptEngine::resetForExec),
        // и вызов протухшего result_clbk ушёл бы в мёртвый стейт.
        void reset() {
            searches_.clear();
            field_.clear();
            covers_.clear();
            obstacles_.clear();
            linkFilter_.clear();
            trackers_.clear();
            links_.clear();
            firstSegment_ = 0;
            gridSize_ = 1.f;
            // Новый уровень — другой набор юнитов. Провайдер НЕ сбрасывается (это проводка
            // времени регистрации, а не состояние уровня), но кеш обязан протухнуть, иначе
            // первый find_cover после смены уровня ответит укрытиями предыдущего.
            coversDirty_ = true;
        }

    private:
        NavField field_;
        // Объявлены ПОСЛЕ field_: каждый держит на него ссылку.
        NavSearchService searches_;
        CoverField covers_;
        ObstacleField obstacles_;
        NavLinkFilter linkFilter_;
        float gridSize_ = 1.f;
        std::uint64_t firstSegment_ = 0;

        std::unordered_map<NavTrackerHandle, std::shared_ptr<world::nav::NavTrackerState>> trackers_;
        // Строго возрастающий: хендл уничтоженного трекера никогда не выдаётся заново.
        NavTrackerHandle nextTrackerHandle_ = 0;

        std::unordered_map<std::int64_t, LinkRecord> links_;

        CoverCandidateProvider coverProvider_;
        // Нужно ли перестроить набор кандидатов при следующем refreshCovers(). Стартует true,
        // чтобы самый первый запрос укрытия построил поле.
        bool coversDirty_ = true;

        // Перезаливает весь набор рёбер в NavField. Дёшево: на уровне десятки линков,
        // а регистрация случается на загрузке или когда mission element переключает один.
        void syncLinksToField();
    };
}
