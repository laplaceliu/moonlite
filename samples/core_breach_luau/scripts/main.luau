-- Core Breach (Luau edition): four zones, pooled drones, auto-fire, gates and a boss.
-- Every line of gameplay lives here and in scripts/game/*.luau; the engine only provides
-- the generic bindings (entities, transforms, particles, lights, audio, UI, scheduler).
local arena = require("game/arena")
local batch = require("game/batch")
local bullets = require("game/bullets")
local enemies = require("game/enemies")
local fx = require("game/fx")
local hud = require("game/hud")
local player = require("game/player")
local state = require("game/state")
local zones = require("game/zones")

local M = {}

function M.on_init()
    state.autoplay = moonlite.dev_flag("autoplay") == "1"

    moonlite.set_clear_color(0.02, 0.03, 0.05, 1.0)
    moonlite.set_dir_light(0.3, -1.0, 0.2, 1.0, 0.96, 0.9, 1.6)
    moonlite.set_post_fx(1.15, 0.45, 0.0, 0.75)

    arena.load()
    player.init()
    enemies.init()
    bullets.init()
    zones.enter(1)
    state.started = true

    moonlite.task(function()
        moonlite.wait(0.5)
        hud.banner("CORE BREACH", 2.5)
        moonlite.play_tone(state.player.x, state.player.y, state.player.z, 330.0, 0.8, 0.6)
    end)
end

function M.on_update(dt)
    if not state.started then
        return
    end
    state.time += dt

    batch.begin()
    player.update(dt)
    enemies.update(dt)
    bullets.update(dt)
    batch.commit()

    zones.update(dt)
    fx.update(dt)
    hud.update(dt)
    hud.draw()
end

return M
