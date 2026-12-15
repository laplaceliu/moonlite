-- Immediate-mode HUD through the UI bindings.
local state = require("game/state")

local M = {}

function M.banner(text, ttl)
    state.banner = text
    state.banner_ttl = ttl or 2.5
end

function M.update(dt)
    if state.banner_ttl > 0.0 then
        state.banner_ttl -= dt
    end
end

function M.draw()
    local w, h = moonlite.viewport()
    moonlite.draw_ui_rect(0, 0, w, 44, 0.0, 0.0, 0.0, 0.55)
    local line = string.format("ZONE %d   SCORE %d   HP %d   KILLS %d",
        state.zone, state.score, math.max(0, math.floor(state.player.hp)), state.kills)
    moonlite.draw_text(12, 28, 1.0, line, 0.6, 0.95, 1.0, 1.0)

    if state.banner_ttl > 0.0 then
        moonlite.draw_ui_rect(0, h * 0.3, w, 60, 0.0, 0.0, 0.0, 0.45)
        moonlite.draw_text(w * 0.5 - 180, h * 0.3 + 40, 1.6, state.banner, 1.0, 0.9, 0.4, 1.0)
    end
end

return M
