// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <string>
#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <sys/stat.h>
#endif

namespace openmeta::detail {

struct FileIdentity {
    uint64_t volume = 0;
    uint64_t file   = 0;

    bool operator==(const FileIdentity& other) const noexcept
    {
        return volume == other.volume && file == other.file;
    }

    bool operator<(const FileIdentity& other) const noexcept
    {
        return volume < other.volume
               || (volume == other.volume && file < other.file);
    }
};

inline bool
get_file_identity(const std::string& path, FileIdentity* out) noexcept
{
    if (path.empty() || !out) {
        return false;
    }
#if defined(_WIN32)
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
    HANDLE handle     = CreateFileA(path.c_str(), 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE
                                        | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, flags, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info {};
    const bool ok = GetFileInformationByHandle(handle, &info) != 0;
    CloseHandle(handle);
    if (!ok) {
        return false;
    }
    out->volume = info.dwVolumeSerialNumber;
    out->file   = (static_cast<uint64_t>(info.nFileIndexHigh) << 32U)
                | static_cast<uint64_t>(info.nFileIndexLow);
    return true;
#else
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) {
        return false;
    }
    out->volume = static_cast<uint64_t>(info.st_dev);
    out->file   = static_cast<uint64_t>(info.st_ino);
    return true;
#endif
}

inline bool
paths_refer_to_same_file(const std::string& a, const std::string& b) noexcept
{
    FileIdentity ai {};
    FileIdentity bi {};
    return get_file_identity(a, &ai) && get_file_identity(b, &bi) && ai == bi;
}

}  // namespace openmeta::detail
