// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdio>

#if defined(_MSC_VER)
#    include <share.h>
#endif

namespace openmeta::detail {

inline std::FILE* open_binary_file(const char* filename,
                                   const char* mode) noexcept
{
#if defined(_MSC_VER)
    // fopen_s disallows sharing; keep fopen's read/write sharing behavior.
    return ::_fsopen(filename, mode, _SH_DENYNO);
#else
    return std::fopen(filename, mode);
#endif
}

}  // namespace openmeta::detail
