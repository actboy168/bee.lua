---@meta bee.filesystem.try

local fs = require "bee.filesystem"

---文件系统操作失败时返回 nil、错误消息和系统错误码。成功时保留原结果，无返回值的操作返回 true。
---false 表示未找到、已存在或跳过等正常结果。参数错误、目录遍历及目录条目方法仍抛出异常。
---@class bee.filesystem.try
---@field status fun(p: bee.fspath|string): bee.file_status?, string?, integer?
---@field symlink_status fun(p: bee.fspath|string): bee.file_status?, string?, integer?
---@field exists fun(p: bee.fspath|string): boolean?, string?, integer?
---@field is_directory fun(p: bee.fspath|string): boolean?, string?, integer?
---@field is_regular_file fun(p: bee.fspath|string): boolean?, string?, integer?
---@field file_size fun(p: bee.fspath|string): integer?, string?, integer?
---@field create_directory fun(p: bee.fspath|string): boolean?, string?, integer?
---@field create_directories fun(p: bee.fspath|string): boolean?, string?, integer?
---@field rename fun(from: bee.fspath|string, to: bee.fspath|string): true?, string?, integer?
---@field remove fun(p: bee.fspath|string): boolean?, string?, integer?
---@field remove_all fun(p: bee.fspath|string): integer?, string?, integer?
---@field copy fun(from: bee.fspath|string, to: bee.fspath|string, options?: integer): true?, string?, integer?
---@field copy_file fun(from: bee.fspath|string, to: bee.fspath|string, options?: integer): boolean?, string?, integer?
---@field absolute fun(p: bee.fspath|string): bee.fspath?, string?, integer?
---@field canonical fun(p: bee.fspath|string): bee.fspath?, string?, integer?
---@field relative fun(p: bee.fspath|string, base?: bee.fspath|string): bee.fspath?, string?, integer?
---@field create_symlink fun(target: bee.fspath|string, link: bee.fspath|string): true?, string?, integer?
---@field create_directory_symlink fun(target: bee.fspath|string, link: bee.fspath|string): true?, string?, integer?
---@field create_hard_link fun(target: bee.fspath|string, link: bee.fspath|string): true?, string?, integer?
---@field temp_directory_path fun(): bee.fspath?, string?, integer?
---@field space fun(p: bee.fspath|string): bee.space_info?, string?, integer?
local fstry = {}

fstry.path = fs.path
fstry.pairs = fs.pairs
fstry.pairs_r = fs.pairs_r
fstry.copy_options = fs.copy_options
fstry.perm_options = fs.perm_options
fstry.directory_options = fs.directory_options

---@overload fun(p: bee.fspath|string): true?, string?, integer?
---@return bee.fspath?, string?, integer?
function fstry.current_path()
end

---@overload fun(p: bee.fspath|string, time: integer): true?, string?, integer?
---@param p bee.fspath|string
---@return integer?, string?, integer?
function fstry.last_write_time(p)
end

---@overload fun(p: bee.fspath|string, perms: integer, options?: integer): true?, string?, integer?
---@param p bee.fspath|string
---@return integer?, string?, integer?
function fstry.permissions(p)
end

return fstry
