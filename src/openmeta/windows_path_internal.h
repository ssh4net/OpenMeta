// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>

#    include <memory>
#    include <new>

namespace openmeta::detail {

// Use the same conversion for identity checks, input, temporary files and
// publication. Prefer UTF-8 (including paths supplied by Python). Retain
// native narrow paths from Windows callers when they are not valid UTF-8.
class WindowsPath final {
public:
    WindowsPath() noexcept = default;
    explicit WindowsPath(const char* path) noexcept { set(path); }

    void set(const char* path) noexcept
    {
        path_ = nullptr;
        long_.reset();
        if (!path || !*path)
            return;
        UINT page = CP_UTF8;
        int count = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, path, -1,
                                        nullptr, 0);
        if (count == 0 && GetLastError() == ERROR_NO_UNICODE_TRANSLATION) {
            page  = CP_ACP;
            count = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, path, -1,
                                        nullptr, 0);
        }
        if (count <= 0 || count > 32767)
            return;
        wchar_t* buffer = local_;
        if (count > MAX_PATH) {
            long_.reset(new (std::nothrow) wchar_t[static_cast<size_t>(count)]);
            if (!long_)
                return;
            buffer = long_.get();
        }
        if (MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, path, -1, buffer,
                                count)
            == count) {
            path_ = buffer;
        }
    }

    WindowsPath(const WindowsPath&)            = delete;
    WindowsPath& operator=(const WindowsPath&) = delete;

    const wchar_t* get() const noexcept { return path_; }

private:
    wchar_t local_[MAX_PATH];
    std::unique_ptr<wchar_t[]> long_;
    const wchar_t* path_ = nullptr;
};

}  // namespace openmeta::detail
#endif
