-- Run with build/bin/bootstrap test/task/main.lua test/task/worker_wakeup.lua
local task <const> = require "bee.task"

task.addservice("test/benchmark")
local target <const> = task.spawn "bench_worker"
local clients <const> = {}
for i = 1, 8 do clients[i] = task.spawn "bench_worker" end

-- Each burst must finish before the clients go idle again.
local group <const> = task.async()
for round = 1, 64 do
    task.sleep(1)
    -- Alternate bursts with and without a deadline, then drain both kinds of work.
    if round % 2 == 0 then
        group:fork(task.sleep, 1)
    end
    for _, addr in ipairs(clients) do
        group:call(addr, "run_calls", target, 64)
    end
    group:wait()
    assert(task.call(target, "ping", round) == round)
end

for _, addr in ipairs(clients) do task.call(addr, "quit") end
task.call(target, "quit")
io.write("worker wakeup: OK\n")
