-- Pooled projectiles (replaces the C++ sample's GPU bullet-hell system).
local batch = require("game/batch")
local config = require("game/config")
local entities = require("game/entities")
local enemies = require("game/enemies")
local state = require("game/state")

local M = {}

local pool = {}
local next_index = 1

function M.init()
    for i = 1, config.max_bullets do
        local o = entities.spawn(0.0, -500.0, 0.0, 0.18, 0.18, 0.6,
                                 1.0, 0.9, 0.3, 0.2, 0.0, 3.0, 2.4, 0.6)
        o.dx, o.dy, o.dz = 0.0, 0.0, -1.0
        o.ttl = 0.0
        pool[i] = o
    end
end

function M.fire(x, y, z, dx, dy, dz)
    for _ = 1, config.max_bullets do
        local o = pool[next_index]
        next_index = (next_index % config.max_bullets) + 1
        if not o.active then
            o.active = true
            o.x, o.y, o.z = x, y, z
            o.dx, o.dy, o.dz = dx, dy, dz
            o.ttl = 1.2
            return o
        end
    end
    return nil
end

function M.update(dt)
    local targets = enemies.pool()
    for i = 1, #pool do
        local o = pool[i]
        if o.active then
            entities.apply_scale(o)
            o.ttl -= dt
            o.x += o.dx * config.player.bullet_speed * dt
            o.y += o.dy * config.player.bullet_speed * dt
            o.z += o.dz * config.player.bullet_speed * dt

            local hit = false
            for j = 1, #targets do
                local t = targets[j]
                if t.active then
                    local dx, dy, dz = t.x - o.x, t.y - o.y, t.z - o.z
                    local radius = t.boss and 2.4 or 0.9
                    if (dx * dx + dy * dy + dz * dz) < radius * radius then
                        enemies.damage(t, config.player.damage)
                        hit = true
                        break
                    end
                end
            end

            if hit or o.ttl <= 0.0 then
                o.active = false
                entities.park(o)
            end
            batch.add(o.entity, o.x, o.y, o.z, 0.0, 0.0, 0.0, 1.0)
        else
            batch.add(o.entity, 0.0, -500.0, 0.0, 0.0, 0.0, 0.0, 1.0)
        end
    end
end

return M
