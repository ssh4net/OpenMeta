// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>
#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    include <windows.h>
#else
#    include <sys/stat.h>
#endif

namespace openmeta::detail {

inline bool
paths_refer_to_same_file(const std::string& a, const std::string& b) noexcept
{
    if (a.empty() || b.empty()) {
        return false;
    }
#if defined(_WIN32)
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
    HANDLE ah         = CreateFileA(a.c_str(), 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE
                                        | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, flags, nullptr);
    if (ah == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE bh = CreateFileA(b.c_str(), 0,
                            FILE_SHARE_READ | FILE_SHARE_WRITE
                                | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, flags, nullptr);
    if (bh == INVALID_HANDLE_VALUE) {
        CloseHandle(ah);
        return false;
    }
    BY_HANDLE_FILE_INFORMATION ai {};
    BY_HANDLE_FILE_INFORMATION bi {};
    const bool ok = GetFileInformationByHandle(ah, &ai) != 0
                    && GetFileInformationByHandle(bh, &bi) != 0;
    CloseHandle(ah);
    CloseHandle(bh);
    return ok && ai.dwVolumeSerialNumber == bi.dwVolumeSerialNumber
           && ai.nFileIndexHigh == bi.nFileIndexHigh
           && ai.nFileIndexLow == bi.nFileIndexLow;
#else
    struct stat as {};
    struct stat bs {};
    return ::stat(a.c_str(), &as) == 0 && ::stat(b.c_str(), &bs) == 0
           && as.st_dev == bs.st_dev && as.st_ino == bs.st_ino;
#endif
}

}  // namespace openmeta::detail
