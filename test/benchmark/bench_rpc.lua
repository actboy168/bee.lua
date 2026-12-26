local task <const> = require "bee.task"
local now <const> = require("bee.time").monotonic_ns
local call <const> = task.call
local new_samples <const> = table.create or function() return {} end

-- Each service keeps its own timestamps. The driver reads them only after
-- every client has finished, so timed replies carry just the request ID.
local function target(count, split)
    local S <const> = { quit = task.quit }
    function S.ping(id, work_us)
        if work_us then
            local deadline <const> = now() + work_us * 1000
            while now() < deadline do end
        end
        return id
    end
    if split then
        local received <const> = new_samples(count)
        local replied <const> = new_samples(count)
        function S.tick(id, work_us)
            received[id] = now()
            if work_us then
                local deadline <const> = now() + work_us * 1000
                while now() < deadline do end
            end
            replied[id] = now()
            return id
        end
        function S.read()
            return received, replied
        end
    else
        S.tick = S.ping
    end
    return S
end

local function client(address, count, offset, seed)
    local sent <const> = new_samples(count)
    local returned <const> = new_samples(count)
    local probe <const> = new_samples(count)
    -- Reproduce the same sample positions for each version under test.
    for i = 1, count do
        seed = (seed * 1664525 + 1013904223) & 0xffffffff
        probe[i] = (seed >> 29) + 1
    end
    local S <const> = { quit = task.quit }
    -- Empty arguments for ping, or the requested work in microseconds.
    function S.warm(...)
        for i = 1, 384 do
            assert(call(address, "ping", i, ...) == i)
        end
    end
    function S.run(...)
        for i = 1, count do
            local id <const> = offset + i
            local sample <const> = probe[i]
            for pos = 1, 8 do
                if pos == sample then
                    local start <const> = now()
                    local value <const> = call(address, "tick", id, ...)
                    local finish <const> = now()
                    sent[i], returned[i] = start, finish
                    assert(value == id)
                else
                    assert(call(address, "ping", id, ...) == id)
                end
            end
        end
        return count * 8
    end
    function S.read()
        return sent, returned
    end
    return S
end

local role <const> = ...
if role == "target" then
    return target(select(2, ...))
end
assert(role == "client")
return client(select(2, ...))
