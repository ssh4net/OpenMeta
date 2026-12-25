// SPDX-License-Identifier: Apache-2.0

#pragma once

#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif

#include "../openmeta/atomic_file_internal.h"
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

namespace openmeta::tool_cli {

inline bool
file_exists(const std::string& path) noexcept
{
    return detail::output_path_exists(path);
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

inline bool
write_output_bytes(const std::string& path, std::span<const std::byte> bytes,
                   bool exclusive_create) noexcept
{
    return detail::atomic_write_file_bytes(path, bytes, !exclusive_create)
           == detail::AtomicWriteStatus::Ok;
}

}  // namespace openmeta::tool_cli
