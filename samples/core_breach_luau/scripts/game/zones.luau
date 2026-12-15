-- Zone progression: clear the drones, open the gate, walk through, repeat; the last zone is the boss.
local config = require("game/config")
local enemies = require("game/enemies")
local fx = require("game/fx")
local gate = require("game/gate")
local hud = require("game/hud")
local state = require("game/state")

local M = {}

function M.enter(index)
    state.zone = index
    state.zone_timer = 0.0
    enemies.spawn_zone(index)
    hud.banner(config.zones[index].name, 3.0)
end

function M.gate_open()
    return state.gates[state.zone] == true
end

function M.update(dt)
    if state.victory or state.zone == 0 then
        return
    end
    state.zone_timer += dt

    if state.enemies_alive > 0 then
        return
    end

    if state.zone >= #config.zones then
        state.victory = true
        hud.banner("CORE BREACHED!", 10.0)
        moonlite.task(function()
            moonlite.wait(0.5)
            moonlite.play_tone(state.player.x, state.player.y, state.player.z, 660.0, 1.5, 0.9)
        end)
        return
    end

    if not state.gates[state.zone] then
        state.gates[state.zone] = true
        local z = config.zones[state.zone].min_z
        if gate.open(z) then
            fx.gate_open(0.0, 2.0, z)
        end
        hud.banner("GATE OPEN", 2.0)
    end

    -- The player crossed the open gate: start the next zone.
    if state.player.z < config.zones[state.zone].min_z - 1.0 then
        M.enter(state.zone + 1)
    end
end

return M
