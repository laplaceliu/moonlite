-- Tuning + zone layout (mirrors the C++ core_breach sample's four zones).
local M = {}

M.zones = {
    { name = "Z1: ENTRY HALL", min_z = -24.0, max_z = 6.0, half_w = 13.5, drones = 4, drone_hp = 30, speed = 3.0 },
    { name = "Z2: SWARM CORRIDOR", min_z = -64.0, max_z = -24.0, half_w = 13.5, drones = 8, drone_hp = 20, speed = 4.0 },
    { name = "Z3: BLACKOUT POWER", min_z = -104.0, max_z = -64.0, half_w = 13.5, drones = 6, drone_hp = 45, speed = 3.4 },
    { name = "Z4: CORE BRAIN BOSS", min_z = -148.0, max_z = -104.0, half_w = 20.0, drones = 1, drone_hp = 400, speed = 2.2, boss = true },
}

M.player = {
    speed = 9.0,
    fire_interval = 0.18,
    range = 26.0,
    bullet_speed = 42.0,
    damage = 10,
    contact_dps = 18.0,
}

M.max_enemies = 32
M.max_bullets = 64

return M
