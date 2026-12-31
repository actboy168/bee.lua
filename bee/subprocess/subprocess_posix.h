#pragma once

#include <bee/subprocess/common.h>
#include <bee/utility/path_view.h>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bee::subprocess {
    enum class env_error {
        none,
        key_contains_nul,
        key_contains_eq,
        value_contains_nul,
    };

    class envbuilder {
    public:
        void set(std::string_view key, std::string_view value) noexcept;
        void del(std::string_view key) noexcept;
        environment release() noexcept;
        std::optional<std::string> error_message() const;

    private:
        void mark_error(std::string_view key, env_error e) noexcept;

        std::map<std::string_view, std::optional<std::string_view>> set_env_;
        std::string error_key_;
        env_error error_ = env_error::none;
    };

    using process_id     = pid_t;
    using process_handle = pid_t;

    class spawn;
    class process {
    public:
        process(spawn& spawn) noexcept;
        ~process() noexcept;
        bool detach() noexcept;
        process_id get_id() const noexcept;
        process_handle native_handle() const noexcept;
        bool kill(int signum) noexcept;
        bool is_running() noexcept;
        std::optional<uint32_t> wait() noexcept;
        bool resume() noexcept;
        pid_t pid;
        std::optional<uint32_t> status;
    };

    enum class arg_error {
        none,
        contains_nul,
    };

    struct args_t {
        ~args_t() noexcept;
        void push(char* str) noexcept;
        void push(std::string_view str) noexcept;
        char*& operator[](size_t i) noexcept {
            return data_[i];
        }
        char* const& operator[](size_t i) const noexcept {
            return data_[i];
        }
        char* const* data() const noexcept {
            return data_.data();
        }
        char** data() noexcept {
            return data_.data();
        }
        size_t size() const noexcept {
            return data_.size();
        }

        std::optional<std::string> error_message() const;

    private:
        void mark_error(size_t index) noexcept;

        std::vector<char*> data_;
        arg_error error_    = arg_error::none;
        size_t error_index_ = 0;
    };

    file_handle create_nul_file(bool read) noexcept;

    class spawn {
        friend class process;

    public:
        spawn() noexcept;
        ~spawn() noexcept;
        void suspended() noexcept;
        void detached() noexcept;
        void redirect(stdio type, file_handle f) noexcept;
        void env(environment&& env) noexcept;
        bool exec(args_t& args, path_view cwd) noexcept;

    private:
        bool fork_exec(args_t& args, path_view cwd) noexcept;

        environment env_ = nullptr;
        int fds_[3];
        pid_t pid_       = -1;
        short spawnattr_ = 0;
    };
}
