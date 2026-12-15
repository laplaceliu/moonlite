-- Relay Arena (MoonLite store launch sample): pure-Luau arcade relay game.
-- Chase the glowing relay orb, score 8 relays before the timer expires while dodging
-- hunter drones. Supports single player, autoplay bot and LAN/WebSocket multiplayer
-- (moonlite.net_host / net_host_ws / net_join) plus Host Protocol v1 store capabilities.
local M = {}

local TARGET_RELAYS = 8
local ROUND_SECONDS = 75.0
local PLAYER_SPEED = 5.0
local DRONE_SPEED = 1.9

-- Safe deterministic goal node ring around the arena.
local NODES = {
    {  3.0,  0.8,   0.0 },
    {  4.2,  0.8,   4.2 },
    {  0.0,  0.8,   6.0 },
    { -4.2,  0.8,   4.2 },
    { -6.0,  0.8,   0.0 },
    { -4.2,  0.8,  -4.2 },
    {  0.0,  0.8,  -6.0 },
    {  4.2,  0.8,  -4.2 },
}

local player = nil
local orb = nil
local drones = {}
local net_entities = {}
local net_role = nil
local net_port = 0
local local_id = 0
local node_index = 1
local ox, oz = 3.0, 0.0
local px, pz = 0.0, 0.0
local vx, vz = 0.0, 0.0
local hp = 3
local max_hp = 3
local time_left = ROUND_SECONDS
local relay_cd = 0.0
local hurt_cd = 0.0
local flash_ttl = 0.0
local flash_x, flash_y, flash_z = 0.0, 1.0, 0.0
local ended = false
local victory = false
local subtitle = "Collect 8 relay pulses before the timer expires"
local prev_pressed = 0
local drones_active = 2

local function try_capability(name, fn)
    if moonlite.has_capability(name) and moonlite[name] ~= nil then
        pcall(fn)
    end
end

local function spawn_box(x, y, z, sx, sy, sz, r, g, b, roughness, metallic, er, eg, eb)
    local e = moonlite.spawn()
    moonlite.add_transform(e, vector.create(x, y, z))
    moonlite.add_mesh_renderer(e, 1, 1)
    moonlite.add_material(e, r, g, b, roughness, metallic, er, eg, eb, 1.0)
    return { entity = e, sx = sx, sy = sy, sz = sz, scaled = false }
end

local function ensure_scale(obj)
    if not obj or obj.scaled then return end
    if pcall(moonlite.set_scale, obj.entity, obj.sx, obj.sy, obj.sz) then
        obj.scaled = true
    end
end

local function spawn_drone(x, z, idx)
    local d = spawn_box(x, 1.2, z, 0.75, 0.75, 0.75, 0.95, 0.22, 0.28, 0.3, 0.5, 0.9, 0.15, 0.2)
    d.x, d.z = x, z
    d.phase = idx * 1.7
    drones[#drones + 1] = d
    return d
end

local function seat_drones()
    for i = #drones + 1, drones_active do
        local angle = (i * 2.399963)
        spawn_drone(math.cos(angle) * 15.0, math.sin(angle) * 15.0, i)
    end
end

local function place_orb(index)
    local n = NODES[index]
    ox, oz = n[1], n[3]
    if orb then
        moonlite.set_position(orb.entity, vector.create(ox, 0.95, oz))
    end
end

local function register_light_flash(x, y, z, ttl, r, g, b, intensity)
    flash_ttl = ttl
    flash_x, flash_y, flash_z = x, y, z
    moonlite.submit_light(x, y, z, 14.0, r, g, b, intensity)
end

local function setup_network()
    local ws_host_flag = moonlite.dev_flag("net_ws_host")
    local host_flag = moonlite.dev_flag("net_host")
    local join_flag = moonlite.dev_flag("net_join")
    if ws_host_flag ~= nil then
        local bound = moonlite.net_host_ws(tonumber(ws_host_flag) or 9456)
        if bound > 0 then
            net_role = "host"
            net_port = bound
            moonlite.log(string.format("[relay] hosting WebSocket on port %d", bound))
        end
    elseif host_flag ~= nil then
        local bound = moonlite.net_host(tonumber(host_flag) or 9455)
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

local function reset_round()
    hp = max_hp
    time_left = ROUND_SECONDS
    relay_cd = 0.0
    hurt_cd = 0.0
    ended = false
    victory = false
    node_index = 1
    px, pz = 0.0, 0.0
    vx, vz = 0.0, 0.0
    subtitle = "Collect 8 relay pulses before the timer expires"
    for i = 1, #drones do
        drones[i].x = math.cos(i * 2.399963) * 15.0
        drones[i].z = math.sin(i * 2.399963) * 15.0
        if drones[i].entity then
            moonlite.set_position(drones[i].entity, vector.create(drones[i].x, 1.2, drones[i].z))
        end
    end
    place_orb(1)
end

local function update_remote_players()
    if net_role == nil then return 0 end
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
                moonlite.add_material(ent, 1.0, 0.35, 0.30, 0.35, 0.4, 0.9, 0.25, 0.15, 1.0)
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
    persistent.relay_best = persistent.relay_best or 0
    local_id = 0
    net_role = nil
    net_port = 0
    net_entities = {}
    drones = {}

    moonlite.set_clear_color(0.015, 0.025, 0.05, 1.0)
    moonlite.set_dir_light(0.35, -1.0, 0.25, 0.55, 0.70, 0.95, 1.25)
    moonlite.set_post_fx(1.18, 0.55, 0.15, 0.85)

    moonlite.load_scene("scenes/arena.scene")

    player = spawn_box(px, 0.8, pz, 0.9, 0.9, 0.9, 0.18, 0.78, 1.0, 0.28, 0.55, 0.05, 0.55, 0.90)
    orb = spawn_box(ox, 0.95, oz, 0.7, 0.7, 0.7, 1.0, 0.62, 0.16, 0.25, 0.20, 1.0, 0.50, 0.12)
    seat_drones()
    setup_network()

    try_capability("cloud_save", function()
        moonlite.cloud_save.write("relay_slot", "start")
    end)
    try_capability("multiplayer", function()
        moonlite.multiplayer.send("hello", "relay_arena")
    end)

    moonlite.task(function()
        moonlite.wait(0.4)
        moonlite.emit_particles(0.0, 1.2, 0.0, 48, 0.25, 0.75, 1.0, 1.5, 5.0, 0.2, 0.9)
        moonlite.play_tone(0.0, 1.0, 0.0, 330.0, 0.35, 0.45)
    end)
end

function M.on_update(dt)
    persistent.relay_ticks += 1
    local tick = persistent.relay_ticks

    -- Animate relay orb.
    local bob = math.sin(tick * 0.08) * 0.18
    if orb then
        moonlite.set_position(orb.entity, vector.create(ox, 0.95 + bob, oz))
        moonlite.set_rotation(orb.entity, 0.0, math.sin(tick * 0.03) * 0.5, 0.0, math.cos(tick * 0.03) * 0.5)
    end

    local input, available = moonlite.input()
    local mx, mz = 0.0, 0.0
    local pressed = available and input.pressed or 0
    if ended then
        if pressed ~= 0 then
            reset_round()
        end
        if net_role == "client" and moonlite.net_connected() then
            moonlite.net_send_input(0.0, 0.0)
        end
        -- Keep rendering HUD & environment while showing result overlay.
        mx, mz = 0.0, 0.0
    elseif moonlite.dev_flag("autoplay") == "1" then
        local dx, dz = ox - px, oz - pz
        local dist = math.sqrt(dx * dx + dz * dz)
        if dist > 0.01 then
            mx, mz = dx / dist, dz / dist
        end
        -- Simple avoidance vector from nearest drone.
        for i = 1, #drones do
            local d = drones[i]
            local ddx, ddz = px - d.x, pz - d.z
            local d2 = ddx * ddx + ddz * ddz
            if d2 < 9.0 and d2 > 0.001 then
                local inv = 1.0 / math.sqrt(d2)
                mx = mx + ddx * inv * 1.2
                mz = mz + ddz * inv * 1.2
            end
        end
        local ml = math.sqrt(mx * mx + mz * mz)
        if ml > 0.01 then mx, mz = mx / ml, mz / ml end
    elseif available then
        mx, mz = input.move_x, input.move_y
    end

    -- Smooth velocity for better feel.
    vx = vx + (mx * PLAYER_SPEED - vx) * math.min(1.0, dt * 12.0)
    vz = vz + (mz * PLAYER_SPEED - vz) * math.min(1.0, dt * 12.0)

    if not ended then
        px = px + vx * dt
        pz = pz + vz * dt
        local r = math.sqrt(px * px + pz * pz)
        if r > 19.0 then
            px, pz = px / r * 19.0, pz / r * 19.0
        end
        if player then moonlite.set_position(player.entity, vector.create(px, 0.8 + math.sin(tick * 0.12) * 0.05, pz)) end

        if net_role == "client" and moonlite.net_connected() then
            moonlite.net_send_input(mx, mz)
        end

        -- Relay collection.
        relay_cd = math.max(0.0, relay_cd - dt)
        local ddx, ddz = ox - px, oz - pz
        if relay_cd <= 0.0 and ddx * ddx + ddz * ddz < 1.2 then
            persistent.relay_goal += 1
            relay_cd = 0.35
            if persistent.relay_goal > persistent.relay_best then
                persistent.relay_best = persistent.relay_goal
            end
            moonlite.emit_particles(ox, 1.0, oz, 72, 0.25, 0.85, 1.0, 2.0, 8.0, 0.22, 1.0)
            moonlite.play_tone(ox, 1.0, oz, 520.0 + persistent.relay_goal * 40.0, 0.22, 0.65)
            register_light_flash(ox, 1.2, oz, 0.35, 0.25, 0.85, 1.0, 7.0)
            node_index = (node_index % #NODES) + 1
            place_orb(node_index)
            try_capability("leaderboard", function()
                moonlite.leaderboard.submit("relay_arena", persistent.relay_goal)
            end)
            try_capability("cloud_save", function()
                moonlite.cloud_save.write("relay_slot", string.format("goal:%d", persistent.relay_goal))
            end)
            try_capability("multiplayer", function()
                moonlite.multiplayer.send("state", string.format("relays:%d", persistent.relay_goal))
            end)
            if persistent.relay_goal % 2 == 0 and drones_active < 5 then
                drones_active += 1
                seat_drones()
                subtitle = "Hunter drones reinforced!"
            end
            if persistent.relay_goal >= TARGET_RELAYS then
                ended = true
                victory = true
                subtitle = string.format("ALL RELAYS STABILIZED - BEST %d", persistent.relay_best)
                moonlite.emit_particles(px, 1.4, pz, 160, 1.0, 0.78, 0.25, 2.0, 12.0, 0.25, 1.5)
                moonlite.play_tone(px, 1.2, pz, 660.0, 0.8, 0.7)
            end
        end

        -- Drones.
        hurt_cd = math.max(0.0, hurt_cd - dt)
        for i = 1, #drones do
            local d = drones[i]
            ensure_scale(d)
            local dx, dz = px - d.x, pz - d.z
            local dist = math.sqrt(dx * dx + dz * dz)
            if dist > 0.01 then
                local step = DRONE_SPEED * dt
                d.x = d.x + dx / dist * step
                d.z = d.z + dz / dist * step
            end
            -- Hover around the core using a gentle tangential strafe.
            local tx, tz = -dz, dx
            if dist > 0.01 then
                d.x = d.x + tx / dist * math.sin(tick * 0.07 + d.phase) * 0.35 * dt
                d.z = d.z + tz / dist * math.sin(tick * 0.07 + d.phase) * 0.35 * dt
            end
            if d.entity then
                moonlite.set_position(d.entity, vector.create(d.x, 1.2 + math.sin(tick * 0.1 + d.phase) * 0.12, d.z))
                moonlite.set_rotation(d.entity, 0.0, math.sin(tick * 0.06 + d.phase) * 0.4, 0.0, math.cos(tick * 0.06 + d.phase) * 0.4)
            end
            if dist < 1.0 and hurt_cd <= 0.0 then
                hp -= 1
                hurt_cd = 1.1
                moonlite.emit_particles(px, 1.0, pz, 36, 1.0, 0.22, 0.25, 1.5, 6.0, 0.2, 0.8)
                moonlite.play_tone(px, 1.0, pz, 150.0, 0.3, 0.6)
                register_light_flash(px, 1.2, pz, 0.3, 1.0, 0.2, 0.2, 6.0)
                subtitle = "Hull hit! Keep moving"
                if hp <= 0 then
                    hp = 0
                    ended = true
                    victory = false
                    subtitle = "ARENA POWER LOST - press Fire/Dash to retry"
                    moonlite.emit_particles(px, 1.0, pz, 120, 1.0, 0.25, 0.2, 2.0, 10.0, 0.25, 1.4)
                    moonlite.play_tone(px, 1.0, pz, 110.0, 0.9, 0.75)
                end
            end
        end

        time_left = math.max(0.0, time_left - dt)
        if time_left <= 0.0 and not ended then
            ended = true
            victory = persistent.relay_goal >= TARGET_RELAYS
            subtitle = victory and "TIME UP - TARGET REACHED" or "TIME UP - press Fire/Dash to retry"
        end
    end

    local net_players = update_remote_players()
    if flash_ttl > 0.0 then
        flash_ttl = math.max(0.0, flash_ttl - dt)
        moonlite.submit_light(flash_x, flash_y, flash_z, 16.0, 0.3, 0.85, 1.0,
                              math.max(0.0, flash_ttl * 18.0))
    end

    -- Camera & listener follow the player.
    moonlite.set_camera(px + 8.0, 7.0, pz + 11.0, px, 0.8, pz)
    moonlite.set_listener(px, 0.8, pz, -1.0, 0.0, 0.0)

    -- HUD.
    local w, h = moonlite.viewport()
    moonlite.draw_ui_rect(0, 0, w, 46, 0.015, 0.025, 0.05, 0.72)
    moonlite.draw_ui_rect(0, 46, w, 2, 0.15, 0.62, 0.82, 0.9)
    local net_tag = "SOLO"
    if net_role ~= nil then
        net_tag = string.format("%s:%d P%d", string.upper(net_role), net_port, net_players)
    end
    moonlite.draw_text(14, 20, 1.25, "RELAY ARENA", 0.55, 0.92, 1.0, 1.0)
    moonlite.draw_text(14, 38, 0.95, subtitle, 0.72, 0.82, 0.92, 1.0)
    moonlite.draw_text(w - 330, 20, 1.05,
        string.format("HP %d/%d   RELAYS %d/%d   TIME %02d   %s",
            hp, max_hp, persistent.relay_goal, TARGET_RELAYS, math.ceil(time_left), net_tag),
        0.82, 0.95, 1.0, 1.0)

    if ended then
        local bw, bh = 520, 150
        local bx, by = (w - bw) * 0.5, (h - bh) * 0.5
        moonlite.draw_ui_rect(bx, by, bw, bh, 0.03, 0.05, 0.09, 0.88)
        moonlite.draw_ui_rect(bx, by, bw, 4, victory and 0.25 or 0.9, victory and 0.85 or 0.25, victory and 0.55 or 0.25, 1.0)
        moonlite.draw_text(bx + 26, by + 42, 1.8, victory and "ARENA CLEARED" or "ARENA OFFLINE",
                           victory and 0.4 or 1.0, victory and 1.0 or 0.35, victory and 0.65 or 0.35, 1.0)
        moonlite.draw_text(bx + 26, by + 86, 1.05,
            string.format("RELAYS %d/%d    BEST %d", persistent.relay_goal, TARGET_RELAYS, persistent.relay_best),
            0.85, 0.92, 1.0, 1.0)
        moonlite.draw_text(bx + 26, by + 116, 0.9, "FIRE / DASH to play again", 0.68, 0.82, 0.95, 1.0)
    end
end

return M
