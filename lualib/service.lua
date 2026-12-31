local native <const> = ...

local SERVICE_ROOT <const> = 1

local MESSAGE_REQUEST <const> = 1
local MESSAGE_RESPONSE <const> = 2
local MESSAGE_ERROR <const> = 3

local RECEIPT_BUSY <const> = 2

local SESSION_SEND_MESSAGE <const> = 0

local task <const> = {
	id = native.id,
	worker_count = native.worker_count,
	rawlog = native.rawlog,
	service_exists = native.service_exists,
	now = native.now,
	set_event = native.set_event,
}

function task.log(...)
	if select("#", ...) == 1 then
		native.rawlog(tostring((...)) .. "\n")
		return
	end
	local t <const> = table.pack(...)
	for i = 1, t.n do
		t[i] = tostring(t[i])
	end
	native.rawlog(table.concat(t, "\t", 1, t.n) .. "\n")
end

print = task.log

local coroutine_create <const> = coroutine.create
local coroutine_resume <const> = coroutine.resume
local coroutine_close <const> = coroutine.close
local coroutine_running <const> = coroutine.running
local coroutine_isyieldable <const> = coroutine.isyieldable
local can_close_self <const> = _VERSION ~= "Lua 5.4"

-- The dispatcher yields the VM. Handlers yield only their own coroutine.
local yield_service <const> = coroutine.yield
local yield_session <const> = coroutine.yield

_G.coroutine = nil

local running_thread
local exiting = false

-- Leave process termination to the host. A Lua error could be caught by pcall.
function task.exit(code, close)
	if exiting or coroutine_running() ~= running_thread then
		error("task.exit requires an active task coroutine", 2)
	end
	if not can_close_self and not coroutine_isyieldable() then
		error("task.exit requires a yieldable coroutine on Lua 5.4", 2)
	end
	native.request_exit(code, close)
	exiting = true
	if can_close_self then
		coroutine_close()
	else
		-- Lua 5.4 can only close a suspended coroutine from the dispatcher.
		yield_session()
	end
end

os.exit = task.exit

-- Error reporting

local error_mt <const> = {}

function error_mt:__tostring()
	return table.concat(self, "\n")
end

local capture_error
do
	local self_source <const> = debug.getinfo(1, "S").source

	local function find_name(t, f, depth)
		if depth == 0 or type(t) ~= "table" then
			return
		end
		for key, value in pairs(t) do
			if type(key) == "string" and not (depth == 2 and key == "_G") then
				if value == f then
					return key
				end
				local name <const> = find_name(value, f, depth - 1)
				if name then
					return key .. "." .. name
				end
			end
		end
	end

	local function function_name(info)
		local name <const> = find_name(_G, info.func, 2)
		if name then
			return ("function '%s'"):format(name)
		elseif info.namewhat ~= "" then
			return ("%s '%s'"):format(info.namewhat, info.name)
		elseif info.what == "main" then
			return "main chunk"
		elseif info.what ~= "C" then
			return ("function <%s:%d>"):format(info.short_src, info.linedefined)
		end
		return "?"
	end

	local function format_traceback(co, level)
		local lines <const> = {}
		local depth = level or 0
		while true do
			local info <const> = debug.getinfo(co, depth, "Slntf")
			if not info then
				break
			end
			-- Keep the first frame even when the error originates in service.lua.
			if #lines == 0 or info.source ~= self_source then
				local line <const> = info.currentline > 0 and info.currentline .. ":" or ""
				lines[#lines + 1] = ("\t%s:%s in %s"):format(info.short_src, line, function_name(info))
				if info.istailcall then
					lines[#lines + 1] = "\t(...tail calls...)"
				end
			end
			depth = depth + 1
		end
		return table.concat(lines, "\n")
	end

	-- Lua may have prefixed the error with the location of a caller.
	local function error_location(co, message, level)
		local first <const>, last <const> = message:find(":[-%d]+: ")
		if not first then
			return message, level
		end
		local source <const> = "@" .. message:sub(1, first - 1)
		local line <const> = tonumber(message:sub(first + 1, last - 2))
		local depth = level or 0
		while true do
			local info <const> = debug.getinfo(co, depth, "Sl")
			if not info then
				return message, level
			end
			if info.what ~= "C" and info.source == source and info.currentline == line then
				return message:sub(last + 1), depth
			end
			depth = depth + 1
		end
	end

	local marker <const> = ("\t( service:%d )"):format(native.id)

	-- A local rethrow already has this service's stack. Keep remote frames.
	function capture_error(co, err, level)
		co = co or coroutine_running()
		if type(err) ~= "table" then
			local message
			message, level = error_location(co, tostring(err), level)
			err = { message, "stack traceback:", level = level }
		elseif err[#err - 1] == marker then
			return err
		elseif #err == 0 and type(err.message) == "string" then
			err[1] = err.message
		end
		err[#err + 1] = marker
		err[#err + 1] = format_traceback(co, level or err.level)
		return setmetatable(err, error_mt)
	end
end

local function error_handler(err)
	return capture_error(running_thread, err, 4)
end

local function rethrow_error(level, err)
	if type(err) ~= "table" then
		error(err, level + 1)
	end
	err.level = level + 1
	error(setmetatable(err, error_mt))
end

-- Incoming requests keep their reply address and session across yields.

local request_from <const> = {}
local request_session <const> = {}
-- A pending RPC carries its local session. Replies and sleep(0) just need a handoff.
local outgoing = false

local function post_reply(...)
	native.send_message(...)
	outgoing = true
end

function task.current_session()
	return {
		from = request_from[running_thread],
		session = request_session[running_thread],
	}
end

local function send_response(...)
	local session <const> = request_session[running_thread]
	if session and session ~= SESSION_SEND_MESSAGE then
		local from <const> = request_from[running_thread]
		post_reply(from, session, MESSAGE_RESPONSE, ...)
	end
end

local function log_quit()
	task.log(string.format("Service %s(%d) is quit.", task.name, native.id))
end

-- The caller has already captured the stack. Only an RPC has a reply slot.
local function session_error(co, err)
	local session <const> = request_session[co]
	if not session or session == SESSION_SEND_MESSAGE then
		task.log(err)
		return
	end
	local from <const> = request_from[co]
	if from == 0 then
		-- The host stops the scheduler as soon as it receives the error.
		task.log("Root fatal: " .. tostring(err))
		log_quit()
	end
	post_reply(from, session, MESSAGE_ERROR, err)
end

-- Coroutine scheduling

-- A coroutine yielding true continues first on the next worker turn.
-- That turn can still receive one message.
local resumed = false

local function resume_thread(co, ...)
	running_thread = co
	local ok, result = coroutine_resume(co, ...)
	while ok and result do
		resumed = true
		ok, result = coroutine_resume(co, yield_service(true))
	end
	running_thread = nil
	if exiting then
		if not can_close_self then
			ok, result = coroutine_close(co)
		end
		if not ok then
			task.log("cleanup failed", result)
		end
		-- Do not resume a local job or send a reply during shutdown.
		yield_service()
		return
	end
	if ok then
		return
	end
	session_error(co, capture_error(co, result))
	request_from[co] = nil
	request_session[co] = nil
	coroutine_close(co)
end

local coroutine_pool <const> = setmetatable({}, { __mode = "kv" })

-- Tail-call the handler so a suspended task can release its arguments.
local function invoke(f, ...)
	return f(...)
end

-- Receive the handler and its arguments in a single resume.
local function coroutine_loop()
	while true do
		invoke(yield_session())
		request_from[running_thread] = nil
		request_session[running_thread] = nil
		coroutine_pool[#coroutine_pool + 1] = running_thread
	end
end

local function new_thread()
	local i <const> = #coroutine_pool
	local co = coroutine_pool[i]
	if co then
		coroutine_pool[i] = nil
	else
		co = coroutine_create(coroutine_loop)
		assert(coroutine_resume(co))
	end
	return co
end

local function new_request_thread(from, session)
	local co <const> = new_thread()
	request_from[co] = from
	request_session[co] = session
	return co
end

-- Local ready queue

-- Reuse the buffer between bursts, but let GC reclaim it when idle.
local ready_cache <const> = setmetatable({}, { __mode = "v" })
local ready
local ready_head, ready_tail = 1, 1

-- Each record holds a target, a count and two inline arguments.
-- Longer lists use an array in the first argument slot.
local function enqueue(target, ...)
	if not ready then
		ready = ready_cache[1] or {}
		ready_cache[1] = ready
	end
	local i <const> = ready_tail
	local n <const> = select("#", ...)
	ready[i], ready[i + 1] = target, n
	if n <= 2 then
		ready[i + 2], ready[i + 3] = ...
	else
		ready[i + 2] = { ... }
	end
	ready_tail = i + 4
end

local function ready_args()
	local i <const> = ready_head
	local n <const> = ready[i + 1]
	if n == 2 then
		return ready[i + 2], ready[i + 3]
	elseif n == 1 then
		return ready[i + 2]
	elseif n > 2 then
		return table.unpack(ready[i + 2], 1, n)
	end
end

-- Release the record before its task can yield or enqueue more work.
local function dequeue(...)
	local i <const> = ready_head
	ready[i], ready[i + 1], ready[i + 2], ready[i + 3] = nil, nil, nil, nil
	ready_head = i + 4
	if ready_head == ready_tail then
		ready = nil
		ready_head, ready_tail = 1, 1
	end
	return ...
end

-- A broadcast stays at the head. Check outgoing after every waiter.
local function resume_waiter(waiters, ...)
	local i <const> = (waiters.index or 0) + 1
	if waiters[i + 1] then
		waiters.index = i
		return resume_thread(waiters[i], ...)
	end
	return resume_thread(waiters[i], dequeue(...))
end

-- A public handle identifies exactly one task. Receive the arguments at
-- dispatch so a suspended function can release them, and discard its results.
local function fork_entry(func)
	func(yield_session())
end

function task.fork(func, ...)
	local co <const> = coroutine_create(fork_entry)
	assert(coroutine_resume(co, func))
	enqueue(co, ...)
	return co
end

-- A token holds one coroutine until a second waiter needs a list.
local token_waiters <const> = {}

local function wait_interrupt(errobj)
	-- A broadcast shares its arguments. Each waiter extends its own stack.
	local err <const> = {}
	for k, v in pairs(errobj) do
		err[k] = v
	end
	rethrow_error(3, err)
end

local function wait_response(kind, ...)
	if kind == MESSAGE_RESPONSE then
		return ...
	end
	wait_interrupt(...)
end

function task.wait(token)
	if token == nil then
		token = running_thread
	end
	local waiters <const> = token_waiters[token]
	if not waiters then
		token_waiters[token] = running_thread
	elseif type(waiters) == "thread" then
		token_waiters[token] = { waiters, running_thread }
	else
		waiters[#waiters + 1] = running_thread
	end
	return wait_response(yield_session())
end

function task.wakeup(token, ...)
	local waiters <const> = token_waiters[token]
	if waiters then
		enqueue(waiters, MESSAGE_RESPONSE, ...)
		token_waiters[token] = nil
		return true
	end
end

function task.interrupt(token, errobj)
	local waiters <const> = token_waiters[token]
	if waiters then
		local err <const> = capture_error(running_thread, errobj, 4)
		enqueue(waiters, MESSAGE_ERROR, err)
		token_waiters[token] = nil
		return true
	end
end

-- RPC sessions and timers

-- A session routes a reply to a coroutine, a timeout callback or an async request.
local session_waiters <const> = {}
local session_id = 0

-- Packing arguments can reenter Lua through __pairs and start a timer.
-- Claim the ID first, and register the waiter only after submission succeeds.
local function next_session()
	repeat
		session_id = session_id == 0xffffffff and 1 or session_id + 1
	until not session_waiters[session_id]
	return session_id
end

local function delivery_error(address, receipt)
	return string.format("{service:%d} is %s", address, receipt == RECEIPT_BUSY and "busy" or "dead")
end

local function wait_reply(address, session)
	outgoing = session
	session_waiters[session] = running_thread
	local kind <const>, receipt <const>, msg <const> = yield_session()
	if kind == MESSAGE_RESPONSE then
		return native.unpack_payload(msg)
	elseif kind == MESSAGE_ERROR then
		rethrow_error(2, native.unpack_payload(msg))
	else
		-- A rejected request never acquired a reply slot.
		error(delivery_error(address, receipt))
	end
end

function task.call(address, ...)
	local session <const> = next_session()
	native.send_message(address, session, MESSAGE_REQUEST, ...)
	return wait_reply(address, session)
end

local function wait_receipt(address)
	local session <const>, receipt <const> = yield_session(true)
	-- A one-way send ignores a dead target but still reports a full queue.
	if receipt and (session ~= SESSION_SEND_MESSAGE or receipt == RECEIPT_BUSY) then
		error(delivery_error(address, receipt), 0)
	end
end

function task.send(address, ...)
	native.send_message(address, SESSION_SEND_MESSAGE, MESSAGE_REQUEST, ...)
	return wait_receipt(address)
end

function task.sleep(ti)
	local session <const> = next_session()
	local immediate <const> = ti == 0
	native.timer_add(session, ti, immediate)
	session_waiters[session] = running_thread
	if immediate then
		outgoing = true
	end
	yield_session()
end

function task.timeout(ti, func)
	if type(func) ~= "function" then
		error("task.timeout expects a function", 2)
	end
	local session <const> = next_session()
	native.timer_add(session, ti)
	session_waiters[session] = func
end

function task.traceback()
	local lines <const> = {}
	for session, waiter in pairs(session_waiters) do
		lines[#lines + 1] = "Session : " .. tostring(session)
		local kind <const> = type(waiter)
		if kind == "thread" then
			lines[#lines + 1] = debug.traceback(waiter)
		else
			lines[#lines + 1] = kind == "function" and "pending timeout" or "pending async call"
		end
	end
	return table.concat(lines, "\n")
end

-- Async groups

local async_reply, run_jobs
do
	local async <const> = {}
	async.__index = async
	local runner_group <const> = {}
	local pending <const> = {}
	local ALL <const> = 0
	local next_id = 0

	local function check_open(group)
		assert(group._pending, "async group is closed")
	end

	-- The same ID travels in the ready queue for a job or in session_waiters
	-- for an RPC. A request needs no result storage until it completes.
	local function submit(group)
		next_id = next_id + 1
		pending[next_id] = group
		group._pending = group._pending + 1
		return next_id
	end

	local function wake_waiter(group)
		if type(group._waiter) == "thread" then
			enqueue(group._waiter)
			group._waiter = true  -- Already queued, still the only waiter.
		end
	end

	local function finish(group, id, ok, ...)
		pending[id] = nil
		if not group._pending then
			return
		end
		group._pending = group._pending - 1
		if group._target == ALL then
			if not ok and group._err == nil then
				group._err = ...
			end
			if group._pending > 0 then
				return
			end
		else
			-- Link results in completion order. wait(id) can unlink any one
			-- without scanning or disturbing the order seen by select().
			local result <const> = table.pack(ok, ...)
			local tail <const> = group._tail
			group[id] = result
			result.prev = tail
			if tail then
				group[tail].next = id
			else
				group._head = id
			end
			group._tail = id
			if group._target and group._target ~= id then
				return
			end
		end
		wake_waiter(group)
	end

	local function take(group, id)
		local result <const> = group[id]
		if result.prev then
			group[result.prev].next = result.next
		else
			group._head = result.next
		end
		if result.next then
			group[result.next].prev = result.prev
		else
			group._tail = result.prev
		end
		group[id] = nil
		return result
	end

	function async_reply(id, kind, msg, session)
		local group <const> = pending[id]
		if group._timers then
			group._timers[session] = nil
		end
		local ok <const> = kind == MESSAGE_RESPONSE
		if not group._pending or (group._target == ALL and (ok or group._err ~= nil)) then
			native.discard_payload(msg)
			return finish(group, id, true)
		end
		finish(group, id, ok, native.unpack_payload(msg))
	end

	local function take_job(func, ...)
		return dequeue(func, error_handler, ...)
	end

	-- Adjacent group jobs can share a runner, even across groups. If one
	-- suspends, the next job is still queued for another coroutine.
	function run_jobs()
		local id = ready[ready_head]
		local group = pending[id]
		repeat
			runner_group[running_thread] = group
			finish(group, id, xpcall(take_job(ready_args())))
			id = ready and ready[ready_head]
			group = pending[id]
		until not group
		runner_group[running_thread] = nil
	end

	function async:call(address, ...)
		check_open(self)
		local session <const> = next_session()
		native.send_message(address, session, MESSAGE_REQUEST, ...)
		wait_receipt(address)
		local id <const> = submit(self)
		session_waiters[session] = id
		return id
	end

	function async:fork(func, ...)
		check_open(self)
		local id <const> = submit(self)
		enqueue(id, func, ...)
		return id
	end

	function async:timer(ms)
		check_open(self)
		local session <const> = next_session()
		native.timer_add(session, ms)
		local id <const> = submit(self)
		session_waiters[session] = id
		self._timers = self._timers or {}
		-- timer_cancel marks removed sessions true. Posted replies stay false.
		self._timers[session] = false
		return id
	end

	function async:__close()
		-- Outstanding RPCs and ready timers keep their sessions until delivery.
		self._pending, self._err = nil, nil
		if self._timers then
			native.timer_cancel(self._timers)
			for session, cancelled in pairs(self._timers) do
				if cancelled then
					pending[session_waiters[session]] = nil
					session_waiters[session] = nil
				end
			end
			self._timers = nil
		end
		while self._head do
			take(self, self._head)
		end
		wake_waiter(self)
	end

	local function check_wait(group)
		check_open(group)
		-- A local job or an RPC to this service can be part of its own wait.
		local co <const> = running_thread
		local id <const> = request_from[co] == native.id and session_waiters[request_session[co]]
		if runner_group[co] == group or pending[id] == group then
			error("cannot wait for own group", 3)
		end
		assert(not group._waiter, "async batch already has a waiter")
	end

	local function suspend(group, target)
		group._waiter, group._target = running_thread, target
		yield_session()
		group._waiter, group._target = nil, nil
		check_open(group)
	end

	function async:select()
		check_wait(self)
		if not self._head then
			if self._pending == 0 then
				return nil
			end
			suspend(self)
		end
		local id <const> = self._head
		local result <const> = take(self, id)
		if not result[1] and type(result[2]) == "table" then
			setmetatable(result[2], error_mt)
		end
		return id, table.unpack(result, 1, result.n)
	end

	function async:wait(id)
		check_wait(self)
		if id ~= nil then
			if pending[id] == self then
				suspend(self, id)
			end
			assert(type(id) == "number" and self[id], "invalid async request")
			local result <const> = take(self, id)
			if not result[1] then
				rethrow_error(2, result[2])
			end
			return table.unpack(result, 2, result.n)
		end

		while self._head do
			local result <const> = take(self, self._head)
			if not result[1] and self._err == nil then
				self._err = result[2]
			end
		end
		-- More work may be submitted before the queued waiter resumes.
		while self._pending > 0 do
			suspend(self, ALL)
		end
		local err <const> = self._err
		if err ~= nil then
			self._err = nil
			rethrow_error(2, err)
		end
	end

	function task.async()
		return setmetatable({ _pending = 0 }, async)
	end
end

-- Service creation and lookup

-- Children inherit their creator's search paths and initializer at spawn.
local service_path, init_source

function task.addlualib(path)
	package.path = package.path .. ";" .. path .. "/?.lua"
end

function task.addservice(path)
	service_path = service_path .. ";" .. path .. "/?.lua"
end

-- Ordinary bootstrap entries run in the foreground. Other children inherit.
local function spawn(name, item, ...)
	assert(type(name) == "string", "Missing service name")
	local session <const> = next_session()
	native.allocate_service(session, {
		name = name,
		initfunc = init_source,
		service_path = service_path,
		args = table.pack(...),
		lua_path = package.path,
	}, item and not item.unique)
	yield_session(true)
	local address <const>, err <const> = native.load_service(item and item.main_thread)
	if not address then
		yield_session(true) -- Roll back the allocation before reporting the error.
		error(err, 0)
	end
	wait_reply(address, session)
	return address
end

function task.spawn(name, ...)
	return spawn(name, nil, ...)
end

function task.queryservice(name)
	return task.call(SERVICE_ROOT, "queryservice", name)
end

function task.uniqueservice(name, ...)
	return task.call(SERVICE_ROOT, "uniqueservice", name, ...)
end

-- Module loading can yield. Concurrent callers wait for the first loader.

local yieldable_require
do
	local original_require <const> = _G.require
	local loaded <const> = package.loaded
	local loading <const> = {}

	local function find_loader(name)
		local msg = ""
		local searchers <const> = package.searchers
		assert(type(searchers) == "table", "'package.searchers' must be a table")
		for _, searcher in ipairs(searchers) do
			local f <const>, extra <const> = searcher(name)
			if type(f) == "function" then
				return f, extra
			elseif type(f) == "string" then
				msg = msg .. "\n\t" .. f
			end
		end
		error(("module '%s' not found:%s"):format(name, msg), 3)
	end

	local function finish_loading(entry, err)
		loading[entry.name] = nil
		task.wakeup(entry, entry.result, err)
	end

	local loading_mt <const> = { __close = finish_loading }

	local function start_loading(name, co)
		local entry = loading[name]
		if entry then
			if entry.co == co then
				error("circular dependency", 2)
			end
			return nil, task.wait(entry)
		end
		entry = setmetatable({ co = co, name = name }, loading_mt)
		loading[name] = entry
		return entry
	end

	function yieldable_require(name)
		if type(name) == "number" then
			name = tostring(name)
		elseif type(name) ~= "string" then
			return original_require(name)
		end
		local cached <const> = loaded[name]
		if cached then
			return cached
		end
		local co <const>, main <const> = coroutine_running()
		if main then
			return original_require(name)
		end
		local entry <close>, shared <const>, err <const> = start_loading(name, co)
		if not entry then
			-- A later require may already be reloading a false result.
			if shared == nil then
				error(err, 0)
			end
			return shared
		end
		local initfunc <const>, extra <const> = find_loader(name)
		local result <const> = initfunc(name, extra)
		if result ~= nil then
			loaded[name] = result
		elseif loaded[name] == nil then
			loaded[name] = true
		end
		entry.result = loaded[name]
		return entry.result, extra
	end
end

-- Service lifecycle

local quitting = false

function task.quit()
	-- The scheduler fails all unanswered calls when the service retires.
	enqueue(nil, function()
		quitting = true
	end)
end

local handlers

function task.dispatch(methods)
	if methods then
		handlers = handlers or {}
		for name, handler in pairs(methods) do
			if type(handler) == "function" then
				assert(handlers[name] == nil)
				handlers[name] = handler
			end
		end
	end
	return handlers
end

local idle_handler

function task.idle_handler(f)
	idle_handler = f
end

-- Built-in root service

-- Startup lists accept both ordinary arrays and table.pack results.
local function unpack_args(args)
	if args then
		return table.unpack(args, 1, args.n or #args)
	end
end

local function init_root(config)
	task.name = "root"
	local names <const> = {}

	local function start_unique(name, key, ...)
		local ok <const>, address <const> = pcall(spawn, name, key.starting, ...)
		if not ok or not task.service_exists(address) then
			names[name] = nil
			local err <const> = ok and ("Service %s(%d) exited before registration."):format(name, address) or address
			task.interrupt(key, err)
			return
		end
		names[name] = address
		task.wakeup(key, address)
	end

	local function unique(name, item, ...)
		assert(type(name) == "string", "Missing service name")
		local entry = names[name]
		if type(entry) == "number" then
			if task.service_exists(entry) then
				return entry
			end
			entry = nil
		end
		if not entry then
			entry = {}
			names[name] = entry
		end
		if item and not entry.starting then
			entry.starting = item
			enqueue(nil, start_unique, name, entry, ...)
		end
		return task.wait(entry)
	end

	local on_demand <const> = { unique = true }
	task.dispatch {
		uniqueservice = function(name, ...)
			return unique(name, on_demand, ...)
		end,
		queryservice = function(name)
			return unique(name)
		end,
	}

	for _, item in ipairs(config.bootstrap) do
		if item.unique then
			unique(item.name, item, unpack_args(item.args))
		else
			spawn(item.name, item, unpack_args(item.args))
		end
	end
end

-- Service initialization

local function default_loader(name, path)
	local file <const>, err <const> = package.searchpath(name, path)
	if not file then
		return nil, "service not found: " .. name .. "\n" .. err
	end
	return loadfile(file)
end

local function init(msg)
	local config <const> = native.unpack_payload(msg)
	service_path, init_source = config.service_path or "service/?.lua", config.initfunc
	package.path = config.lua_path or package.path
	_G.require = yieldable_require
	if native.id == SERVICE_ROOT then
		return init_root(config)
	end
	task.name = config.name
	local loader <const> = init_source and assert(load(init_source)) or default_loader
	local entry <const> = assert(loader(task.name, service_path))
	if not task.dispatch(entry(unpack_args(config.args))) then
		task.quit()
	end
end

local function start(msg)
	local ok <const>, err <const> = xpcall(init, error_handler, msg)
	if ok then
		send_response()
	else
		task.quit()
		session_error(running_thread, err)
	end
end

-- Message dispatch

local function request(command, ...)
	local handler <const> = handlers[command]
	if not handler then
		error("Unknown request message : " .. tostring(command))
	end
	-- Leave the automatic reply to handle_request. The handler can drop
	-- its decoded arguments even if it blocks before returning.
	return handler(...)
end

local function handle_request(msg)
	send_response(request(native.unpack_payload(msg)))
end

local function schedule_message()
	local from <const>, session <const>, kind <const>, msg <const> = native.recv_message()
	if resumed then
		-- Publish any new timers before entering a blocking I/O poll.
		resumed = false
	elseif not from and idle_handler then
		return resume_thread(new_request_thread(0, 0), idle_handler, 0, 0)
	end
	if kind == MESSAGE_REQUEST then
		resume_thread(new_request_thread(from, session), handle_request, msg)
		return
	elseif not from then
		return
	end

	local waiter <const> = session_waiters[session]
	if not waiter then
		task.log("Unknown response session : ", session, "from", from, "type", kind, native.unpack_payload(msg))
		return
	end
	session_waiters[session] = nil
	local target <const> = type(waiter)
	if target == "thread" then
		resume_thread(waiter, kind, session, msg)
	elseif target == "function" then
		resume_thread(new_thread(), waiter)
	else
		async_reply(waiter, kind, msg, session)
	end
end

local function run()
	while true do
		if outgoing then
			-- Submit the message or sleep(0) reply before running more local work.
			local pending <const> = outgoing
			outgoing = false
			resumed = true
			local session <const>, receipt <const> = yield_service(ready ~= nil or quitting or idle_handler ~= nil)
			-- A rejected reply belongs to a remote session, even if its ID matches a local one.
			if session == pending then
				local co <const> = session_waiters[session]
				session_waiters[session] = nil
				resume_thread(co, nil, receipt)
			end
		elseif ready then
			local target <const> = ready[ready_head]
			local kind <const> = type(target)
			if kind == "number" then
				resume_thread(new_thread(), run_jobs)
			elseif kind == "table" then
				resume_waiter(target, ready_args())
			else
				resume_thread(target or new_thread(), dequeue(ready_args()))
			end
		elseif quitting then
			break
		else
			if not resumed then
				yield_service(idle_handler ~= nil)
			end
			schedule_message()
		end
	end
	log_quit()
end

-- The first request initializes the service and may itself yield.
package.loaded["bee.task"] = task
do
	local from <const>, session <const>, kind <const>, msg <const> = native.recv_message()
	assert(kind == MESSAGE_REQUEST)
	resume_thread(new_request_thread(from, session), start, msg)
end

-- Tail-call the message loop to release the startup frame.
return run()
