local task = require "bee.task"

local S = {}
local count = 0

function S.ping(x)
    return x
end

function S.echo(x)
    return x
end

function S.oneway()
    count = count + 1
end

function S.get_count()
    return count
end

function S.run_calls(target, n)
    for i = 1, n do
        task.call(target, "ping", i)
    end
end

function S.busy(iters)
    local x = 1
    for _ = 1, iters do
        x = (x * 1664525 + 1013904223) & 0x7fffffff
    end
    return x
end

function S.quit()
    task.quit()
end

return S
