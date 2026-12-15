-- Player: input or autoplay movement, auto-fire at the nearest threat, camera + listener.
local batch = require("game/batch")
local bullets = require("game/bullets")
local config = require("game/config")
local enemies = require("game/enemies")
local entities = require("game/entities")
local fx = require("game/fx")
local state = require("game/state")
local zones = require("game/zones")

local M = {}

local body = nil
local fire_cd = 0.0

function M.init()
    body = entities.spawn(state.player.x, state.player.y, state.player.z, 0.8, 1.6, 0.8,
                          0.15, 0.75, 1.0, 0.3, 0.6, 0.1, 0.9, 1.4)
end

local function clamp(v, lo, hi)
    if v < lo then
        return lo
    end
    if v > hi then
        return hi
    end
    return v
end

function M.update(dt)
    local p = state.player
    local zone = config.zones[state.zone]
    if not zone then
        return
    end
    entities.apply_scale(body)

    local input, available = moonlite.input()
    local mx, mz = 0.0, 0.0
    if available then
        mx, mz = input.move_x, input.move_y
    end

    if state.autoplay then
        local can_pass = (state.zone >= #config.zones) or zones.gate_open()
        local target_z = can_pass and (zone.min_z - 6.0) or (zone.min_z + 6.0)
        mz = (p.z > target_z) and 1.0 or 0.0
        mx = math.sin(state.time * 0.8) * 0.6
    end

    local speed = config.player.speed
    p.x = clamp(p.x + mx * speed * dt, -zone.half_w + 1.0, zone.half_w - 1.0)
    local min_z = (zones.gate_open() or state.zone >= #config.zones) and zone.min_z - 8.0 or zone.min_z + 1.0
    p.z = clamp(p.z - mz * speed * dt, min_z, zone.max_z - 1.0)

    fire_cd -= dt
    if fire_cd <= 0.0 and not state.victory then
        local target, dist = enemies.nearest(p.x, p.y, p.z, config.player.range)
        if target and dist > 0.001 then
            local dx, dy, dz = target.x - p.x, target.y - p.y, target.z - p.z
            if bullets.fire(p.x, p.y, p.z, dx / dist, dy / dist, dz / dist) then
                fx.muzzle(p.x, p.y, p.z)
            end
            fire_cd = config.player.fire_interval
        end
    end

    if p.hp <= 0.0 then
        -- Keep the sample playable: a drained shield restarts the current zone.
        p.hp = 100.0
        p.z = zone.max_z - 2.0
    end

    batch.add(body.entity, p.x, p.y, p.z, 0.0, 0.0, 0.0, 1.0)

    moonlite.set_camera(p.x, p.y + 7.0, p.z + 11.0, p.x, p.y, p.z - 6.0)
    moonlite.set_listener(p.x, p.y, p.z, 0.0, 0.0, -1.0)
end

return M
