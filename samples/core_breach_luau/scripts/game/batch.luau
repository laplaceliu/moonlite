-- One buffer + one commit_transforms() call per frame for every dynamic entity
-- (ecs_luau_binding.md §2.1: 16-byte header + 48-byte quaternion transform packets).
local M = {}

local MAX = 512
local buf = buffer.create(16 + MAX * 48)
local count = 0

function M.begin()
    count = 0
end

function M.add(entity, x, y, z, qx, qy, qz, qw)
    if count >= MAX then
        return
    end
    local off = 16 + count * 48
    buffer.writeu32(buf, off + 0, moonlite.entity_bits(entity))
    buffer.writeu32(buf, off + 4, 1)
    buffer.writef32(buf, off + 8, x)
    buffer.writef32(buf, off + 12, y)
    buffer.writef32(buf, off + 16, z)
    buffer.writef32(buf, off + 24, qx)
    buffer.writef32(buf, off + 28, qy)
    buffer.writef32(buf, off + 32, qz)
    buffer.writef32(buf, off + 36, qw)
    count += 1
end

function M.commit()
    if count == 0 then
        return
    end
    buffer.writeu32(buf, 0, 0x4D4C0100)
    buffer.writeu32(buf, 4, count)
    buffer.writeu32(buf, 8, 1)
    buffer.writeu32(buf, 12, 0)
    moonlite.commit_transforms(buf, count)
end

return M
