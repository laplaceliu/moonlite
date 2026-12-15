-- Shared game state for the Core Breach Luau sample.
-- Every module mutates this table; the engine-facing entry module only orchestrates.
local M = {
    started = false,
    autoplay = false,
    time = 0.0,
    zone = 0,
    zone_timer = 0.0,
    score = 0,
    kills = 0,
    enemies_alive = 0,
    boss_dead = false,
    victory = false,
    gates = {},
    banner = "",
    banner_ttl = 0.0,
    player = { x = 0.0, y = 1.0, z = 2.0, hp = 100.0 },
}
return M
