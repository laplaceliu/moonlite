-- Loads the arena authored in scenes/arena.scene.txt and compiled by
-- `forge scene-build` into the binary MLSC v2 the runtime instantiates.
local M = {}

function M.load()
    if not moonlite.load_scene("scenes/arena.scene") then
        moonlite.log("[arena] failed to load scenes/arena.scene")
        return false
    end
    return true
end

return M
