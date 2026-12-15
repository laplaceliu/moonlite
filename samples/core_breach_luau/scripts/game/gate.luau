-- ScriptComponent behaviour attached to the security gates in scenes/arena.scene.
-- The runtime calls on_spawn(entity, 0) after instantiation and on_update(entity, dt) per fixed step.
local M = {}

local gates = {}

function M.on_spawn(entity, _dt)
    local p = moonlite.get_position(entity)
    if p then
        gates[#gates + 1] = { entity = entity, x = p.x, y = p.y, z = p.z, open = false, t = 0.0 }
    end
end

function M.on_update(entity, dt)
    for i = 1, #gates do
        local g = gates[i]
        if g.entity == entity and g.open and g.t < 1.0 then
            g.t = math.min(1.0, g.t + dt * 1.5)
            moonlite.set_position(entity, vector.create(g.x, g.y + g.t * 4.5, g.z))
        end
    end
end

-- Opens the gate standing at world z (called by the zone logic).
function M.open(z)
    local opened = false
    for i = 1, #gates do
        if math.abs(gates[i].z - z) < 0.5 and not gates[i].open then
            gates[i].open = true
            opened = true
        end
    end
    return opened
end

function M.count()
    return #gates
end

return M
