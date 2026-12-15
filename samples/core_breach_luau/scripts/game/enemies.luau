-- Drone pool: steering, contact damage and death effects.
local batch = require("game/batch")
local config = require("game/config")
local entities = require("game/entities")
local fx = require("game/fx")
local state = require("game/state")

local M = {}

local pool = {}

function M.init()
    for i = 1, config.max_enemies do
        local o = entities.spawn(0.0, -500.0, 0.0, 0.7, 0.7, 0.7,
                                 1.0, 0.25, 0.2, 0.4, 0.2, 1.6, 0.3, 0.2)
        pool[i] = o
    end
end

function M.pool()
    return pool
end

function M.spawn_zone(index)
    local zone = config.zones[index]
    local spawned = 0
    for i = 1, #pool do
        if spawned >= zone.drones then
            break
        end
        local o = pool[i]
        if not o.active then
            spawned += 1
            o.active = true
            o.hp = zone.drone_hp
            o.speed = zone.speed
            o.boss = zone.boss == true
            o.phase = spawned * 0.7
            o.x = (spawned % 2 == 0) and 6.0 or -6.0
            o.y = o.boss and 3.0 or 1.2
            o.z = zone.min_z + 5.0 + (spawned % 4) * 2.0
            if o.boss then
                o.sx, o.sy, o.sz = 3.0, 3.0, 3.0
                o.x, o.z = 0.0, zone.min_z + 14.0
            end
        end
    end
    state.enemies_alive = spawned
end

function M.nearest(x, y, z, max_dist)
    local best, best_d = nil, max_dist
    for i = 1, #pool do
        local o = pool[i]
        if o.active then
            local dx, dy, dz = o.x - x, o.y - y, o.z - z
            local d = math.sqrt(dx * dx + dy * dy + dz * dz)
            if d < best_d then
                best, best_d = o, d
            end
        end
    end
    return best, best_d
end

function M.damage(o, amount)
    if not o.active then
        return
    end
    o.hp -= amount
    if o.hp > 0 then
        return
    end
    local x, y, z, boss = o.x, o.y, o.z, o.boss
    o.active = false
    entities.park(o)
    state.kills += 1
    state.enemies_alive -= 1
    state.score += boss and 1000 or 100
    if boss then
        state.boss_dead = true
    end
    fx.explosion(x, y, z, boss)
end

function M.update(dt)
    local p = state.player
    for i = 1, #pool do
        local o = pool[i]
        if o.active then
            entities.apply_scale(o)
            local dx, dz = p.x - o.x, p.z - o.z
            local d = math.sqrt(dx * dx + dz * dz)
            local reach = o.boss and 4.0 or 1.5
            if d > reach then
                o.x += (dx / d) * o.speed * dt
                o.z += (dz / d) * o.speed * dt
            else
                p.hp -= config.player.contact_dps * dt
            end
            o.phase += dt * 3.0
            batch.add(o.entity, o.x, o.y + math.sin(o.phase) * 0.15, o.z, 0.0, 0.0, 0.0, 1.0)
        else
            batch.add(o.entity, 0.0, -500.0, 0.0, 0.0, 0.0, 0.0, 1.0)
        end
    end
end

return M
