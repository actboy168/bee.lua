#include <bee/async/async.h>
#include <bee/filewatch/filewatch.h>
#include <bee/win/wtf8.h>

#include <array>
#include <cassert>

namespace bee::filewatch {
    // A directory keeps its own buffer and at most one outstanding read.
    // A cancelled read stays alive until its completion packet is consumed.
    class task : public async::async::native_request {
    public:
        task(watch& w, const std::wstring& path) noexcept
            : native_request {}
            , owner(&w)
            , name(path) {
            finish = on_complete;
            if (name.back() != L'/') name += L'/';
        }

        ~task() {
            assert(!pending);
            if (dir != INVALID_HANDLE_VALUE) CloseHandle(dir);
        }

        bool open() noexcept {
            dir = CreateFileW(name.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
            if (dir == INVALID_HANDLE_VALUE) return false;
            if (owner->m_loop) return owner->m_loop->associate_native(dir);
            return start();
        }

        bool start() noexcept {
            assert(!pending);
            Internal = InternalHigh = 0;
            constexpr DWORD mask    = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                   FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;
            if (!ReadDirectoryChangesW(dir, data.data(), static_cast<DWORD>(data.size()), owner->m_recursive, mask, nullptr, this, nullptr)) return false;
            pending = true;
            if (owner->m_loop) owner->m_loop->submitted_native();
            return true;
        }

        void poll() noexcept {
            if (!owner->m_loop) {
                if (!pending) return;
                const BOOL ok = GetOverlappedResult(dir, this, &bytes, FALSE);
                error         = ok ? ERROR_SUCCESS : GetLastError();
                if (error == ERROR_IO_INCOMPLETE) return;
                pending = false;
            }
            owner->event_update(*this, bytes, error);
            if (!owner->m_loop && (!error || error == ERROR_NOTIFY_ENUM_DIR)) start();
        }

        static bool on_complete(native_request* request, DWORD bytes, DWORD error, async::io_completion& out) noexcept {
            auto* t    = static_cast<task*>(request);
            t->pending = false;
            if (!t->owner) {
                delete t;
                return false;
            }
            // Defer path conversion to changes(), outside the IOCP drain.
            t->bytes = bytes;
            t->error = error;
            out      = { t->owner->m_id, async::async_status::success, async::async_op::event, 0, 0 };
            return true;
        }

        watch* owner;
        std::wstring name;
        HANDLE dir   = INVALID_HANDLE_VALUE;
        bool pending = false;
        DWORD bytes  = 0;
        DWORD error  = ERROR_SUCCESS;
        alignas(DWORD) std::array<std::byte, 16 * 1024> data;
    };

    watch::watch() noexcept = default;

    watch::~watch() noexcept {
        stop();
    }

    void watch::stop() noexcept {
        for (auto& t : m_tasks) {
            if (!t->pending) continue;
            CancelIoEx(t->dir, t.get());
            if (m_loop) {
                t->owner = nullptr;
                t.release();  // The completion port retires the request.
            } else {
                // Exactly one request uses this directory handle.
                DWORD bytes;
                GetOverlappedResult(t->dir, t.get(), &bytes, TRUE);
                t->pending = false;
            }
        }
        m_tasks.clear();
        m_loop = nullptr;
    }

    void watch::add(const string_type& path) noexcept {
        if (path.empty()) return;
        auto t = std::make_unique<task>(*this, path);
        if (t->open()) m_tasks.push_back(std::move(t));
    }

    bool watch::arm() noexcept {
        return !m_tasks.empty() && m_tasks.front()->start();
    }

    void watch::poll() noexcept {
        for (auto& t : m_tasks) t->poll();
    }

    void watch::set_recursive(bool enable) noexcept {
        m_recursive = enable;
    }

    bool watch::set_follow_symlinks(bool) noexcept {
        return false;
    }

    bool watch::set_filter(filter) noexcept {
        return false;
    }

    void watch::event_update(task& t, size_t bytes, DWORD error) noexcept {
        if (error != ERROR_SUCCESS || bytes == 0 || bytes > t.data.size()) {
            enqueue(notify::flag::rescan, {});
            return;
        }
        auto* p = t.data.data();
        for (;;) {
            constexpr size_t header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
            if (bytes < header) break;
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(p);
            if (info->FileNameLength > bytes - header || info->FileNameLength % sizeof(wchar_t) != 0) break;
            const auto flag = info->Action == FILE_ACTION_MODIFIED ? notify::flag::modify : notify::flag::rename;
            std::wstring path(t.name);
            path.append(info->FileName, info->FileNameLength / sizeof(wchar_t));
            enqueue(flag, wtf8::w2u(path));
            const DWORD next = info->NextEntryOffset;
            if (next == 0) return;
            if (next < header || next > bytes || next % alignof(DWORD) != 0) break;
            p += next;
            bytes -= next;
        }
        enqueue(notify::flag::rescan, {});
    }
}
