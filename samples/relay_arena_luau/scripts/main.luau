-- Relay Arena (MoonLite store launch sample): pure-Luau local/multiplayer arena.
-- Uses engine bindings only: pooled/entity setup, transform commits, particles, audio,
-- HUD UI, optional Host Protocol v1 capabilities and engine LAN/WebTransport netcode.
local M = {}

local player = nil
local orb = nil
local px, pz = 0.0, 0.0
local ox, oz = 2.0, 0.0
local net_role = nil
local net_port = 0
local net_entities = {}
local local_id = 0

local function try_capability(name, fn)
    if moonlite.has_capability(name) and moonlite[name] ~= nil then
        pcall(fn)
    end
end

local function setup_network()
    local host_flag = moonlite.dev_flag("net_host")
    local join_flag = moonlite.dev_flag("net_join")
    if host_flag ~= nil then
        local port = tonumber(host_flag) or 9455
        local bound = moonlite.net_host(port)
        if bound > 0 then
            net_role = "host"
            net_port = bound
            moonlite.log(string.format("[relay] hosting on udp port %d", bound))
        end
    elseif join_flag ~= nil then
        if moonlite.net_join(join_flag) then
            net_role = "client"
            moonlite.log(string.format("[relay] joined %s", tostring(join_flag)))
        end
    end
end

local function update_remote_players()
    if net_role == nil then
        return 0
    end
    local players = moonlite.net_players()
    local count = 0
    for _, p in ipairs(players) do
        count = count + 1
        if net_role == "client" then
            local_id = p.id
        end
        if p.id ~= local_id then
            local ent = net_entities[p.id]
            if ent == nil or not moonlite.is_alive(ent) then
                ent = moonlite.spawn()
                moonlite.add_transform(ent, vector.create(p.x, 0.8, p.z))
                moonlite.add_mesh_renderer(ent, 1, 1)
                moonlite.add_material(ent, 1.0, 0.25, 0.3, 0.3, 0.4, 0.9, 0.2, 0.1, 1.0)
                net_entities[p.id] = ent
            else
                moonlite.set_position(ent, vector.create(p.x, 0.8, p.z))
            end
        end
    end
    return count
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

    setup_network()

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

    if net_role == "client" and moonlite.net_connected() then
        moonlite.net_send_input(mx, mz)
    end
    local net_count = update_remote_players()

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
    local status = "LOCAL"
    if net_role ~= nil then
        status = string.format("%s:%d PLAYERS=%d", string.upper(net_role), net_port, net_count)
    end
    moonlite.draw_text(12, 26, 1.0,
        string.format("RELAY ARENA   T=%d   SCORE=%d   %s", persistent.relay_ticks, persistent.relay_goal, status),
        0.6, 0.95, 1.0, 1.0)
end

return M
