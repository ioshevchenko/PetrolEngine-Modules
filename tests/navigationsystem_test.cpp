// NavigationSystem: владелец навигационного состояния движка. Эти тесты существуют
// потому, что до выноса из WorldBinding.cpp этот слой было невозможно сконструировать
// без Lua-стейта, и он не был покрыт ничем.
#include "test_main.hpp"
#include "diesel/navigation/NavigationSystem.hpp"

using world::navigation::NavigationSystem;
using world::navigation::NavRoom;
using core::math::Vector3;

TEST_CASE(navsystem_tracker_handles_are_unique_and_resolvable) {
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });

    const auto a = sys.createTracker(Vector3(10.f, 0.f, 0.f));
    const auto b = sys.createTracker(Vector3(20.f, 0.f, 0.f));

    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(a != b);
    CHECK(sys.tracker(a) != nullptr);
    CHECK(sys.tracker(b) != nullptr);
    CHECK_EQ(sys.trackerCount(), size_t(2));
}

TEST_CASE(navsystem_destroyed_tracker_handle_stops_resolving) {
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });

    const auto h = sys.createTracker(Vector3(10.f, 0.f, 0.f));
    sys.destroyTracker(h);

    CHECK(sys.tracker(h) == nullptr);
    CHECK_EQ(sys.trackerCount(), size_t(0));
    // Повторный destroy — молчаливый no-op, как и весь остальной класс на неизвестный id.
    sys.destroyTracker(h);
    CHECK_EQ(sys.trackerCount(), size_t(0));
}

TEST_CASE(navsystem_handles_are_never_reused_after_destroy) {
    // Переиспользование хендла воспроизвело бы ровно тот класс ошибки, ради ухода от
    // которого адрес Lua-таблицы и заменён на число: мёртвый трекер, отвечающий
    // состоянием живого.
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });

    const auto first = sys.createTracker(Vector3(10.f, 0.f, 0.f));
    sys.destroyTracker(first);
    const auto second = sys.createTracker(Vector3(10.f, 0.f, 0.f));

    CHECK(second != first);
    CHECK(sys.tracker(first) == nullptr);
    CHECK(sys.tracker(second) != nullptr);
}

TEST_CASE(navsystem_reset_drops_every_tracker) {
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });

    const auto h = sys.createTracker(Vector3(10.f, 0.f, 0.f));
    sys.reset();

    CHECK_EQ(sys.trackerCount(), size_t(0));
    CHECK(sys.tracker(h) == nullptr);
}

TEST_CASE(navsystem_reset_does_not_reset_the_handle_counter) {
    // reset() must drop every tracker WITHOUT rewinding nextTrackerHandle_: if it did, the very
    // next createTracker() after a reset would hand out a handle equal to one issued before the
    // reset, and any Lua table still holding that stale handle in `_handle` would silently start
    // resolving to the new, unrelated tracker. Rooms are re-set after reset() because reset()
    // also clears the field, and createTracker's room resolve needs at least one room to avoid
    // the off-mesh snap path being the only branch exercised by this test.
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });

    const auto beforeReset = sys.createTracker(Vector3(10.f, 0.f, 0.f));
    sys.reset();
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });
    const auto afterReset = sys.createTracker(Vector3(10.f, 0.f, 0.f));

    CHECK(afterReset != beforeReset);
    CHECK(sys.tracker(beforeReset) == nullptr);
    CHECK(sys.tracker(afterReset) != nullptr);
}

TEST_CASE(navsystem_links_mirror_into_the_field_on_every_change) {
    // Набор линков живёт в NavigationSystem, а NavField получает его зеркалом на каждом
    // upsert/remove — иначе room-graph поиск не видит линк, который Lua уже добавил.
    NavigationSystem sys;
    sys.field().setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 2, 0.f, 0.f, 0.f, 0.f},
    });

    // Дверей нет: без линка маршрута между комнатами не существует.
    world::navigation::NavPathQuery q;
    q.from = Vector3(-50, 0, 0);
    q.to = Vector3(50, 0, 0);
    CHECK(!sys.field().findDetailedPath(q).has_value());

    NavigationSystem::LinkRecord rec;
    rec.startPos = Vector3(-10.f, 0.f, 0.f);
    rec.endPos = Vector3(10.f, 0.f, 0.f);
    rec.access = 4;
    sys.upsertLink(77, rec);

    CHECK(sys.hasLink(77));
    CHECK(sys.link(77) != nullptr);
    CHECK(sys.field().findDetailedPath(q).has_value());

    // Маска доехала до поля: требование бита, которого у линка нет, режет маршрут.
    world::navigation::NavPathQuery blocked = q;
    blocked.accessRequired = 2;
    CHECK(!sys.field().findDetailedPath(blocked).has_value());

    sys.removeLink(77);
    CHECK(!sys.hasLink(77));
    CHECK(sys.link(77) == nullptr);
    CHECK(!sys.field().findDetailedPath(q).has_value());
}

TEST_CASE(navsystem_refresh_covers_pulls_from_the_injected_provider) {
    // Источник кандидатов инжектится, а не читается из World: иначе NavigationSystem
    // пришлось бы знать про своего владельца, и слой снова стал бы нетестируемым.
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });
    sys.field().upsertSegment(world::navigation::NavSegment{ 1, Vector3(0.f, 0.f, 0.f) });

    int calls = 0;
    sys.setCoverCandidateProvider([&calls]() {
        ++calls;
        // id перезаписывается registerCover, но инициализируем явно: у CoverSlot::id
        // нет значения по умолчанию.
        world::navigation::CoverSlot slot{};
        slot.id = 0;
        slot.position = Vector3(10.f, 0.f, 0.f);
        slot.direction = Vector3(1.f, 0.f, 0.f);
        slot.segment = 1;
        return std::vector<world::navigation::CoverSlot>{slot};
    });

    sys.refreshCovers();
    CHECK_EQ(calls, 1);

    world::navigation::CoverQuery q;
    q.position = Vector3(0.f, 0.f, 0.f);
    const auto found = sys.covers().findCover(q);
    CHECK(found.has_value());

    CHECK_EQ(sys.covers().coverCount(), size_t(1));

    // Повторный refresh ПОСЛЕ границы кадра перезаливает поле, а не дополняет его.
    // Раньше эта проверка смотрела только на findCover().has_value(), что одинаково верно
    // и при перезаливе, и при дописывании — считаем кандидатов напрямую.
    sys.update();
    sys.refreshCovers();
    CHECK_EQ(calls, 2);
    CHECK_EQ(sys.covers().coverCount(), size_t(1));
    CHECK(sys.covers().findCover(q).has_value());
}

TEST_CASE(navsystem_cover_candidates_rebuild_at_most_once_per_frame) {
    // Провайдер обходит ВСЕХ юнитов мира и резолвит сегмент каждого кандидата, а
    // find_cover зовётся каждым копом по нескольку раз в секунду. Перестроение на каждый
    // запрос делало это O(юниты x комнаты) на запрос; теперь кадр перестраивает один раз,
    // а остальные запросы в том же кадре читают готовое поле.
    NavigationSystem sys;
    sys.field().setRooms({ NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f} });
    sys.field().upsertSegment(world::navigation::NavSegment{ 1, Vector3(0.f, 0.f, 0.f) });

    int calls = 0;
    sys.setCoverCandidateProvider([&calls]() {
        ++calls;
        world::navigation::CoverSlot slot{};
        slot.id = 0;
        slot.position = Vector3(10.f, 0.f, 0.f);
        slot.direction = Vector3(1.f, 0.f, 0.f);
        slot.segment = 1;
        return std::vector<world::navigation::CoverSlot>{slot};
    });

    sys.refreshCovers();
    sys.refreshCovers();
    sys.refreshCovers();
    CHECK_EQ(calls, 1);   // три запроса укрытия в одном кадре -> одно перестроение

    sys.update();         // движок закрыл кадр
    sys.refreshCovers();
    CHECK_EQ(calls, 2);   // новый кадр -> перестроили заново
}

TEST_CASE(navsystem_reset_forces_the_next_cover_refresh) {
    // Смена уровня меняет весь набор юнитов. Если сброс не пометит кеш грязным, первый
    // find_cover на новом уровне ответит укрытиями предыдущего.
    NavigationSystem sys;
    int calls = 0;
    sys.setCoverCandidateProvider([&calls]() {
        ++calls;
        return std::vector<world::navigation::CoverSlot>{};
    });

    sys.refreshCovers();
    CHECK_EQ(calls, 1);
    sys.refreshCovers();
    CHECK_EQ(calls, 1);   // тот же кадр, кеш ещё чист

    sys.reset();
    sys.refreshCovers();
    CHECK_EQ(calls, 2);   // сброс обязан заставить перестроить
}

TEST_CASE(navsystem_refresh_covers_without_a_provider_is_a_noop) {
    NavigationSystem sys;
    sys.refreshCovers();   // не должно падать
    world::navigation::CoverQuery q;
    q.position = Vector3(0.f, 0.f, 0.f);
    CHECK(!sys.covers().findCover(q).has_value());
}
