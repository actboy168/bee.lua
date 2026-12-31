local fs = require "bee.filesystem"
local platform = require "bee.platform"
local sp = require "bee.subprocess"
local review = require "compile.lua_lifetime.review"

local windows <const> = platform.os == "windows"
local M = {}

local function compiler()
    if windows then
        local vswhere = os.getenv "ProgramFiles(x86)".."/Microsoft Visual Studio/Installer/vswhere.exe"
        if fs.exists(vswhere) then
            local proc <close> = assert(sp.spawn {
                vswhere, "-latest", "-products", "*", "-property", "installationPath",
                "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                stdout = true,
            })
            local home = proc.stdout:read("a"):match "[^\r\n]+"
            if proc:wait() == 0 and home then
                local clang = home.."/VC/Tools/Llvm/x64/bin/clang++.exe"
                if fs.exists(clang) then return clang end
            end
        end
    end
    return "clang++"
end

-- The project uses Ninja's compdb output (flat string fields, one per line).
-- Only forward definitions and include paths. In particular /EHsc would
-- suppress cleanups for calls to extern "C" functions in the analysis build.
local function flags(command)
    local result = {}
    local word = command:gsub('"([^"]*)"', function(s) return (s:gsub(" ", "\0")) end)
    for flag, value in word:gmatch "%s[/-]([DI])(%S+)" do
        result[#result+1] = "-"..flag..value:gsub("\0", " ")
    end
    if windows then
        assert(command:match "/std:c%+%+17", "Expected the MSVC C++17 build")
        result[#result+1] = "-D_MT"
        if command:find("/MD", 1, true) then result[#result+1] = "-D_DLL" end
        if command:find("%s/M[DT]d%f[%W]") then result[#result+1] = "-D_DEBUG" end
    end
    return result
end

-- Check the real build, not Clang's analysis flags. Only the C++ VM and
-- bindings that allow extern "C" calls to unwind can rely on destructors.
local function exceptions(command)
    if command:find("-fno-exceptions", 1, true) or command:find("-fno-cxx-exceptions", 1, true) then
        return false
    end
    if not windows then return true end
    local policy
    for flag in command:gmatch "%s[/-]EH(%S+)" do policy = flag end
    return policy == "sc-" or policy == "s" or policy == "a"
end

local function core(file, command)
    -- A standalone build can also compile the same source for luac.
    if not (command.." "):find "%s[/-]DMAKE_LIB[%s=]" then return end
    if file:match "onelua%.c$" then
        return command:find("%s[/-]DBEE_FAST_SETJMP") and "fast" or "longjmp"
    end
    if file == "3rd/lua-patch/onelua_cpp.cpp" then
        if not exceptions(command) or command:find("%s[/-]DLUA_USE_LONGJMP")
            or command:find("%s[/-]DBEE_FAST_SETJMP") then
            return "unknown"
        end
        return "throw"
    end
end

function M.database(path)
    local sources, entry = {}, {}
    local mode, can_unwind = nil, true
    local fields = { ['"'] = '"', ["\\"] = "\\", ["/"] = "/", n = "\n", r = "\r", t = "\t" }
    for line in io.lines(path) do
        local key, value = line:match '^%s*"(%w+)"%s*:%s*"(.*)",?%s*$'
        if key then
            entry[key] = value:gsub("\\(.)", function(c) return assert(fields[c], "Unexpected escape in compdb") end)
        elseif line:match "^%s*}" then
            local file = assert(entry.file, "Unsupported compilation database"):gsub("\\", "/"):gsub("^%./", "")
            if review.project(file) and file:match "%.cpp$" then
                sources[#sources+1] = { dir = entry.directory, file = file, flags = flags(entry.command) }
                can_unwind = can_unwind and exceptions(entry.command)
            elseif entry.command then
                local vm = core(file, entry.command)
                if vm then mode = mode and mode ~= vm and "unknown" or vm end
            end
            entry = {}
        end
    end
    assert(#sources > 0, "Missing project sources. Run luamake -notest first.")
    if mode == "throw" and not can_unwind then mode = "unknown" end
    return sources, mode or "unknown"
end

function M.emit(opt, sources)
    local exe = opt.clang or compiler()
    local units, active = {}, {}
    fs.create_directories(opt.out)
    local failure
    local function wait()
        local job = table.remove(active, 1)
        if job.process:wait() ~= 0 then failure = "Clang failed for "..job.file end
        job.process:detach()
    end
    for i, source in ipairs(sources) do
        if #active >= opt.jobs then wait() end
        if failure then break end
        local out = fs.absolute(fs.path(opt.out) / (i..".ll")):string()
        local proc, err = sp.spawn {
            exe, "-std=c++17", "-fno-rtti", "-fexceptions", "-fcxx-exceptions",
            "-O0", "-S", "-emit-llvm", "-gline-tables-only", source.flags, source.file, "-o", out,
            cwd = source.dir, searchPath = true, stdout = io.stdout, stderr = io.stderr,
        }
        if not proc then
            failure = ("Cannot run %s (%s). Use --clang <path>."):format(exe, err)
            break
        end
        units[i] = out
        active[#active+1] = { process = proc, file = source.file }
    end
    while #active > 0 do wait() end
    assert(not failure, failure)
    return units
end

return M
