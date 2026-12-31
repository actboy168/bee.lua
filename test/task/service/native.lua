-- Substitute for service.lua in the isolated native API test.
local native <const> = ...
assert(select("#", ...) == 1)
assert(math.type(native.id) == "integer" and native.worker_count == 2)
assert(native.self == nil and native.label == nil and native.name == nil and native.ready == nil)
local request <const>, response <const> = 1, 2
local RECEIPT_DEAD <const>, RECEIPT_BUSY <const> = 1, 2
local session <const> = 0xf1234567
assert(package.loaded["bee.task"] == nil and package.preload["bee.task"] == nil)
assert(debug.getregistry().LUA_NOENV)
assert(not pcall(require, "bee.task"))

local function rejected(reason, address, ...)
    local ok <const>, err <const> = pcall(native.send_message, address, ...)
    assert(not ok and err:find(("{service:%d} is %s"):format(address, reason), 1, true), err)
end

local function receive()
    while true do
        local from, id, kind, msg = native.recv_message()
        if from then
            return from, id, kind, native.unpack_payload(msg)
        end
        coroutine.yield()
    end
end

-- The first request must be present before either VM starts running.
local from <const>, id <const>, kind <const>, msg <const> = native.recv_message()
assert(kind == request and msg)
local config <const> = native.unpack_payload(msg)
assert(native.recv_message() == nil)
if native.id ~= 1 then
    assert(from == 1 and id == session and config.probe)
    rejected("dead", 0, 1, response)
    local async <const> = require "bee.async"
    local weak <const> = setmetatable({}, { __mode = "v" })
    assert(not pcall(native.set_event, {}))
    do
        local ev = async.event()
        weak[1] = ev
        native.set_event(ev)
        assert(not pcall(native.set_event, async.event()))
    end
    -- The context must keep the event alive even before an I/O loop owns it.
    collectgarbage "collect"
    assert(weak[1] and weak[1]:set())
    local asfd <const> = assert(async.create(1))
    assert(asfd:associate(weak[1]))
    assert(asfd:wait(1000)() == async.OP_EVENT)
    assert(select("#", native.recv_message()) == 0)
    -- Keep the init request open while the parent tests the sender check.
    native.send_message(from, id, request, "ready")
    local peer <const>, reply <const>, reply_kind <const> = receive()
    assert(peer == from and reply == id and reply_kind == response)
    assert(select("#", native.send_message(from, id, response, "ok")) == 0)
    rejected("dead", from, id, response, "duplicate")
    assert(select("#", native.send_message(from, 0, request, "done")) == 0)
    return
end

assert(from == 0 and id == 1 and config.worker == native.worker_count)
for _, invalid in ipairs { -1, 0x100000000 } do
    assert(not pcall(native.post_message, 1, invalid, request))
    assert(not pcall(native.timer_add, invalid, 0))
    assert(not pcall(native.start_service, invalid, {}))
end
warn("@on")
warn("service warning OK")
-- Only the reply to the host's original request can complete startup.
rejected("dead", from, id + 1, response)
rejected("dead", from, id, request)
-- A post returns immediately. The scheduler delivers it on the next yield.
assert(select("#", native.post_message(1, session, request, "posted")) == 0)
assert(native.recv_message() == nil)
-- Popping a yielded copy must leave the original <close> slot open.
local closed = 0
do
    local guard <close> = setmetatable({}, { __close = function () closed = closed + 1 end })
    coroutine.yield(guard)
    assert(closed == 0)
end
assert(closed == 1)
do
    local posted <const> = table.pack(native.recv_message())
    assert(posted.n == 4 and posted[1] == 1 and posted[2] == session and posted[3] == request)
    assert(native.unpack_payload(posted[4]) == "posted")
    -- An empty reply still completes the RPC, with only the three envelope fields.
    native.post_message(posted[1], posted[2], response)
    coroutine.yield(true)
    local reply <const> = table.pack(native.recv_message())
    assert(reply.n == 3 and reply[1] == 1 and reply[2] == session and reply[3] == response)
end

-- A request with no arguments still carries a handle, unlike an empty reply.
native.send_message(1, 0, request)
local empty <const> = table.pack(native.recv_message())
assert(empty.n == 4 and empty[4] and select("#", native.unpack_payload(empty[4])) == 0)

-- Hold one message across another receive. Preserve binary data, references
-- across serializer blocks, and trailing nil when consuming the handles.
local data <const> = ("a\0b"):rep(256)
local t <const> = { data }
native.send_message(1, 0, request, t, data, t, nil)
native.send_message(1, 0, request, data)
local held <const> = select(4, native.recv_message())
-- The second request stays in the mailbox until the next worker turn.
assert(select("#", native.recv_message()) == 0)
coroutine.yield()
local discard <const> = table.pack(native.recv_message())
assert(discard.n == 4 and discard[4])
assert(select("#", native.discard_payload(discard[4])) == 0)
local values <const> = table.pack(native.unpack_payload(held))
assert(values.n == 4 and values[1] == values[3] and values[4] == nil)
assert(values[1][1] == data and values[2] == data)
assert(select("#", native.discard_payload(nil)) == 0)
assert(not pcall(native.discard_payload, "bad"))
-- Only the runtime can create header-only replies.
assert(not pcall(native.send_message, 1, 0, 0, "invalid type"))
assert(not pcall(native.send_message, 1, 0, request + 256, "invalid type"))
assert(native.recv_message() == nil)

-- An idle service's timer precedes requests posted after wakeup.
native.send_message(1, 0, request, "before")
native.timer_add(session, 1)
assert(select(4, receive()) == "before")
coroutine.yield()
native.send_message(1, 0, request, "after")
local timer <const> = table.pack(native.recv_message())
assert(timer.n == 3 and timer[1] == 0 and timer[2] == session and timer[3] == response)
assert(select("#", native.recv_message()) == 0)
assert(select(4, receive()) == "after")

-- Stay in the VM until both timers are due. Each send yields to the
-- scheduler, which appends one timer reply after the self message.
native.timer_add(session, 1)
native.timer_add(session - 1, 1)
require("bee.thread").sleep(2)
native.send_message(1, 0, request, "first")
native.send_message(1, 0, request, "second")
for i, text in ipairs { "first", "second" } do
    assert(select(4, receive()) == text)
    local sender <const>, id <const>, kind <const> = receive()
    assert(sender == 0 and id == session - (i - 1) and kind == response)
end

-- A timer and an RPC must not share a pending session. Delivery frees it.
for _, delay in ipairs { 0, 1, 0 } do
    native.timer_add(session, delay)
    for _, duplicate in ipairs { 0, 1 } do
        local ok, err = pcall(native.timer_add, session, duplicate)
        assert(not ok and err:find("busy", 1, true), err)
    end
    rejected("dead", 1, session, request, "refused")
    -- Activation must roll back its service without consuming the timer's session.
    local failed <const> = native.start_service(session, { probe = true })
    local rejected_session <const>, receipt <const> = coroutine.yield()
    assert(rejected_session == session and receipt == RECEIPT_DEAD)
    assert(failed ~= 0 and not native.service_exists(failed))
    local _, id, kind = receive()
    assert(id == session and kind == response)
end

local child <const> = native.start_service(session, { probe = true })
assert(not native.service_exists(child))
-- Successful activation alone must not wake the creator.
coroutine.yield()
local peer, reply, reply_kind, result = native.recv_message()
assert(peer == child and reply == session and reply_kind == request and native.unpack_payload(result) == "ready")
-- A matching session from the wrong service must leave the reservation intact.
rejected("dead", native.id, session, response, "wrong sender")
native.send_message(child, session, response)
peer, reply, reply_kind, result = receive()
assert(peer == child and reply == session and reply_kind == response and result == "ok")
peer, reply, reply_kind, result = receive()
assert(peer == child and reply == 0 and reply_kind == request and result == "done")

-- Only a one-way send ignores a dead target.
assert(select("#", native.send_message(0xffffffff, 0, request, "ignored")) == 0)
rejected("dead", 0xffffffff, session, request, "refused")

-- A full timer queue leaves every mailbox slot available. Each self send
-- marks one timer ready just after that message, even across ring wrap.
for i = 1, 4096 do
    native.timer_add(i, 0)
end
assert(not pcall(native.timer_add, session, 60000))
for i = 1, 4096 do
    native.send_message(1, 0, request, i)
end
rejected("busy", 1, 0, request)
rejected("busy", 1, session, request)
native.post_message(1, session, request)
local rejected_session <const>, receipt <const> = coroutine.yield()
assert(rejected_session == session and receipt == RECEIPT_BUSY)
for i = 1, 4096 do
    assert(select(4, receive()) == i)
    local sender <const>, alarm <const>, kind <const> = receive()
    assert(sender == 0 and alarm == i and kind == response)
end

native.rawlog("native API OK\n")
native.post_message(from, id, response)
coroutine.yield()
