-- GPU particles, transient dynamic lights and audio triggers.
local M = {}

local flashes = {}

local function add_flash(x, y, z, ttl, radius, intensity)
    flashes[#flashes + 1] = { x = x, y = y, z = z, ttl = ttl, radius = radius, intensity = intensity }
end

function M.muzzle(x, y, z)
    add_flash(x, y, z, 0.06, 6.0, 3.0)
end

function M.explosion(x, y, z, boss)
    local count = boss and 256 or 48
    moonlite.emit_particles(x, y, z, count, 1.0, 0.55, 0.15, 2.0, boss and 14.0 or 8.0, 0.25, 1.2)
    moonlite.play_tone(x, y, z, boss and 90.0 or 220.0, boss and 1.2 or 0.25, 0.8)
    add_flash(x, y, z, boss and 0.6 or 0.25, boss and 22.0 or 10.0, boss and 9.0 or 5.0)
    if boss then
        -- The particle shockwave is persistent state, so the script decays it itself.
        moonlite.particle_shockwave(x, y, z, 18.0, 4.0)
        moonlite.task(function()
            moonlite.wait(1.5)
            moonlite.particle_shockwave(x, y, z, 0.0, 0.0)
        end)
    end
end

function M.gate_open(x, y, z)
    moonlite.emit_particles(x, y, z, 64, 0.2, 0.9, 1.0, 1.0, 6.0, 0.2, 1.0)
    moonlite.play_tone(x, y, z, 440.0, 0.6, 0.7)
    add_flash(x, y, z, 0.5, 14.0, 4.0)
end

function M.update(dt)
    local i = 1
    while i <= #flashes do
        local f = flashes[i]
        f.ttl -= dt
        if f.ttl <= 0.0 then
            table.remove(flashes, i)
        else
            moonlite.submit_light(f.x, f.y, f.z, f.radius, 1.0, 0.8, 0.45, f.intensity)
            i += 1
        end
    end
end

return M
