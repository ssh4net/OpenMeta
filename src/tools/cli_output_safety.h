// SPDX-License-Identifier: Apache-2.0

#pragma once

#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif

#include "../openmeta/crt_file_compat.h"
#include "../openmeta/file_identity_internal.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#    include <fcntl.h>
#    include <io.h>
#    include <sys/stat.h>
#    if defined(_MSC_VER)
#        include <share.h>
#    endif
#else
#    include <fcntl.h>
#    include <unistd.h>
#endif

namespace openmeta::tool_cli {

inline bool
file_exists(const std::string& path) noexcept
{
    std::FILE* file = detail::open_binary_file(path.c_str(), "rb");
    if (!file) {
        return false;
    }
    std::fclose(file);
    return true;
}

inline bool
has_extension(std::string_view path, std::string_view extension) noexcept
{
    if (path.size() < extension.size()) {
        return false;
    }
    const std::string_view tail = path.substr(path.size() - extension.size());
    for (size_t i = 0; i < extension.size(); ++i) {
        const unsigned char actual   = static_cast<unsigned char>(tail[i]);
        const unsigned char expected = static_cast<unsigned char>(extension[i]);
        if (std::tolower(actual) != std::tolower(expected)) {
            return false;
        }
    }
    return true;
}

inline bool
has_output_extension(std::string_view path, bool preview_mode) noexcept
{
    if (has_extension(path, ".xmp")) {
        return !preview_mode;
    }
    return preview_mode
           && (has_extension(path, ".jpg") || has_extension(path, ".jpeg")
               || has_extension(path, ".bin"));
}

inline std::string
with_index_suffix(const std::string& path, uint32_t one_based_index)
{
    const size_t sep   = path.find_last_of("/\\");
    const size_t dot   = path.find_last_of('.');
    const bool has_ext = (dot != std::string::npos)
                         && (sep == std::string::npos || dot > sep);

    const std::string suffix = "_" + std::to_string(one_based_index);
    if (!has_ext) {
        return path + suffix;
    }

    std::string out;
    out.reserve(path.size() + suffix.size());
    out.append(path.data(), dot);
    out.append(suffix);
    out.append(path.data() + dot, path.size() - dot);
    return out;
}

enum class OutputPrepareStatus : uint8_t {
    CreateExclusive,
    OverwriteExisting,
    ExistingWithoutForce,
    AliasesInput,
    IdentityUnavailable,
};

class InputIdentityIndex {
public:
    OutputPrepareStatus
    prepare_output(const std::string& path, bool force,
                   bool inferred_output_path,
                   const std::vector<std::string>& input_paths)
    {
        if (inferred_output_path || !file_exists(path)) {
            return OutputPrepareStatus::CreateExclusive;
        }
        if (!force) {
            return OutputPrepareStatus::ExistingWithoutForce;
        }
        if (!initialize(input_paths)) {
            return OutputPrepareStatus::IdentityUnavailable;
        }

        detail::FileIdentity output_identity {};
        if (!detail::get_file_identity(path, &output_identity)) {
            return OutputPrepareStatus::IdentityUnavailable;
        }
        if (std::binary_search(input_identities_.begin(),
                               input_identities_.end(), output_identity)) {
            return OutputPrepareStatus::AliasesInput;
        }
        return OutputPrepareStatus::OverwriteExisting;
    }

private:
    bool initialize(const std::vector<std::string>& input_paths)
    {
        if (initialized_) {
            return valid_;
        }
        initialized_ = true;
        input_identities_.reserve(input_paths.size());
        for (const std::string& path : input_paths) {
            detail::FileIdentity identity {};
            if (!detail::get_file_identity(path, &identity)) {
                return false;
            }
            input_identities_.push_back(identity);
        }
        std::sort(input_identities_.begin(), input_identities_.end());
        valid_ = true;
        return true;
    }

    bool initialized_ = false;
    bool valid_       = false;
    std::vector<detail::FileIdentity> input_identities_;
};

inline std::FILE*
open_output_file(const std::string& path, bool exclusive_create) noexcept
{
    if (!exclusive_create) {
        return detail::open_binary_file(path.c_str(), "wb");
    }

#if defined(_WIN32)
#    if defined(_MSC_VER)
    int fd                = -1;
    const int open_status = ::_sopen_s(&fd, path.c_str(),
                                       _O_WRONLY | _O_CREAT | _O_EXCL
                                           | _O_BINARY | _O_NOINHERIT,
                                       _SH_DENYNO, _S_IREAD | _S_IWRITE);
    if (open_status != 0) {
        fd = -1;
    }
#    else
    const int fd = ::_open(path.c_str(),
                           _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY
                               | _O_NOINHERIT,
                           _S_IREAD | _S_IWRITE);
#    endif
    if (fd < 0) {
        return nullptr;
    }
    std::FILE* file = ::_fdopen(fd, "wb");
    if (!file) {
        ::_close(fd);
    }
    return file;
#else
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#    if defined(O_CLOEXEC)
    flags |= O_CLOEXEC;
#    endif
#    if defined(O_NOFOLLOW)
    flags |= O_NOFOLLOW;
#    endif
    const int fd = ::open(path.c_str(), flags, 0666);
    if (fd < 0) {
        return nullptr;
    }
    std::FILE* file = ::fdopen(fd, "wb");
    if (!file) {
        ::close(fd);
    }
    return file;
#endif
}

inline bool
write_output_bytes(const std::string& path, std::span<const std::byte> bytes,
                   bool exclusive_create) noexcept
{
    std::FILE* file = open_output_file(path, exclusive_create);
    if (!file) {
        return false;
    }
    size_t written = 0;
    if (!bytes.empty()) {
        written = std::fwrite(bytes.data(), 1, bytes.size(), file);
    }
    const int close_status = std::fclose(file);
    return written == bytes.size() && close_status == 0;
}

}  // namespace openmeta::tool_cli
