// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "windows_path_internal.h"

#include <cstdio>

#if defined(_MSC_VER)
#    include <share.h>
#endif

namespace openmeta::detail {

inline std::FILE* open_binary_file(const char* filename,
                                   const char* mode) noexcept
{
#if defined(_WIN32)
    const WindowsPath path(filename);
    if (!path.get() || !mode)
        return nullptr;
    wchar_t wide_mode[8] {};
    for (size_t i = 0U; mode[i]; ++i) {
        if (i >= 7U)
            return nullptr;
        wide_mode[i] = static_cast<wchar_t>(mode[i]);
    }
#    if defined(_MSC_VER)
    // fopen_s disallows sharing. Keep fopen's read/write sharing behavior.
    return ::_wfsopen(path.get(), wide_mode, _SH_DENYNO);
#    else
    return ::_wfopen(path.get(), wide_mode);
#    endif
#else
    return std::fopen(filename, mode);
#endif
}

}  // namespace openmeta::detail
