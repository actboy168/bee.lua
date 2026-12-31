-- Clang -O0 -gline-tables-only IR. An invoke has a compiler-generated
-- exceptional path. A Lua non-local exit can bypass that path.
local effects = {}
local function classify(kind, names)
    for name in names:gmatch "%S+" do
        effects[name] = kind
    end
end
classify(false, [[
lua_absindex lua_checkstack lua_close lua_copy lua_getallocf lua_getiuservalue
lua_getmetatable lua_gettop lua_getupvalue lua_isinteger lua_isuserdata
lua_isyieldable lua_pushboolean lua_pushinteger lua_pushlightuserdata
lua_pushnil lua_pushnumber lua_pushthread lua_pushvalue lua_rawequal lua_rawget lua_rawgeti
lua_rawgetp lua_rawlen lua_resume lua_rotate lua_sethook lua_setiuservalue
lua_setmetatable lua_toboolean lua_tocfunction lua_tointegerx lua_tonumberx
lua_topointer lua_tothread lua_touserdata lua_type lua_typename lua_xmove
luaL_buffinit luaL_loadbufferx luaL_unref
]])
classify("allocation", [[
lua_createtable lua_newthread lua_newuserdatauv lua_pushcclosure
lua_pushexternalstring lua_pushfstring lua_pushlstring lua_pushstring
lua_rawset lua_rawseti lua_rawsetp lua_tolstring luaL_loadfilex
luaL_addlstring luaL_buffinitsize luaL_newmetatable luaL_prepbuffsize
luaL_pushresult luaL_pushresultsize luaL_testudata luaL_traceback
]])
classify("conditional", "lua_settop lua_closeslot lua_gc lua_warning")
local function effect(name, args)
    if not name:match "^luaL?_" then return end
    local k = args:match " null%)$" == nil
    if name == "lua_pcallk" then return k and "yield" end
    if name == "lua_yieldk" or (name == "lua_callk" and k) then return "yield", "error" end
    if name == "lua_pushcclosure" and args:match " 0%)$" then return end
    if effects[name] == nil then return "error" end
    return effects[name]
end

local function project(path)
    return path:match "^bee/" or path:match "^binding/" or path:match "^bootstrap/"
end

local function metadata(ir)
    local files, scopes, locations = {}, {}, {}
    for id, path in ir:gmatch '\n!(%d+) = !DIFile%(filename: "([^"]+)"' do
        files[id] = path:gsub("\\\\", "/"):gsub("\\", "/"):gsub("^%./", "")
    end
    for id, name, file in ir:gmatch '\n!(%d+) = [^\n]-!DISubprogram%(name: "([^"]*)"[^\n]-file: !(%d+)' do
        scopes[id] = { name = name, file = files[file] }
    end
    for id, line, scope in ir:gmatch "\n!(%d+) = !DILocation%(line: (%d+),[^\n]-scope: !(%d+)" do
        locations[id] = { line = tonumber(line), scope = scopes[scope] }
    end
    return scopes, locations
end

local function target(s)
    local name, args = s:match '@"([^"]+)"(%b())'
    if not name then name, args = s:match "@([%w_.$%-]+)(%b())" end
    if not name and s:find "%%[%w_.]+%(" then return "<indirect>", "" end
    return name, args
end

-- Walk the unwind side only. MSVC uses chains of cleanuppads, other ABIs
-- use landingpads. Keep unknown cleanup shapes visible in the report.
local function cleanup(blocks, label, destructors)
    local actions, seen = {}, {}
    local function add(name)
        if name and not seen[name] then
            seen[name] = true
            actions[#actions+1] = name
        end
    end
    while label and not seen[label] do
        seen[label] = true
        local block = assert(blocks[label], "Missing unwind block "..label)
        label = nil
        for _, s in ipairs(block) do
            if s:find("catchswitch", 1, true) or s:match "^%s+catch " then add("catch") end
            if s:find("call ", 1, true) then
                local name = target(s) or ""
                if destructors[name] then
                    add(destructors[name])
                elseif name:match "^%?%?1" then
                    add("~"..name:sub(4):gsub("^%?%$", ""):match("^[^@]+"))
                elseif name:match "^_Z.*D[012]E" then
                    add("~"..(name:match "%d+([%a_][%a_]*)D[012]E" or "destructor"))
                elseif name == "__std_terminate" or name == "__clang_call_terminate" then
                    add("terminate")
                end
            end
            -- Itanium landing pads often jump to a shared destructor block.
            label = s:match "unwind label %%([%w_.%-]+)" or s:match "^%s+br label %%([%w_.%-]+)" or label
        end
    end
    if #actions == 0 then return "unwind", "unknown" end
    local action = (seen.catch or seen.terminate) and "boundary" or "destructor"
    return table.concat(actions, ", "), action
end

local function calls(body, unit, emit)
    local blocks, block, pending = {}, {}
    for s in body:gmatch "[^\n]+" do
        local label = s:match "^([%w_.%-]+):"
        if label then
            block = {}
            blocks[label] = block
        else
            block[#block+1] = s
        end
        if pending then
            local unwind = s:match "unwind label %%([%w_.%-]+)"
            assert(unwind, unit..": unexpected invoke continuation "..s)
            emit(pending, unwind, s:match "!dbg !(%d+)")
            pending = nil
        else
            local op = s:match "^  %%[%w_.%-]+ = (.+)" or s:match "^  (.+)"
            if op then
                if op:match "^invoke " then
                    pending = op
                elseif op:match "^call " or op:match "tail call " then
                    emit(op, nil, op:match "!dbg !(%d+)")
                end
            end
        end
    end
    assert(not pending, unit..": truncated invoke")
    return blocks
end

local function parse(unit, ir, edges, names)
    local scopes, locations = metadata(ir)
    local internal, destructors = {}, {}
    for signature in ir:gmatch "\ndefine ([^\n]+)" do
        local scope = scopes[signature:match "!dbg !(%d+)"]
        if scope and scope.name:match "^~" then
            destructors[assert(target(signature))] = scope.name
        end
        if signature:match "^internal " or signature:match "^private " then
            local sym = assert(target(signature), unit..": invalid definition")
            internal[sym] = unit..":"..sym
        end
    end
    local count = 0
    for signature, body in ir:gmatch "\ndefine ([^\n]+) {\n(.-)\n}" do
        local scope = scopes[signature:match "!dbg !(%d+)"]
        if scope and project(scope.file) then
            count = count + 1
            local sym = assert(target(signature))
            local caller = internal[sym] or sym
            names[caller] = scope.name
            local start = #edges
            local blocks = calls(body, unit, function(op, label, dbg)
                local name, args = target(op)
                if not name and op:find(" asm ", 1, true) then return end
                assert(name, unit..": unparsed call "..op)
                if name:match "^llvm%." then return end
                local loc = locations[dbg]
                assert(loc or not label, unit..": missing invoke location for "..op)
                local file = loc and loc.scope and loc.scope.file or scope.file
                local first, second = effect(name, args)
                edges[#edges+1] = {
                    from = caller, to = internal[name] or name, file = file,
                    line = loc and loc.line or 0, label = label, first = first, second = second,
                }
            end)
            local occurrences = {}
            for i = start+1, #edges do
                local e = edges[i]
                if e.label then
                    e.cleanup, e.action = cleanup(blocks, e.label, destructors)
                end
                if e.label or e.first then
                    -- CodeView can omit columns. Two calls on one line
                    -- still count separately when comparing baselines.
                    local key = table.concat({ e.to, e.file, e.line }, "\0")
                    e.ordinal = (occurrences[key] or 0) + 1
                    occurrences[key] = e.ordinal
                end
            end
        end
    end
    return count
end

-- Keep one shortest path per pair of unwind site and Lua call site.
-- A helper can contain several calls with exactly the same effect.
local function scan(units)
    local edges, names, count = {}, {}, 0
    for _, path in ipairs(units) do
        local f <close> = assert(io.open(path, "rb"))
        count = count + parse(path, f:read "a", edges, names)
    end
    assert(count > 0, "No project functions found. Check debug paths and Clang version.")
    local reverse = {}
    for _, e in ipairs(edges) do
        local callers = reverse[e.to] or {}
        callers[#callers+1] = e
        reverse[e.to] = callers
    end
    local function location(e)
        return ("%s(%s:%d)"):format(names[e.from], e.file, e.line)
    end
    local rows, seen = {}, {}
    local function record(e, last, step)
        local chain = { location(e) }
        while step do
            chain[#chain+1] = location(step.edge)
            step = step.next
        end
        chain[#chain+1] = last.to
        local kind = last.first or "indirect"
        local row = {
            file = e.file, line = e.line, caller = names[e.from], cleanup = e.cleanup, action = e.action,
            kind = kind, possible = last.second and kind..","..last.second or kind,
            path = table.concat(chain, " -> "),
        }
        -- Inline functions can appear in several translation units.
        local key = table.concat({ e.from, e.to, e.ordinal, last.ordinal, row.path, row.cleanup, row.possible }, "\0")
        if not seen[key] then
            rows[#rows+1] = row
            seen[key] = true
        end
    end
    for _, last in ipairs(edges) do
        if last.cleanup and (last.first or last.to == "<indirect>") then
            record(last, last)
        end
        if last.first and reverse[last.from] then
            local visited = { [last.from] = true }
            local work = { { edge = last } }
            for _, step in ipairs(work) do
                for _, caller in ipairs(reverse[step.edge.from]) do
                    if caller.cleanup then record(caller, last, step) end
                    if not visited[caller.from] and reverse[caller.from] then
                        visited[caller.from] = true
                        work[#work+1] = { edge = caller, next = step }
                    end
                end
            end
        end
    end
    table.sort(rows, function(a, b)
        if a.file ~= b.file then return a.file < b.file end
        if a.line ~= b.line then return a.line < b.line end
        if a.path ~= b.path then return a.path < b.path end
        if a.cleanup ~= b.cleanup then return a.cleanup < b.cleanup end
        return a.possible < b.possible
    end)
    return rows
end

-- This describes the control flow, not ownership. Even a destructor that
-- runs can leave a manually managed resource open.
local function assess(row, mode)
    if row.kind == "indirect" then return "indirect" end
    if row.action ~= "destructor" then return row.action end
    if mode == "throw" then return "unwinds" end
    if mode == "fast" or mode == "longjmp" then return "longjmp" end
    return "unknown"
end

return { scan = scan, project = project, assess = assess }
