// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "windows_path_internal.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <utility>

#if defined(_WIN32)
#    include <process.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <sys/stat.h>
#    include <sys/types.h>
#    include <unistd.h>
#endif

namespace openmeta::detail {

enum class AtomicWriteStatus : uint8_t {
    Ok,
    Exists,
    UnsafeTarget,
    IoError,
};

// Stage bytes in the destination directory. The exclusive create selects a
// unique name even for concurrent writers. No destination is opened for write.
class AtomicOutputFile final {
public:
    AtomicOutputFile(std::string path, bool overwrite)
        : path_(std::move(path))
        , overwrite_(overwrite)
    {
    }

    AtomicOutputFile(const AtomicOutputFile&)            = delete;
    AtomicOutputFile& operator=(const AtomicOutputFile&) = delete;

    ~AtomicOutputFile() { discard(); }

    bool write(std::span<const std::byte> bytes) noexcept
    {
        if (!ensure_open())
            return false;
        while (!bytes.empty()) {
#if defined(_WIN32)
            const auto count = static_cast<DWORD>(
                std::min<size_t>(bytes.size(), 0x40000000U));
            DWORD written = 0;
            if (!WriteFile(file_, bytes.data(), count, &written, nullptr)
                || written == 0U) {
                failed_ = true;
                return false;
            }
#else
            const size_t count = std::min(
                bytes.size(),
                static_cast<size_t>(std::numeric_limits<ssize_t>::max()));
            const ssize_t written = ::write(file_, bytes.data(), count);
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0) {
                failed_ = true;
                return false;
            }
#endif
            bytes = bytes.subspan(static_cast<size_t>(written));
        }
        return true;
    }

    AtomicWriteStatus finish() noexcept
    {
        if (!ensure_open())
            return AtomicWriteStatus::IoError;
        finished_         = true;
        const auto status = publish();
        discard();
        return status;
    }

private:
    bool ensure_open() noexcept
    {
        if (failed_ || finished_)
            return false;
        if (staged_)
            return true;
        failed_ = true;
        if (path_.empty() || path_.find('\0') != std::string::npos)
            return false;

#if defined(_WIN32)
        const auto pid = static_cast<unsigned long>(_getpid());
#else
        const auto pid = static_cast<unsigned long>(::getpid());
#endif
        const auto prefix = path_ + ".openmeta-tmp-" + std::to_string(pid)
                            + "-";
        for (uint32_t attempt = 0U; attempt < 128U; ++attempt) {
            temp_ = prefix + std::to_string(attempt);
#if defined(_WIN32)
            native_temp_.set(temp_.c_str());
            if (!native_temp_.get())
                return false;
            file_ = CreateFileW(native_temp_.get(), GENERIC_WRITE, 0, nullptr,
                                CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL
                                    | FILE_FLAG_OPEN_REPARSE_POINT,
                                nullptr);
            if (file_ == INVALID_HANDLE_VALUE) {
                const DWORD error = GetLastError();
                if (error == ERROR_FILE_EXISTS
                    || error == ERROR_ALREADY_EXISTS) {
                    continue;
                }
                return false;
            }
#else
            int flags = O_WRONLY | O_CREAT | O_EXCL;
#    if defined(O_CLOEXEC)
            flags |= O_CLOEXEC;
#    endif
#    if defined(O_NOFOLLOW)
            flags |= O_NOFOLLOW;
#    endif
            file_ = ::open(temp_.c_str(), flags, overwrite_ ? 0600 : 0666);
            if (file_ < 0) {
                if (errno == EEXIST)
                    continue;
                return false;
            }
#endif
            staged_ = true;
            failed_ = false;
            return true;
        }
        return false;
    }

    void discard() noexcept
    {
#if defined(_WIN32)
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
        }
        if (staged_)
            DeleteFileW(native_temp_.get());
#else
        if (file_ >= 0) {
            if (staged_ && still_staged())
                (void)::unlink(temp_.c_str());
            ::close(file_);
            file_ = -1;
        }
#endif
        staged_ = false;
    }

#if defined(_WIN32)
    AtomicWriteStatus publish() noexcept
    {
        const WindowsPath target(path_.c_str());
        if (!target.get() || !FlushFileBuffers(file_)) {
            return AtomicWriteStatus::IoError;
        }
        const bool closed = CloseHandle(file_) != 0;
        file_             = INVALID_HANDLE_VALUE;
        if (!closed)
            return AtomicWriteStatus::IoError;

        const DWORD attrs = GetFileAttributesW(target.get());
        DWORD flags       = MOVEFILE_WRITE_THROUGH;
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            if (!overwrite_)
                return AtomicWriteStatus::Exists;
            if ((attrs
                 & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
                != 0U) {
                return AtomicWriteStatus::UnsafeTarget;
            }
            flags |= MOVEFILE_REPLACE_EXISTING;
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            return AtomicWriteStatus::IoError;
        }
        if (!MoveFileExW(native_temp_.get(), target.get(), flags)) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) {
                return AtomicWriteStatus::Exists;
            }
            return AtomicWriteStatus::IoError;
        }
        staged_ = false;
        return AtomicWriteStatus::Ok;
    }

    WindowsPath native_temp_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
#else
    bool still_staged() const noexcept
    {
        struct stat opened {};
        struct stat named {};
        return ::fstat(file_, &opened) == 0 && S_ISREG(opened.st_mode)
               && ::lstat(temp_.c_str(), &named) == 0
               && named.st_dev == opened.st_dev && named.st_ino == opened.st_ino
               && named.st_nlink == 1 && S_ISREG(named.st_mode);
    }

    bool preserve_permissions(const struct stat& target) const noexcept
    {
        // Preserve ordinary permission bits and identity. Never copy set-ID
        // bits to new content or publish a failed ownership change.
        struct stat info {};
        if (::fstat(file_, &info) != 0)
            return false;
        if ((info.st_uid != target.st_uid || info.st_gid != target.st_gid)
            && ::fchown(file_, target.st_uid, target.st_gid) != 0) {
            return false;
        }
        const mode_t mode = target.st_mode & 0777U;
        return ::fchmod(file_, mode) == 0 && ::fstat(file_, &info) == 0
               && info.st_uid == target.st_uid && info.st_gid == target.st_gid
               && (info.st_mode & 0777U) == mode;
    }

    AtomicWriteStatus publish() noexcept
    {
        struct stat target {};
        const bool exists = ::lstat(path_.c_str(), &target) == 0;
        if (exists) {
            if (!overwrite_)
                return AtomicWriteStatus::Exists;
            if (!S_ISREG(target.st_mode))
                return AtomicWriteStatus::UnsafeTarget;
            if (!preserve_permissions(target))
                return AtomicWriteStatus::IoError;
        } else if (errno != ENOENT) {
            return AtomicWriteStatus::IoError;
        }
        if (::fsync(file_) != 0 || !still_staged())
            return AtomicWriteStatus::IoError;
        if (exists) {
            if (::rename(temp_.c_str(), path_.c_str()) != 0) {
                return AtomicWriteStatus::IoError;
            }
        } else {
#    if defined(__linux__) && defined(RENAME_NOREPLACE) && defined(AT_FDCWD)
            // Publish the complete file on volumes without hard links. A
            // competing creator must still win if it filled the empty path.
            if (::renameat2(AT_FDCWD, temp_.c_str(), AT_FDCWD, path_.c_str(),
                            RENAME_NOREPLACE) == 0) {
                staged_ = false;
                return AtomicWriteStatus::Ok;
            }
            if (errno == EEXIST)
                return AtomicWriteStatus::Exists;
            if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
                return AtomicWriteStatus::IoError;
#    endif
            // The target stays unopened even if neither primitive works.
            if (::link(temp_.c_str(), path_.c_str()) != 0) {
                return errno == EEXIST ? AtomicWriteStatus::Exists
                                       : AtomicWriteStatus::IoError;
            }
            (void)::unlink(temp_.c_str());
        }
        staged_ = false;
        return AtomicWriteStatus::Ok;
    }

    int file_ = -1;
#endif
    std::string path_;
    std::string temp_;
    bool overwrite_ = false;
    bool staged_    = false;
    bool finished_  = false;
    bool failed_    = false;
};

inline AtomicWriteStatus
atomic_write_file_bytes(const std::string& path,
                        std::span<const std::byte> bytes,
                        bool overwrite) noexcept
{
    AtomicOutputFile file(path, overwrite);
    if (!file.write(bytes))
        return AtomicWriteStatus::IoError;
    return file.finish();
}

// Probe the directory entry, including a dangling link, without opening
// the destination for either reading or writing.
inline bool
output_path_exists(const std::string& path) noexcept
{
#if defined(_WIN32)
    const WindowsPath native(path.c_str());
    return native.get()
           && GetFileAttributesW(native.get()) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat entry {};
    return ::lstat(path.c_str(), &entry) == 0;
#endif
}

inline bool
remove_file(const std::string& path) noexcept
{
#if defined(_WIN32)
    const WindowsPath native(path.c_str());
    return native.get() && DeleteFileW(native.get()) != 0;
#else
    return ::unlink(path.c_str()) == 0;
#endif
}

}  // namespace openmeta::detail
