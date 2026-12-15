-- Relay Arena (MoonLite store launch sample): pure-Luau local/multiplayer arena.
-- Uses engine bindings only: pooled/entity setup, transform commits, particles, audio,
-- HUD UI and optional Host Protocol v1 capabilities (cloud save / leaderboard / relay).
local M = {}

local player = nil
local orb = nil
local px, pz = 0.0, 0.0
local ox, oz = 2.0, 0.0

local function try_capability(name, fn)
    if moonlite.has_capability(name) and moonlite[name] ~= nil then
        pcall(fn)
    end
end

function M.on_init()
    persistent.relay_ticks = 0
    persistent.relay_goal = 0

    moonlite.set_clear_color(0.02, 0.03, 0.06, 1.0)
    moonlite.set_dir_light(0.3, -1.0, 0.2, 0.8, 0.9, 1.0, 1.4)
    moonlite.set_post_fx(1.12, 0.5, 0.0, 0.8)

    player = moonlite.spawn()
    moonlite.add_transform(player, vector.create(px, 0.8, pz))
    moonlite.add_mesh_renderer(player, 1, 1)
    moonlite.add_material(player, 0.2, 0.8, 1.0, 0.3, 0.6, 0.1, 0.9, 1.4, 1.0)

    orb = moonlite.spawn()
    moonlite.add_transform(orb, vector.create(ox, 0.8, oz))
    moonlite.add_mesh_renderer(orb, 1, 1)
    moonlite.add_material(orb, 1.0, 0.55, 0.15, 0.4, 0.2, 1.0, 0.5, 0.1, 1.0)

    try_capability("cloud_save", function()
        moonlite.cloud_save.write("relay_slot", "start")
    end)
    try_capability("multiplayer", function()
        moonlite.multiplayer.send("hello", "relay_arena")
    end)
end

function M.on_update(dt)
    persistent.relay_ticks += 1
    local t = persistent.relay_ticks
    ox = math.cos(t * 0.01) * 2.0
    oz = math.sin(t * 0.01) * 2.0
    moonlite.set_position(orb, vector.create(ox, 0.8, oz))

    local input, available = moonlite.input()
    local mx, mz = 0.0, 0.0
    if moonlite.dev_flag("autoplay") == "1" then
        local dx, dz = ox - px, oz - pz
        local dist = math.sqrt(dx * dx + dz * dz)
        if dist > 0.01 then
            mx, mz = dx / dist, dz / dist
        end
    elseif available then
        mx, mz = input.move_x, input.move_y
    end

    px = px + mx * 4.0 * dt
    pz = pz + mz * 4.0 * dt
    moonlite.set_position(player, vector.create(px, 0.8, pz))

    local dx, dz = ox - px, oz - pz
    if dx * dx + dz * dz < 0.6 then
        persistent.relay_goal += 1
        moonlite.emit_particles(ox, 0.8, oz, 64, 0.2, 0.9, 1.0, 2.0, 7.0, 0.25, 1.0)
        moonlite.play_tone(ox, 0.8, oz, 520.0, 0.2, 0.6)
        try_capability("leaderboard", function()
            moonlite.leaderboard.submit("relay_arena", persistent.relay_goal)
        end)
        try_capability("multiplayer", function()
            moonlite.multiplayer.send("state", string.format("goal:%d", persistent.relay_goal))
        end)
        try_capability("cloud_save", function()
            moonlite.cloud_save.write("relay_slot", string.format("goal:%d", persistent.relay_goal))
        end)
    end

    moonlite.set_camera(px + 6.0, 4.5, pz + 8.0, px, 0.8, pz)
    moonlite.set_listener(px, 0.8, pz, -1.0, 0.0, 0.0)

    local w = moonlite.viewport()
    moonlite.draw_ui_rect(0, 0, w, 40, 0.0, 0.0, 0.0, 0.5)
    moonlite.draw_text(12, 26, 1.0,
        string.format("RELAY ARENA   T=%d   SCORE=%d", persistent.relay_ticks, persistent.relay_goal),
        0.6, 0.95, 1.0, 1.0)
end

return M
