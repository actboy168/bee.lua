#if defined(__linux__) && !defined(_GNU_SOURCE)
#    define _GNU_SOURCE 1
#endif

#include <bee/net/socket.h>
#include <bee/nonstd/format.h>
#include <bee/nonstd/unreachable.h>
#include <bee/subprocess.h>
#include <bee/utility/dynarray.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cassert>
#include <cstring>

#if defined(__APPLE__)
#    include <crt_externs.h>
#    define environ (*_NSGetEnviron())
#else
extern char** environ;
#endif

#if defined(__NetBSD__)
#    include <sys/param.h>
#    if __NetBSD_Version__ < 1003000000 || (__NetBSD_Version__ >= 1100000000 && __NetBSD_Version__ < 1101000000)
#        define BEE_NETBSD_POSIX_SPAWN_BROKEN 1
#    endif
#endif

namespace bee::subprocess {

    namespace {
        using spawn_addchdir_fn = int (*)(posix_spawn_file_actions_t*, const char*);

        spawn_addchdir_fn resolve_spawn_addchdir() noexcept {
            if (void* sym = ::dlsym(RTLD_DEFAULT, "posix_spawn_file_actions_addchdir")) {
                return reinterpret_cast<spawn_addchdir_fn>(sym);
            }
            if (void* sym = ::dlsym(RTLD_DEFAULT, "posix_spawn_file_actions_addchdir_np")) {
                return reinterpret_cast<spawn_addchdir_fn>(sym);
            }
            return nullptr;
        }

        const spawn_addchdir_fn spawn_addchdir = resolve_spawn_addchdir();
    }

    args_t::~args_t() noexcept {
        for (size_t i = 0; i < size(); ++i) {
            delete[] (data_[i]);
        }
    }

    void args_t::mark_error(size_t index) noexcept {
        if (error_ == arg_error::none) {
            error_       = arg_error::contains_nul;
            error_index_ = index;
        }
    }

    void args_t::push(char* str) noexcept {
        data_.emplace_back(str);
    }

    void args_t::push(std::string_view str) noexcept {
        if (str.find('\0') != std::string_view::npos) {
            mark_error(data_.size());
            return;
        }
        dynarray<char> tmp(str.size() + 1);
        memcpy(tmp.data(), str.data(), str.size());
        tmp[str.size()] = '\0';
        data_.emplace_back(tmp.release());
    }

    std::optional<std::string> args_t::error_message() const {
        if (error_ == arg_error::none) {
            return std::nullopt;
        }
        return "argument #" + std::to_string(error_index_ + 1) + " contains NUL";
    }

    void envbuilder::mark_error(std::string_view key, env_error e) noexcept {
        if (error_ == env_error::none) {
            error_     = e;
            error_key_ = std::string(key);
        }
    }

    void envbuilder::set(std::string_view key, std::string_view value) noexcept {
        if (key.find('\0') != std::string_view::npos) {
            mark_error(key, env_error::key_contains_nul);
            return;
        }
        if (key.find('=') != std::string_view::npos) {
            mark_error(key, env_error::key_contains_eq);
            return;
        }
        if (value.find('\0') != std::string_view::npos) {
            mark_error(key, env_error::value_contains_nul);
            return;
        }
        set_env_[key] = value;
    }

    void envbuilder::del(std::string_view key) noexcept {
        if (key.find('\0') != std::string_view::npos) {
            mark_error(key, env_error::key_contains_nul);
            return;
        }
        if (key.find('=') != std::string_view::npos) {
            mark_error(key, env_error::key_contains_eq);
            return;
        }
        set_env_[key] = std::nullopt;
    }

    std::optional<std::string> envbuilder::error_message() const {
        switch (error_) {
        case env_error::none:
            return std::nullopt;
        case env_error::key_contains_nul:
            return "environment variable name contains NUL";
        case env_error::key_contains_eq:
            return "environment variable name contains '='";
        case env_error::value_contains_nul:
            return "value of environment variable '" + error_key_ + "' contains NUL";
        }
        return std::nullopt;
    }

    static void env_append(std::vector<char*>& envs, std::string_view k, std::string_view v) noexcept {
        size_t n = k.size() + v.size() + 2;
        dynarray<char> tmp(n);
        memcpy(tmp.data(), k.data(), k.size());
        tmp[k.size()] = '=';
        memcpy(tmp.data() + k.size() + 1, v.data(), v.size());
        tmp[n - 1] = '\0';
        envs.emplace_back(tmp.release());
    }

    static dynarray<char*> env_release(std::vector<char*>& envs) noexcept {
        envs.emplace_back(nullptr);
        return { envs };
    }

    environment envbuilder::release() noexcept {
        char** es = environ;
        if (es == 0) {
            return nullptr;
        }
        std::vector<char*> envs;
        for (; *es; ++es) {
            std::string_view str = *es;
            auto pos             = str.find('=');
            std::string_view key = str.substr(0, pos);
            std::string_view val = str.substr(pos + 1, str.length());
            auto it              = set_env_.find(key);
            if (it == set_env_.end()) {
                env_append(envs, key, val);
            } else {
                if (it->second.has_value()) {
                    env_append(envs, key, *it->second);
                }
                set_env_.erase(it);
            }
        }
        for (auto& e : set_env_) {
            const auto& key = e.first;
            if (e.second.has_value()) {
                env_append(envs, key, *e.second);
            }
        }
        return env_release(envs);
    }

    spawn::spawn() noexcept {
        fds_[0] = -1;
        fds_[1] = -1;
        fds_[2] = -1;
    }

    void spawn::suspended() noexcept {
#if defined(POSIX_SPAWN_START_SUSPENDED)
        // apple extension
        spawnattr_ |= POSIX_SPAWN_START_SUSPENDED;
#endif
    }

    void spawn::detached() noexcept {
#if defined(POSIX_SPAWN_SETSID)
        // since glibc 2.26
        spawnattr_ |= POSIX_SPAWN_SETSID;
#endif
    }

    file_handle create_nul_file(bool read) noexcept {
        int fd = ::open("/dev/null", read ? O_RDONLY : O_WRONLY);
        if (fd < 0) {
            return file_handle();
        }
        return file_handle::from_native(fd);
    }

    void spawn::redirect(stdio type, file_handle h) noexcept {
        switch (type) {
        case stdio::eInput:
            fds_[0] = h.value();
            break;
        case stdio::eOutput:
            fds_[1] = h.value();
            break;
        case stdio::eError:
            fds_[2] = h.value();
            break;
        default:
            std::unreachable();
        }
    }

    void spawn::env(environment&& env) noexcept {
        env_ = std::move(env);
    }

    bool spawn::fork_exec(args_t& args, path_view cwd) noexcept {
        pid_t pid = fork();
        if (pid == -1) {
            return false;
        }
        if (pid == 0) {
            // if (detached_) {
            //     setsid();
            // }
            for (int i = 0; i < 3; ++i) {
                if (fds_[i] > 0) {
                    if (dup2(fds_[i], i) == -1) {
                        _exit(127);
                    }
                }
            }
            if (env_) {
                environ = env_;
            }
            if (!cwd.empty()) {
                if (chdir(cwd.data())) {
                    _exit(127);
                }
            }
            // if (suspended_) {
            //     ::kill(getpid(), SIGSTOP);
            // }
            execvp(args[0], args.data());
            _exit(127);
        }
        pid_ = pid;
        for (int i = 0; i < 3; ++i) {
            if (fds_[i] > 0) {
                close(fds_[i]);
            }
        }
        return true;
    }

    bool spawn::exec(args_t& args, path_view cwd) noexcept {
        if (args.size() == 0) {
            return false;
        }
        args.push(nullptr);

#if defined(BEE_NETBSD_POSIX_SPAWN_BROKEN)
        // NetBSD 旧版本的 posix_spawn 存在挂死/栈基址缺陷（PR kern/59175、kern/60653），
        // 10.3 与 11.1 已修复，旧版本回退到 fork/exec。
        return fork_exec(args, cwd);
#endif

        if (!cwd.empty() && !spawn_addchdir) {
            return fork_exec(args, cwd);
        }

        posix_spawn_file_actions_t actions;
        if (int err = posix_spawn_file_actions_init(&actions)) {
            errno = err;
            return false;
        }
        char** arguments = args.data();
        if (!cwd.empty()) {
            if (int err = spawn_addchdir(&actions, cwd.data())) {
                posix_spawn_file_actions_destroy(&actions);
                errno = err;
                return false;
            }
        }
        pid_t pid;
        for (int i = 0; i < 3; ++i) {
            if (fds_[i] > 0) {
                if (int err = posix_spawn_file_actions_adddup2(&actions, fds_[i], i)) {
                    posix_spawn_file_actions_destroy(&actions);
                    errno = err;
                    return false;
                }
            }
        }
        posix_spawnattr_t attr;
        if (int err = posix_spawnattr_init(&attr)) {
            posix_spawn_file_actions_destroy(&actions);
            errno = err;
            return false;
        }
        if (int err = posix_spawnattr_setflags(&attr, spawnattr_)) {
            posix_spawn_file_actions_destroy(&actions);
            posix_spawnattr_destroy(&attr);
            errno = err;
            return false;
        }
        if (int err = posix_spawnp(&pid, arguments[0], &actions, &attr, arguments, env_)) {
            posix_spawn_file_actions_destroy(&actions);
            posix_spawnattr_destroy(&attr);
            errno = err;
            return false;
        }
        posix_spawn_file_actions_destroy(&actions);
        posix_spawnattr_destroy(&attr);
        pid_ = pid;
        for (int i = 0; i < 3; ++i) {
            if (fds_[i] > 0) {
                close(fds_[i]);
            }
        }
        return true;
    }

    process::process(spawn& spawn) noexcept
        : pid(spawn.pid_) {}

    process::~process() noexcept {
        detach();
    }

    bool process::detach() noexcept {
        if (pid == -1) {
            return true;
        }
        if (!is_running()) {
            pid = -1;
            return true;
        }
        return false;
    }

    process_id process::get_id() const noexcept {
        return pid;
    }

    process_handle process::native_handle() const noexcept {
        return pid;
    }

    bool process::kill(int signum) noexcept {
        return 0 == ::kill(pid, signum);
    }

    static uint32_t make_status(int status) noexcept {
        if (WIFEXITED(status)) {
            return WEXITSTATUS(status);
        }
        if (WIFSIGNALED(status)) {
            return WTERMSIG(status) << 8;
        }
        return 0;
    }

    bool process::is_running() noexcept {
        if (status) {
            return false;
        }
        int stat;
        int r = ::waitpid(pid, &stat, WNOHANG);
        if (r == 0) {
            return true;
        }
        if (r == -1) {
            return false;
        }
        status = make_status(stat);
        return false;
    }

    std::optional<uint32_t> process::wait() noexcept {
        if (status) {
            return status;
        }
        int r, stat;
        do
            r = ::waitpid(pid, &stat, 0);
        while (r == -1 && errno == EINTR);
        if (r == -1) {
            return std::nullopt;
        }
        status = make_status(stat);
        return status;
    }

    bool process::resume() noexcept {
        return kill(SIGCONT);
    }

    namespace pipe {
        open_result open() noexcept {
            net::fd_t fds[2];
            if (!net::socket::pair(fds, net::socket::fd_flags::none)) {
                return { {}, {} };
            }
            return {
                file_handle::from_native(fds[0]),
                file_handle::from_native(fds[1])
            };
        }
        int peek(file_handle h) noexcept {
            char tmp[256];
            int rc = recv(h.value(), tmp, sizeof(tmp), MSG_PEEK | MSG_DONTWAIT);
            if (rc == 0) {
                return -1;
            } else if (rc < 0) {
                if (errno == EAGAIN || errno == EINTR) {
                    return 0;
                }
                return -1;
            }
            return rc;
        }

        read_status read(file_handle h, int& result, char* buf, int len) noexcept {
            // Unlike MSG_PEEK, poll also works on stdin redirected from a pipe.
            pollfd fd { h.value(), POLLIN, 0 };
            int ready = ::poll(&fd, 1, 0);
            if (ready == 0) {
                return read_status::wait;
            }
            if (ready > 0) {
                // Drain any pending bytes before reporting EOF on POLLHUP.
                auto n = ::read(fd.fd, buf, static_cast<size_t>(len));
                if (n >= 0) {
                    result = static_cast<int>(n);
                    return n == 0 ? read_status::close : read_status::success;
                }
            }
            result = errno;
            if (result == EAGAIN || result == EWOULDBLOCK || result == EINTR) {
                return read_status::wait;
            }
            return read_status::failed;
        }
    }
}
