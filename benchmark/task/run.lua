local task = require "bee.task"
local suite <const> = ...
local time = require "bee.time"
local platform = require "bee.platform"

io.stdout:setvbuf "line"

local function parse_args(...)
    local opts = {}
    local n = select("#", ...)
    for i = 1, n do
        local v = tostring((select(i, ...)))
        local kv = v:match "^%-%-([^=]+)=(.+)$"
        if kv then
            local k, value = v:match "^%-%-([^=]+)=(.+)$"
            opts[k] = value
        elseif v:match "^%-%-" then
            opts[v:sub(3)] = true
        end
    end
    return opts
end

local opts <const> = parse_args(select(2, ...))
local json <const> = (opts.out or opts.baseline) and require "json"
local quick <const> = opts.quick == true or opts.quick == "on"
local scale <const> = tonumber(opts.scale) or (quick and 0.1 or 1)
local repeats <const> = math.max(1, tonumber(opts["repeat"]) or (quick and 1 or 3))
local fail_fast <const> = opts["fail-fast"] == true or opts["fail-fast"] == "on"

local function scaled(n)
    return math.max(1, math.floor(n * scale + 0.5))
end

local function now_ms()
    return time.monotonic()
end

-- timer 时间单位（ms）：当前 task 为 1，旧版 task 为 10，通过 --tick-ms 指定。
local tick_ms <const> = tonumber(opts["tick-ms"]) or 1

local worker_count <const> = task.worker_count

local function git_commit()
    if not io.popen then
        return "unknown"
    end
    local ok, p = pcall(io.popen, "git rev-parse --short HEAD")
    if not ok or not p then
        return "unknown"
    end
    local out = p:read "*l"
    p:close()
    if not out or out == "" then
        return "unknown"
    end
    return out
end

local active = {}
local function spawn(name, ...)
    local addr = task.spawn(name, ...)
    active[#active + 1] = addr
    return addr
end

local function cleanup()
    for i = #active, 1, -1 do
        pcall(task.call, active[i], "quit")
    end
    active = {}
end

local function percentile(sorted, p)
    local n = #sorted
    if n == 0 then
        return 0
    end
    local idx = math.ceil(p * n)
    if idx < 1 then
        idx = 1
    elseif idx > n then
        idx = n
    end
    return sorted[idx]
end

local function distribution(samples_us)
    table.sort(samples_us)
    return {
        p50_us = percentile(samples_us, 0.50),
        p95_us = percentile(samples_us, 0.95),
        p99_us = percentile(samples_us, 0.99),
        max_us = samples_us[#samples_us] or 0,
    }
end

-- Legacy cases use millisecond batch timings, including for their percentiles.
local function summarize(samples_us, total_ops, elapsed_ms)
    local m <const> = distribution(samples_us)
    m.n = total_ops
    m.ops_per_sec = elapsed_ms > 0 and total_ops * 1000 / elapsed_ms or 0
    m.mean_us = total_ops > 0 and elapsed_ms * 1000 / total_ops or 0
    return m
end

local function record(id, metrics)
    local row = { id = id, case = id:match "^[^:]+" }
    for k, v in pairs(metrics) do
        row[k] = v
    end
    return row
end

local function warmup_calls(target, n)
    for i = 1, n do
        task.call(target, "ping", i)
    end
end

local function measure_groups(groups, batch, fn)
    local samples = {}
    local total_ms = 0
    for _ = 1, groups do
        local t0 = now_ms()
        fn(batch)
        local dt = now_ms() - t0
        total_ms = total_ms + dt
        samples[#samples + 1] = dt * 1000 / batch
    end
    local m <const> = summarize(samples, groups * batch, total_ms)
    m.batch = batch
    m.groups = groups
    return m
end

local cases = {}

cases.rpc_latency = function()
    local target = spawn "bench_worker"
    warmup_calls(target, 200)
    local groups = math.max(2, scaled(10))
    local batch = quick and 1000 or 5000
    local m <const> = measure_groups(groups, batch, function(n)
        for i = 1, n do
            task.call(target, "ping", i)
        end
    end)
    return { record("rpc_latency", m) }
end

local function rpc_samples(split, round)
    local rows <const> = {}
    local function measure(name, k, work_us, calls)
        local per <const> = scaled(calls // (8 * k))
        local count <const> = per * k
        local target <const> = spawn("bench_rpc", "target", count, split)
        local clients <const> = {}
        local work <const> = work_us > 0 and { work_us } or {}
        for i = 1, k do
            local seed <const> = 14931 + round * 350377 + i * 17239
            clients[i] = spawn("bench_rpc", "client", target, per, (i - 1) * per, seed)
        end
        local group <const> = task.async()
        for _, client in ipairs(clients) do
            group:call(client, "warm", table.unpack(work))
        end
        group:wait()

        local n = 0
        local function run(client)
            local completed <const> = task.call(client, "run", table.unpack(work))
            n = n + completed
        end
        local start <const> = time.monotonic_ns()
        for _, client in ipairs(clients) do group:fork(run, client) end
        group:wait()
        local elapsed <const> = time.monotonic_ns() - start
        assert(n == count * 8)

        local received, replied
        if split then
            received, replied = task.call(target, "read")
        end
        local rtt <const>, request <const>, handler <const>, response <const> = {}, {}, {}, {}
        for i, client in ipairs(clients) do
            local sent <const>, returned <const> = task.call(client, "read")
            for j = 1, per do
                local id <const> = (i - 1) * per + j
                local a <const>, d <const> = sent[j], returned[j]
                assert(a < d)
                rtt[id] = d - a
                if split then
                    local b <const>, c <const> = received[id], replied[id]
                    assert(a <= b and b <= c and c <= d)
                    request[id], handler[id], response[id] = b - a, c - b, d - c
                end
            end
        end

        local function report(id, samples)
            local sum = 0
            for i = 1, count do
                sum = sum + samples[i]
                samples[i] = samples[i] / 1000
            end
            local m <const> = distribution(samples)
            m.n, m.samples, m.k, m.work_us = n, count, k, work_us
            m.mean_us = sum / count / 1000
            m.p999_us = percentile(samples, 0.999)
            if not split then
                m.elapsed_ms = elapsed / 1e6
                m.ops_per_sec = n * 1e9 / elapsed
            end
            rows[#rows + 1] = record(id, m)
        end
        if split then
            local prefix <const> = "rpc_stages:" .. name .. ":"
            report(prefix .. "request", request)
            report(prefix .. "handler", handler)
            report(prefix .. "response", response)
            report(prefix .. "rtt", rtt)
        else
            report("rpc_rtt:" .. name, rtt)
        end
        cleanup()
    end
    measure("single", 1, 0, 131072)
    measure("shared", 8, 0, 131072)
    measure("shared_6us", 8, 6, 32768)
    return rows
end

cases.rpc_rtt = function(round)
    return rpc_samples(false, round)
end

cases.rpc_stages = function(round)
    return rpc_samples(true, round)
end

cases.rpc_parallel = function()
    local k = math.max(1, tonumber(opts.k) or math.min(worker_count * 2, 8))
    local per = math.max(2000, scaled(50000))
    local target = spawn "bench_worker"
    local clients = {}
    for i = 1, k do
        clients[i] = spawn "bench_worker"
    end
    local child = math.max(1, math.floor(per / k))
    local t0 = now_ms()
    local group <const> = task.async()
    for i = 1, k do group:call(clients[i], "run_calls", target, child) end
    group:wait()
    local elapsed_ms = now_ms() - t0
    local total = k * child
    return { record("rpc_parallel", {
        k = k,
        n = total,
        ops_per_sec = elapsed_ms > 0 and total * 1000 / elapsed_ms or 0,
        elapsed_ms = elapsed_ms,
    }) }
end

cases.send_throughput = function()
    local total_msgs = math.max(5000, scaled(100000))
    local wave = 1000
    local target = spawn "bench_worker"
    local sent = 0
    local t0 = now_ms()
    while sent < total_msgs do
        local batch = math.min(wave, total_msgs - sent)
        for _ = 1, batch do
            task.send(target, "oneway")
        end
        sent = sent + batch
        local c = task.call(target, "get_count")
        local deadline = now_ms() + 5000
        while c < sent and now_ms() < deadline do
            task.sleep(0)
            c = task.call(target, "get_count")
        end
        assert(c == sent, string.format("only %d/%d oneway messages arrived", c, sent))
    end
    local elapsed_ms = now_ms() - t0
    return { record("send_throughput", {
        n = total_msgs,
        ops_per_sec = elapsed_ms > 0 and total_msgs * 1000 / elapsed_ms or 0,
        elapsed_ms = elapsed_ms,
    }) }
end

cases.payload_sizes = function()
    local target = spawn "bench_worker"
    local rows = {}
    local sizes = {
        { size = 1, n = math.max(2000, scaled(20000)) },
        { size = 1024, n = math.max(1000, scaled(10000)) },
        { size = 65536, n = math.max(100, scaled(1000)) },
    }
    for _, cfg in ipairs(sizes) do
        local payload = string.rep("x", cfg.size)
        for _ = 1, math.max(1, math.floor(cfg.n / 10)) do
            assert(#task.call(target, "echo", payload) == cfg.size)
        end
        local t0 = now_ms()
        for _ = 1, cfg.n do
            local r = task.call(target, "echo", payload)
            assert(#r == cfg.size)
        end
        local elapsed_ms = now_ms() - t0
        local total_bytes = cfg.size * cfg.n * 2 -- 请求 + 响应
        rows[#rows + 1] = record("payload_sizes:" .. cfg.size, {
            n = cfg.n,
            size = cfg.size,
            ops_per_sec = elapsed_ms > 0 and cfg.n * 1000 / elapsed_ms or 0,
            mb_per_sec = elapsed_ms > 0 and total_bytes / (elapsed_ms / 1000) / 1e6 or 0,
        })
    end
    return rows
end

cases.spawn_quit = function()
    local batch = 10
    local groups = math.max(1, scaled(10))
    local samples = {}
    local total_ms = 0
    for _ = 1, groups do
        local t0 = now_ms()
        local addrs = {}
        for i = 1, batch do
            addrs[i] = task.spawn("bench_worker")
        end
        local dt = now_ms() - t0
        total_ms = total_ms + dt
        samples[#samples + 1] = dt * 1000 / batch
        for i = 1, batch do
            task.call(addrs[i], "quit")
        end
    end
    local seq = summarize(samples, groups * batch, total_ms)

    local k = math.max(1, tonumber(opts.k) or math.min(worker_count, 8))
    local p0 = now_ms()
    local addrs = {}
    local group <const> = task.async()
    local function create(i)
        addrs[i] = task.spawn "bench_worker"
    end
    for i = 1, k do group:fork(create, i) end
    group:wait()
    local parallel_ms = now_ms() - p0
    for _, addr in ipairs(addrs) do
        task.call(addr, "quit")
    end
    return {
        record("spawn_quit:seq", seq),
        record("spawn_quit:parallel", {
            k = k,
            n = k,
            ops_per_sec = parallel_ms > 0 and k * 1000 / parallel_ms or 0,
            elapsed_ms = parallel_ms,
        }),
    }
end

cases.parallel_tasks = function()
    local n = math.max(5000, scaled(100000))
    local warm = math.max(10, math.floor(n / 20))
    for _ = 1, warm do
        local tok = {}
        task.fork(function()
            task.wakeup(tok, true)
        end)
        task.wait(tok)
    end
    local t0 = now_ms()
    for _ = 1, n do
        local tok = {}
        task.fork(function()
            task.wakeup(tok, true)
        end)
        task.wait(tok)
    end
    local elapsed_ms = now_ms() - t0
    return { record("parallel_tasks", {
        n = n,
        ops_per_sec = elapsed_ms > 0 and n * 1000 / elapsed_ms or 0,
        elapsed_ms = elapsed_ms,
    }) }
end

cases.timer_sleep = function()
    -- 保持测试行为一致：每轮等价旧版 sleep(1 tick)=10ms，
    -- 旧版 (tick_ms=10) 调用 sleep(1)，当前 (tick_ms=1) 调用 sleep(10)，n 固定。
    local sleep_amount = math.max(1, math.floor(10 / tick_ms + 0.5))
    local n = math.max(10, scaled(100))
    local t0 = now_ms()
    for _ = 1, n do
        task.sleep(sleep_amount)
    end
    local elapsed_ms = now_ms() - t0
    local expected_ms = n * sleep_amount * tick_ms
    return { record("timer_sleep", {
        n = n,
        sleep_amount = sleep_amount,
        tick_ms = tick_ms,
        expected_ms = expected_ms,
        actual_ms = elapsed_ms,
        mean_ms = elapsed_ms / n,
        late_ms = elapsed_ms - expected_ms,
        ops_per_sec = elapsed_ms > 0 and n * 1000 / elapsed_ms or 0,
    }) }
end

cases.timer_timeout = function()
    local n = scaled(200)
    -- 保持实际超时时长一致：统一约 100ms，按当前 timer 单位换算 tick 数。
    local delay = math.max(1, math.floor(100 / tick_ms + 0.5))
    local delay_ms = delay * tick_ms
    local pending = 0
    local token = {}
    local late = {}
    for _ = 1, n do
        local t0 = now_ms()
        pending = pending + 1
        task.timeout(delay, function()
            local actual = now_ms() - t0
            late[#late + 1] = actual - delay_ms
            pending = pending - 1
            if pending == 0 then
                task.wakeup(token, true)
            end
        end)
    end
    task.wait(token)
    table.sort(late)
    local mean = 0
    for i = 1, #late do
        mean = mean + late[i]
    end
    mean = #late > 0 and mean / #late or 0
    return { record("timer_timeout", {
        n = n,
        delay_ticks = delay,
        tick_ms = tick_ms,
        delay_ms = delay_ms,
        late_mean_ms = mean,
        late_p50_ms = percentile(late, 0.50),
        late_p95_ms = percentile(late, 0.95),
        late_p99_ms = percentile(late, 0.99),
        late_max_ms = late[#late] or 0,
    }) }
end

cases.network_echo = function()
    local socket <const> = require "socket"
    local host <const> = "127.0.0.1"
    local listener <close> = assert(socket.listen("tcp", host, tonumber(opts.port) or 0))
    local groups <const> = math.max(2, scaled(10))
    local batch <const> = quick and 100 or 200
    local size <const> = tonumber(opts["echo-size"]) or 1024
    local payload <const> = string.rep("x", size)
    local server <const> = task.async()
    server:fork(function()
        local peer <close> = assert(listener:accept())
        for _ = 1, groups * batch do
            local data <const> = assert(peer:read(size))
            assert(peer:write(data))
        end
    end)
    local client <close> = assert(socket.connect("tcp", host, listener.port))
    local m <const> = measure_groups(groups, batch, function(n)
        for _ = 1, n do
            assert(client:write(payload))
            assert(client:read(size) == payload)
        end
    end)
    server:wait()
    m.size = size
    return { record("network_echo", m) }
end

cases.service_lookup = function()
    local name <const> = suite.lookup
    task.uniqueservice(name)
    local groups = math.max(2, scaled(10))
    local batch = quick and 1000 or 5000
    local function run(fn)
        return measure_groups(groups, batch, function(n)
            for _ = 1, n do
                fn()
            end
        end)
    end
    local q = run(function()
        assert(task.queryservice(name))
    end)
    local u = run(function()
        assert(task.uniqueservice(name))
    end)
    return {
        record("service_lookup:queryservice", q),
        record("service_lookup:uniqueservice", u),
    }
end

cases.cpu_parallel = function()
    local iters = tonumber(opts["cpu-iters"]) or (quick and 3000000 or 30000000)
    local k = math.max(1, tonumber(opts.k) or math.min(worker_count, 8))
    local workers = {}
    for i = 1, k do
        workers[i] = spawn "bench_worker"
    end
    task.call(workers[1], "busy", math.max(1, math.floor(iters / 10)))
    local t0 = now_ms()
    task.call(workers[1], "busy", iters)
    local single_ms = now_ms() - t0

    local p0 = now_ms()
    local group <const> = task.async()
    for i = 1, k do group:call(workers[i], "busy", iters) end
    group:wait()
    local parallel_ms = now_ms() - p0
    return { record("cpu_parallel", {
        workers = k,
        iters = iters,
        single_ms = single_ms,
        parallel_ms = parallel_ms,
        speedup = parallel_ms > 0 and k * single_ms / parallel_ms or 0,
        iters_per_sec = parallel_ms > 0 and k * iters * 1000 / parallel_ms or 0,
    }) }
end

cases.log_throughput = function()
    -- Keep the benchmark report readable while exercising actual log output.
    local sp <const> = require "bee.subprocess"
    local k <const> = math.max(1, math.floor(tonumber(opts.logworkers) or 4))
    local m <const> = math.max(50000, scaled(400000))
    local start <const> = now_ms()
    local child <const> = assert(sp.spawn {
        suite.launcher, suite.root .. "/test/task/logging.lua", "benchmark", tostring(k), tostring(m),
        stdout = false, stderr = true, hideWindow = true,
    })
    local report <const> = child.stderr:read "a"
    local code <const> = child:wait()
    child:detach()
    local elapsed_ms <const> = now_ms() - start
    local enqueue_ms <const> = tonumber(report)
    assert(code == 0 and enqueue_ms, "log benchmark failed " .. report)
    local total <const> = k * m
    return { record("log_throughput:128", {
        k = k,
        n = total,
        ops_per_sec = elapsed_ms > 0 and total * 1000 / elapsed_ms or 0,
        elapsed_ms = elapsed_ms,
        enqueue_ms = enqueue_ms,
    }) }
end

local order <const> = {
    "rpc_latency",
    "rpc_rtt",
    "rpc_stages",
    "rpc_parallel",
    "send_throughput",
    "payload_sizes",
    "spawn_quit",
    "parallel_tasks",
    "timer_sleep",
    "timer_timeout",
    "service_lookup",
    "cpu_parallel",
    "log_throughput",
    "network_echo",
}

local function selected(name)
    if opts.only and opts.only ~= "on" then
        local found = false
        for item in tostring(opts.only):gmatch "[^,]+" do
            if item == name then
                found = true
                break
            end
        end
        if not found then
            return false
        end
    end
    if opts.skip and opts.skip ~= "on" then
        for item in tostring(opts.skip):gmatch "[^,]+" do
            if item == name then
                return false
            end
        end
    end
    return true
end

local function median_or_first(values)
    local nums = {}
    local all_num = true
    for i = 1, #values do
        if type(values[i]) == "number" then
            nums[i] = values[i]
        else
            all_num = false
            break
        end
    end
    if all_num and #nums > 0 then
        table.sort(nums)
        local mid = math.floor((#nums + 1) / 2)
        return nums[mid]
    end
    return values[1]
end

local function merge_repeats(runs)
    local by_id = {}
    local ids = {}
    for _, rows in ipairs(runs) do
        for _, row in ipairs(rows) do
            if not by_id[row.id] then
                by_id[row.id] = {}
                ids[#ids + 1] = row.id
            end
            local bucket = by_id[row.id]
            bucket[#bucket + 1] = row
        end
    end
    local out = {}
    for _, id in ipairs(ids) do
        local bucket = by_id[id]
        local merged = {}
        local keys = {}
        for _, row in ipairs(bucket) do
            for k in pairs(row) do
                keys[k] = true
            end
        end
        for k in pairs(keys) do
            local vals = {}
            for _, row in ipairs(bucket) do
                vals[#vals + 1] = row[k]
            end
            merged[k] = median_or_first(vals)
        end
        merged.id = id
        merged.repeats = #bucket
        out[#out + 1] = merged
    end
    return out
end

local function load_baseline(path)
    local map = {}
    local f = io.open(path, "r")
    if not f then
        return nil, "cannot open baseline " .. path
    end
    for line in f:lines() do
        if line ~= "" then
            local ok, row = pcall(json.decode, line)
            if ok and type(row) == "table" and row.id then
                map[row.id] = row
            end
        end
    end
    f:close()
    return map
end

local function fmt(v)
    if type(v) == "number" then
        if v == math.floor(v) and math.abs(v) < 1e12 then
            return string.format("%d", v)
        end
        return string.format("%.3f", v)
    end
    return tostring(v)
end

local no_delta_keys <const> = {
    n = true,
    k = true,
    size = true,
    batch = true,
    groups = true,
    samples = true,
    work_us = true,
    repeats = true,
    workers = true,
    iters = true,
    tick_ms = true,
    delay_ticks = true,
}

local function print_row(row, base)
    local keys = {}
    for k, v in pairs(row) do
        if k ~= "id" and type(v) == "number" then
            keys[#keys + 1] = k
        end
    end
    table.sort(keys)
    local parts = { string.format("%-30s", row.id) }
    for _, k in ipairs(keys) do
        local v = row[k]
        local piece = string.format("%s=%s", k, fmt(v))
        if base and not no_delta_keys[k] and type(base[k]) == "number" and base[k] ~= 0 then
            piece = string.format("%s(%+.1f%%)", piece, (v - base[k]) / math.abs(base[k]) * 100)
        end
        parts[#parts + 1] = piece
    end
    -- One write keeps the line together when the log thread also uses stdout.
    io.write(table.concat(parts, " ") .. "\n")
end

local baseline, baseline_err = nil, nil
if opts.baseline and opts.baseline ~= "on" then
    baseline, baseline_err = load_baseline(tostring(opts.baseline))
end

local out_lines = {}
local function emit(row)
    if opts.out then out_lines[#out_lines + 1] = json.encode(row) end
end

io.write(string.format("bench env: os=%s arch=%s workers=%d commit=%s scale=%.2f repeats=%d tick_ms=%d timer=bee.time.monotonic\n",
    tostring(platform.os), tostring(platform.Arch), worker_count, git_commit(), scale, repeats, tick_ms))

for _, name in ipairs(order) do
    if selected(name) then
        local runs = {}
        local err
        for round = 1, repeats do
            local ok, rows = xpcall(cases[name], debug.traceback, round)
            cleanup()
            if not ok then
                err = rows
                break
            end
            runs[#runs + 1] = rows
        end
        if err then
            io.write(string.format("%-30s ERROR %s\n", name, tostring(err)))
            emit({ id = name, case = name, error = tostring(err) })
            if fail_fast then
                error(err, 0)
            end
        else
            local rows = merge_repeats(runs)
            for _, row in ipairs(rows) do
                local base = baseline and baseline[row.id]
                print_row(row, base)
                emit(row)
            end
        end
    end
end

if baseline_err then
    io.write("baseline: " .. baseline_err .. "\n")
end

if opts.out and opts.out ~= "on" then
    local f = assert(io.open(tostring(opts.out), "w"))
    f:write(table.concat(out_lines, "\n"), "\n")
    f:close()
    io.write("results written to " .. tostring(opts.out) .. "\n")
end
io.flush()

task.quit()
