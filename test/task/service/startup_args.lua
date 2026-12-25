local task <const> = require "bee.task"
local args <const> = table.pack(...)

if args[1] == "main" then
    assert(package.path == "../../lualib/?.lua")
    assert(args.n == 4 and args[2] == nil and args[3] == false and args[4] == nil)
    task.spawn("startup_args", nil, nil)
    local addr <const> = task.uniqueservice("startup_args", "unique", nil)
    assert(task.call(addr, "path") == package.path)
elseif args[1] == "query" then
    assert(args.n == 1 and package.path == "override/?.lua")
    assert(task.call(task.queryservice("startup_args"), "path") == package.path)
elseif args[1] == "unique" then
    assert(args.n == 2 and args[2] == nil)
    return { path = function() return package.path end }
else
    assert(args.n == 2 and args[1] == nil and args[2] == nil)
end
