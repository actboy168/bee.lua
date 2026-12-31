-- Run from the project root after luamake -notest.
local compile = require "compile.lua_lifetime.compile"
local review = require "compile.lua_lifetime.review"

local opt = { out = "build/lua_lifetime", jobs = 6, database = "build/compile_commands.json" }
local i = 1
while arg[i] do
    local key = arg[i]:match "^%-%-(%w+)$"
    if key == "test" or key == "strict" then
        opt[key] = true
    elseif key == "clang" or key == "database" or key == "out" or key == "jobs" or key == "baseline" then
        i = i + 1
        opt[key] = assert(arg[i], "Missing value for --"..key)
    else
        print("luamake lua compile/lua_lifetime.lua [--test] [--strict] [--baseline report.csv] [--clang path] [--jobs n] [--database path] [--out directory]")
        os.exit(key == "help" and 0 or 2, true)
    end
    i = i + 1
end
opt.jobs = assert(math.tointeger(opt.jobs), "Expected an integer for --jobs")
assert(opt.jobs >= 1)
if opt.test then
    require("compile.lua_lifetime.test")(opt)
    return
end

local sources, mode = compile.database(opt.database)
local units = compile.emit(opt, sources)
local rows = review.scan(units)
local report = opt.out.."/report.csv"
local header <const> = "file,line,caller,cleanup,kind,possible,path"
local report_header <const> = header..",mode,assessment"

local function csv(row)
    local fields = { row.file, tostring(row.line), row.caller, row.cleanup, row.kind, row.possible, row.path }
    for j, field in ipairs(fields) do
        if field:find '[,"]' then fields[j] = '"'..field:gsub('"', '""')..'"' end
    end
    return table.concat(fields, ",")
end

-- Ignore line shifts but retain the multiplicity of each call chain.
local function key(line)
    return (line:gsub("\r$", ""):gsub("^([^,]+),%d+,", "%1,"):gsub(":%d+%)", ")"))
end
local baseline = {}
if not opt.strict and not opt.baseline then
    opt.baseline = "compile/lua_lifetime/reviewed.csv"
end
if opt.baseline then
    local fs = require "bee.filesystem"
    assert(fs.absolute(opt.baseline):lexically_normal() ~= fs.absolute(report):lexically_normal(), "Use a separate baseline file")
    local f <close> = assert(io.open(opt.baseline))
    local columns = (f:read "l" or ""):gsub("\r$", "")
    assert(columns == header or columns == report_header, "Unexpected baseline format")
    for record in f:lines() do
        local line, assessment = record, nil
        if columns == report_header then
            line, assessment = record:match "^(.*),%w+,(%w+)\r?$"
            assert(line, "Malformed baseline row")
        end
        -- A destructor seen in a throw build is not an approval for longjmp.
        if assessment ~= "unwinds" then
            local k = key(line)
            baseline[k] = (baseline[k] or 0) + 1
        end
    end
end

local counts = { longjmp = 0, unwinds = 0, boundary = 0, indirect = 0, unknown = 0 }
local reviewed, added = 0, 0
do
    local file <close> = assert(io.open(report, "w"))
    file:write(report_header, "\n")
    for _, row in ipairs(rows) do
        local line = csv(row)
        local assessment = review.assess(row, mode)
        counts[assessment] = counts[assessment] + 1
        file:write(line, ",", mode, ",", assessment, "\n")
        local k = key(line)
        local active = assessment ~= "unwinds"
        local matched = active and (baseline[k] or 0) > 0
        if matched then
            baseline[k] = baseline[k] - 1
            reviewed = reviewed + 1
        elseif active then
            added = added + 1
        end
        if opt.strict or (active and (not matched or assessment ~= "indirect")) then
            local detail = assessment == row.kind and assessment or assessment..", "..row.kind
            print(("%s:%d: [%s%s] %s: %s"):format(row.file, row.line, detail,
                matched and ", reviewed" or "", row.cleanup, row.path))
        end
    end
end
print(("lua_unwind=%s, %d units, %d longjmp, %d unwinds, %d boundary, %d indirect, %d unknown")
    :format(mode, #units, counts.longjmp, counts.unwinds, counts.boundary, counts.indirect, counts.unknown))
print(("%d reviewed, %d to review. %s"):format(reviewed, added, report))
if added > 0 then os.exit(1, true) end
