---@meta bee.async

---异步I/O库
---跨平台的异步I/O API，在macOS上使用GCD实现，在Windows上使用IOCP实现，在Linux上使用io_uring/epoll实现
---@class bee.async
---@field SUCCESS integer 操作成功
---@field CLOSE integer 连接关闭
---@field ERROR integer 操作错误
---@field CANCEL integer 操作取消
---@field OP_READ integer 流式读操作
---@field OP_WRITE integer writebuf 写操作
---@field OP_ACCEPT integer accept 操作
---@field OP_CONNECT integer connect 操作
---@field OP_FILE_READ integer 文件读操作
---@field OP_FILE_WRITE integer 文件写操作
---@field OP_POLL integer poll 操作
---@field OP_EVENT integer 持久事件通知，返回关联时传入的 udata
local async = {}

---异步I/O实例对象
---@class bee.async.fd
local asfd = {}

---为 socket 创建接收缓冲区，绑定到当前异步 I/O 实例。
---@param fd bee.socket.fd
---@param bufsize integer 环形缓冲区大小，向上取整到 2 的幂，最小 16
---@param udata any 每次 OP_READ 返回的用户数据
---@return bee.async.readbuf
function asfd:readbuf(fd, bufsize, udata)
end

---为 socket 创建发送队列，绑定到当前异步 I/O 实例。
---@param fd bee.socket.fd
---@param udata any 每次 OP_WRITE 返回的用户数据
---@return bee.async.writebuf
function asfd:writebuf(fd, udata)
end

---提交异步 accept 操作，支持 TCP 和 Unix 域套接字。
---@param listen_fd bee.socket.fd 监听 socket 对象
---@param udata any 用户自定义数据，completion 时原样返回
---@return boolean? # 成功返回true，失败返回nil
---@return string? # 错误消息
---@return integer? code # 系统错误码
function asfd:submit_accept(listen_fd, udata)
end

---提交异步连接。提交成功后，即使调用 cancel，也会收到且只收到一次 OP_CONNECT。
---取消成功时状态为 CANCEL，若连接已完成则返回原结果。
---连接 Unix 域套接字时使用 submit_connect(fd, socket.endpoint("unix", path), udata)。
---@param fd bee.socket.fd socket 对象
---@param host string 目标主机名或IP地址
---@param port integer 目标端口号
---@param udata any 用户自定义数据，completion 时原样返回
---@return boolean? # 成功返回true，失败返回nil
---@return string? # 错误消息
---@return integer? code # 系统错误码
---@overload fun(self: bee.async.fd, fd: bee.socket.fd, ep: bee.endpoint, udata: any): boolean?, string?, integer?
function asfd:submit_connect(fd, host, port, udata)
end

---将文件关联到当前异步I/O实例（仅 Windows/IOCP）
---Windows 下会就地替换传入文件对象的底层句柄为 overlapped/IOCP 关联句柄
---必须在首次提交文件 I/O 操作之前调用；非 Windows 平台为 no-op 并直接返回 true
---@param fd file* 原始文件对象（通过 io.open 获取；调用后原对象被就地更新）
---@return boolean? # 成功返回true，失败返回nil
---@return string? # 错误消息
function asfd:associate_file(fd)
end

---提交异步文件读操作，循环停止后返回 nil 和错误消息
---@param fd file* 文件对象
---@param len integer 读取长度，须为正数
---@param offset? integer 文件偏移量，默认为0
---@param udata any 用户自定义数据，completion 时原样返回
---@return boolean? # 成功返回true，失败返回nil
---@return string? # 错误消息
function asfd:submit_file_read(fd, len, offset, udata)
end

---提交异步文件写操作，循环停止后返回 nil 和错误消息
---@param fd file* 文件对象
---@param data string 要写入的数据
---@param offset? integer 文件偏移量，默认为0
---@param udata any 用户自定义数据，completion 时原样返回
---@return boolean? # 成功返回true，失败返回nil
---@return string? # 错误消息
function asfd:submit_file_write(fd, data, offset, udata)
end

---提交异步 poll 操作
---仅监听 fd 的可读性，不消费任何数据。当 fd 变为可读时产生一次 completion。
---适用于监听 channel 的 ev fd，收到通知后由调用方自行调用 channel:pop() 消费数据。
---@param fd bee.socket.fd|lightuserdata socket 对象或 channel:fd() 返回的 fd
---@param udata any 用户自定义数据，completion 时原样返回
---@return boolean? # 成功返回true，失败返回nil
---@return string? # 错误消息
---@return integer? code # 系统错误码
function asfd:submit_poll(fd, udata)
end

---创建一个可在关联前置位的事件。
---@return bee.async.event
function async.event()
end

---@class bee.async.event
local event = {}

---置位事件。多次置位合并为一次通知，交付后可再次置位。
---@return boolean # 通知成功或已置位时返回 true，系统通知失败时返回 false
function event:set()
end

---将 socket 或事件关联到当前异步 I/O 实例。
---Windows 上的 socket 和通道 fd 需要在首次提交 I/O 前关联，重复关联到同一实例会成功。
---Windows 上由 OP_ACCEPT 返回的 socket 已关联到当前实例，关闭前无法转移到其他实例。
---一个实例可同时监听多个事件，每个事件同一时刻只能关联一个实例。
---每次通知由 wait 或 poll 返回 OP_EVENT、udata、SUCCESS、0、0，关联持续到 cancel 或 stop。
---@param fd bee.socket.fd|lightuserdata socket 对象或 channel:fd() 返回的 fd
---@overload fun(self: bee.async.fd, ev: bee.async.event, udata?: any): boolean
---@return boolean # 关联成功时返回 true，重复关联事件或关联失败时返回 false
function asfd:associate(fd)
end

---取消 socket 上的待处理 I/O，或解除事件与当前实例的关联。
---已提交的读写在取出完成通知前仍占用缓冲区，已完成的操作可能返回原结果。
---尚未由 wait 或 poll 取出的事件保留置位状态，可以重新关联。
---@param fd bee.socket.fd|lightuserdata|bee.async.event socket 对象、channel:fd() 返回的 fd 或事件
function asfd:cancel(fd)
end

---轮询已完成的I/O事件（非阻塞）
---accept 操作完成时第四个返回值为新的 socket userdata，file_read 完成时为读取到的字符串数据，其他操作为 bytes_transferred
---@return fun(): integer, any, integer, integer|bee.socket.fd|string, integer # 迭代器，产生 (op, udata, status, bytes_transferred|accepted_socket|read_data, error_code)
function asfd:poll()
end

---等待已完成的I/O事件（阻塞）
---accept 操作完成时第四个返回值为新的 socket userdata，file_read 完成时为读取到的字符串数据，其他操作为 bytes_transferred
---@param timeout? integer 超时时间，单位为毫秒，-1表示无限等待
---@return fun(): integer, any, integer, integer|bee.socket.fd|string, integer # 迭代器，产生 (op, udata, status, bytes_transferred|accepted_socket|read_data, error_code)
function asfd:wait(timeout)
end

---停止异步实例，解除事件关联。已绑定的缓冲区不能再提交，socket 仍由调用方关闭。
---@return boolean
function asfd:stop()
end

---@class bee.async.writebuf
local writebuf = {}

---追加字符串，可在提交前合并多段数据，也可在发送过程中继续追加。
---@param data string
---@return integer # 追加后队列持有的字符串总字节数
function writebuf:write(data)
end

---开始发送。部分写和发送中追加的数据自动续写，排空或失败时返回一次 OP_WRITE，字节数为 0。
---@return boolean? # 成功提交返回 true，队列为空或已有在途写返回 false，提交失败返回 nil
---@return string? # 提交失败时的错误消息
---@return integer? code # 系统错误码
function writebuf:submit()
end

---返回当前缓冲队列中的总字节数
---@return integer
function writebuf:buffered()
end

---清空尚未提交的队列。发送过程中不能清空。
function writebuf:close()
end

---@class bee.async.readbuf
local readbuf = {}

---向环形缓冲区的空闲区域提交一次读取，完成时返回 OP_READ 和本次读取的字节数。
---@return boolean? # 成功提交返回 true，缓冲区已满或已有在途读返回 false，提交失败返回 nil
---@return string? # 提交失败时的错误消息
---@return integer? code # 系统错误码
function readbuf:submit()
end

---从 ring buffer 读取数据
---@param n? integer 读取字节数，nil 表示读取全部可用数据
---@return string? # 成功返回数据字符串，数据不足返回 nil
function readbuf:read(n)
end

---从 ring buffer 读取一行（含末尾分隔符）
---@param sep? string 行分隔符，默认为 "\r\n"
---@return string? # 找到分隔符则返回该行（含分隔符），否则返回 nil
function readbuf:readline(sep)
end

---创建异步I/O实例
---@param max_completions? integer 最大完成事件数量，默认为64
---@return bee.async.fd? # 异步I/O实例
---@return string? # 错误消息
function async.create(max_completions)
end

return async
