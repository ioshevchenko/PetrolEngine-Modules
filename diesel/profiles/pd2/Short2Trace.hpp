#pragma once

namespace diesel {
    inline constexpr char short2Trace[] = R"lua(
        local setup = rawget(_G, "GameSetup")
        local level_id = (Global.game_settings or {}).level_id or (Global.level_data or {}).level_id
        if not setup or level_id ~= "short2_stage2b" then return end

        local elements = {
            [101411] = true, [102266] = true, [102079] = true, [102013] = true,
            [102070] = true, [102252] = true, [102012] = true, [102253] = true,
            [102349] = true, [101745] = true, [101595] = true, [101945] = true,
            [102232] = true, [102459] = true, [101613] = true, [101615] = true,
            [101631] = true, [101597] = true, [101844] = true, [101845] = true,
            [101880] = true, [102014] = true, [101956] = true
        }
        local watched = {}
        local installed = {}
        local hook_errors = {}
        local next_sample = 0
        local motion_history = {}
        local next_fall_log = 0

        local function log(event, ...)
            local parts = {"[short2]", string.format("%.3f", TimerManager:game():time()), event}
            for i = 1, select("#", ...) do
                parts[#parts + 1] = tostring(select(i, ...))
            end
            print(table.concat(parts, " "))
            local streams = rawget(_G, "io")
            if streams and streams.stdout then streams.stdout:flush() end
        end

        local function observe(name, fn, ...)
            local ok, err = pcall(fn, ...)
            if not ok and not hook_errors[name] then
                hook_errors[name] = true
                log("TRACE_ERROR", name, err)
            end
        end

        local function call(object, method, ...)
            if object and type(object[method]) == "function" then
                return object[method](object, ...)
            end
        end

        local function key(unit)
            if unit and alive(unit) then return unit:key() end
            return "-"
        end

        local function watch_element(element)
            local invoke = element.on_executed
            element.on_executed = function(self, instigator, ...)
                observe("element", function()
                    log("ELEMENT", self._id, self._editor_name, "enabled", self._values.enabled,
                        "remaining", self._values.trigger_times, "unit", key(instigator),
                        "pos", instigator and alive(instigator) and instigator:position())
                end)
                return invoke(self, instigator, ...)
            end

            local toggle = element.set_enabled
            element.set_enabled = function(self, enabled, ...)
                if self._values.enabled ~= enabled then
                    observe("enable", log, "ENABLE", self._id, self._editor_name, enabled)
                end
                return toggle(self, enabled, ...)
            end

            local dispatch = element.execute_on_executed
            element.execute_on_executed = function(self, args)
                observe("edges", function()
                    for _, edge in ipairs(self._values.on_executed or {}) do
                        if elements[edge.id] and (not args.alternative or not edge.alternative
                            or args.alternative == edge.alternative) then
                            log("EDGE", self._id, edge.id, "delay", edge.delay, "unit", key(args.instigator))
                        end
                    end
                end)
                return dispatch(self, args)
            end

            local delayed = element._clbk_on_execute_element
            if delayed then
                element._clbk_on_execute_element = function(self, data)
                    observe("delayed", function()
                        log("DELAYED", self._id, self._editor_name, "unit", key(data[1]))
                    end)
                    return delayed(self, data)
                end
            end
        end

        local function snapshot()
            local player = managers.player:player_unit()
            local pos = player and alive(player) and player:position()
            local camera = player and alive(player) and call(player, "camera")
            local rotation = call(camera, "rotation")
            local ai = managers.groupai:state()
            local assault = ai._task_data and ai._task_data.assault
            log("PLAYER", pos, "forward", rotation and rotation:y(), "assault", assault and assault.phase)

            for id, data in pairs(ai:all_AI_criminals()) do
                local unit = data.unit
                if alive(unit) then
                    log("TEAM_AI", id, "pos", unit:position(), "status", data.status,
                        "downed", call(unit:movement(), "downed"))
                end
            end

            for id, unit in pairs(watched) do
                if alive(unit) then
                    local brain = unit:brain()
                    local objective = call(brain, "objective")
                    local base = unit:base()
                    local data = ai._police and ai._police[id]
                    local group = data and data.group
                    log("SPAWN_STATE", id, "kind", base and base._tweak_table, "pos", unit:position(),
                        "slot0", call(unit, "in_slot", 0), "enabled", call(unit, "enabled"),
                        "visible", call(unit, "visible"), "lod", call(base, "visibility_state"),
                        "active", call(brain, "is_active"),
                        "logic", brain and (brain._current_logic_name or brain._logic_name),
                        "objective", objective and objective.type,
                        "nav_seg", objective and objective.nav_seg,
                        "group_objective", group and group.objective and group.objective.type)
                else
                    log("GONE", id)
                    watched[id] = nil
                end
            end
        end

        local function sample_motion(t, phase)
            local player = managers.player:player_unit()
            if not player or not alive(player) then
                motion_history = {}
                return
            end
            local id = player:key()
            local previous = motion_history[#motion_history]
            if previous and previous.id ~= id then
                motion_history = {}
                previous = nil
            end
            local pos = player:position()
            local mover = call(player, "mover")
            local state = call(player:movement(), "current_state")
            local sample = {
                id = id, time = t, phase = phase, pos = pos, z = pos.z,
                mover = call(mover, "position"), velocity = call(mover, "velocity"),
                standing = call(mover, "standing"), ground = state and state._gnd_ray and true or false
            }
            motion_history[#motion_history + 1] = sample
            if #motion_history > 16 then table.remove(motion_history, 1) end
            if previous and t >= next_fall_log
                and (sample.z - previous.z < -80 or (previous.z >= -120 and sample.z < -120)) then
                next_fall_log = t + 2
                for _, frame in ipairs(motion_history) do
                    log("FALL_FRAME", frame.time, frame.phase, "unit", frame.id,
                        "pos", frame.pos, "mover_pos", frame.mover, "vel", frame.velocity,
                        "standing", frame.standing, "ground_ray", frame.ground)
                end
            end
        end

        local spawner = rawget(_G, "ElementSpawnEnemyDummy")
        local team_damage = rawget(_G, "TeamAIDamage")
        local besiege = rawget(_G, "GroupAIStateBesiege")
        local enemy = rawget(_G, "EnemyManager")
        local function hook_class(class, name, before)
            if not class or installed[name] or type(class[name]) ~= "function" then return end
            local original = class[name]
            class[name] = function(self, ...)
                observe(name, before, self, ...)
                return original(self, ...)
            end
            installed[name] = true
        end

        local function install()
            for id in pairs(elements) do
                local element = managers.mission:get_element_by_id(id)
                if element and installed[id] ~= element then
                    watch_element(element)
                    installed[id] = element
                end
            end

            spawner = spawner or rawget(_G, "ElementSpawnEnemyDummy")
            if spawner and not installed.produce then
                local produce = spawner.produce
                spawner.produce = function(self, ...)
                    local unit = produce(self, ...)
                    if self._id == 101591 or self._id == 101956 then
                        observe("produce", function()
                            if unit and alive(unit) then
                                local id = unit:key()
                                watched[id] = unit
                                log("SPAWN", self._id, id, unit:name(), unit:base()._tweak_table, unit:position())
                            else
                                log("SPAWN_EMPTY", self._id)
                            end
                        end)
                    end
                    return unit
                end
                installed.produce = true
            end

            team_damage = team_damage or rawget(_G, "TeamAIDamage")
            besiege = besiege or rawget(_G, "GroupAIStateBesiege")
            enemy = enemy or rawget(_G, "EnemyManager")
            hook_class(team_damage, "force_bleedout", function(self)
                log("BLEEDOUT", key(self._unit), "was_down", self._bleed_out, "pos", self._unit:position())
            end)
            hook_class(besiege, "_spawn_in_group", function(self, group, kind)
                local id = group and group.mission_element and group.mission_element._id
                if id == 101582 then log("GROUP", id, kind) end
            end)
            hook_class(besiege, "_assign_group_to_retire", function(self, group)
                for id in pairs(group.units or {}) do
                    if watched[id] then log("RETIRE", id) end
                end
            end)
            hook_class(enemy, "on_enemy_unregistered", function(self, unit)
                local id = unit and alive(unit) and unit:key()
                if watched[id] then log("UNREGISTER", id) end
            end)
            hook_class(rawget(_G, "PlayerMovement"), "warp_to", function(self, pos)
                log("PLAYER_WARP", key(self._unit), "from", self._unit:position(), "to", pos)
            end)
        end

        local update = setup.update
        setup.update = function(self, t, dt)
            observe("install", install)
            observe("motion", sample_motion, t, "before_lua")
            local result = update(self, t, dt)
            observe("motion", sample_motion, t, "after_lua")
            if t >= next_sample then
                next_sample = t + 1
                observe("snapshot", snapshot)
            end
            return result
        end
        log("TRACE_READY", level_id)
    )lua";
}
