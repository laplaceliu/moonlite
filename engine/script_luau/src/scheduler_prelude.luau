--!nocheck
-- MoonLite coroutine scheduler prelude (M1 Luau-First script bindings).
--
-- Installed into the sandbox before globals are frozen. It layers moonlite.task / wait /
-- cancel_task on top of native coroutines and is driven once per fixed step by
-- LuauVm::step_scheduler, so a game can express timed sequences without any C++ of its own:
--
--     moonlite.task(function()
--         while true do
--             moonlite.emit_particles(0, 1, 0, 32, 1, 0.6, 0.2, 2, 8)
--             moonlite.wait(0.25)
--         end
--     end)
--
-- NOTE: the scheduler deliberately avoids the name `spawn`, which is the native ECS
-- binding moonlite.spawn() -> Entity. The prelude must never shadow a native binding.
--
-- Regenerate the embedded bytecode header with:
--   forge embed-luau engine/script_luau/src/scheduler_prelude.luau engine/script_luau/src/scheduler_prelude.hpp moonlite::script::kSchedulerPrelude

local tasks = {}
local clock = 0.0
local last_id = 0

local function fail(task, err)
    task.dead = true
    moonlite.log("[scheduler] task " .. tostring(task.id) .. " failed: " .. tostring(err))
end

local function advance(task, ...)
    local ok, res = coroutine.resume(task.thread, ...)
    if not ok then
        fail(task, res)
        return
    end
    if coroutine.status(task.thread) == "dead" then
        task.dead = true
        return
    end
    task.wake = clock + (tonumber(res) or 0.0)
end

function moonlite.task(fn, ...)
    last_id += 1
    local task = { id = last_id, thread = coroutine.create(fn), wake = clock, dead = false }
    table.insert(tasks, task)
    advance(task, ...)
    return task
end

function moonlite.wait(seconds)
    coroutine.yield(tonumber(seconds) or 0.0)
end

function moonlite.cancel_task(task)
    if task ~= nil then
        task.dead = true
    end
end

function moonlite.task_count()
    local n = 0
    for i = 1, #tasks do
        if not tasks[i].dead then
            n += 1
        end
    end
    return n
end

function moonlite.__scheduler_step(dt)
    clock += dt
    local i = 1
    while i <= #tasks do
        local task = tasks[i]
        if not task.dead and task.wake <= clock then
            advance(task)
        end
        if task.dead then
            table.remove(tasks, i)
        else
            i += 1
        end
    end
end
