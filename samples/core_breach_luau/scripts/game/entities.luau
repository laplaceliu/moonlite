-- Pooled entity helper: entities are spawned once and reused, so the game never
-- allocates during play. Scale can only be applied once the deferred Transform exists,
-- so it is retried until the command queue has been flushed.
local M = {}

function M.spawn(x, y, z, sx, sy, sz, r, g, b, roughness, metallic, er, eg, eb)
    local e = moonlite.spawn()
    moonlite.add_transform(e, vector.create(x, y, z))
    moonlite.add_mesh_renderer(e, 1, 1)
    moonlite.add_material(e, r, g, b, roughness, metallic, er, eg, eb, 1.0)
    return {
        entity = e,
        x = x, y = y, z = z,
        sx = sx, sy = sy, sz = sz,
        scaled = false,
        active = false,
        hp = 0,
        speed = 0,
        phase = 0,
        boss = false,
    }
end

function M.apply_scale(o)
    if o.scaled then
        return
    end
    if pcall(moonlite.set_scale, o.entity, o.sx, o.sy, o.sz) then
        o.scaled = true
    end
end

-- Parks an inactive pooled entity far below the arena.
function M.park(o)
    o.x, o.y, o.z = 0.0, -500.0, 0.0
end

return M
