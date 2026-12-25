// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/api.h"

#include <cstddef>
#include <cstdint>
#include <span>

/**
 * \file mapped_file.h
 * \brief Read-only file mapping helper.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

/// Status code for \ref MappedFile operations.
enum class MappedFileStatus : uint8_t {
    Ok,
    OpenFailed,
    StatFailed,
    TooLarge,
    MapFailed,
};

/**
 * \brief Read-only, whole-file memory mapping.
 *
 * This is a utility used by tools/bindings to avoid copying multi-GB files
 * into memory while still exposing a `std::span<const std::byte>` view that
 * OpenMeta's decoders can operate on.
 *
 * The caller must keep the backing file stable while any view is in use.
 * A private mapping is not a snapshot. Truncation can invalidate mapped
 * pages. Copy incoming data into owned storage if writers can modify it.
 * On Windows pass UTF-8 paths. Non-UTF-8 names use the native code page.
 */
class MappedFile final {
public:
    MappedFile() noexcept;
    ~MappedFile() noexcept;

    MappedFile(const MappedFile&)            = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    /// Opens and maps a regular file at \p path (read-only), following symlinks.
    /// Non-regular inputs return OpenFailed. \p max_file_bytes is a hard cap
    /// (0 = unlimited). Type checks apply to the opened descriptor/handle.
    MappedFileStatus open(const char* path,
                          uint64_t max_file_bytes = 0) noexcept;

    /// As open(), reporting the size found on the same handle even for
    /// TooLarge. Sets observed_bytes to zero if no size was available.
    MappedFileStatus open_with_size(const char* path, uint64_t max_file_bytes,
                                    uint64_t& observed_bytes) noexcept;

    /// Unmaps/closes the file (idempotent).
    void close() noexcept;

    bool is_open() const noexcept;
    uint64_t size() const noexcept;
    std::span<const std::byte> bytes() const noexcept;

private:
#if defined(_WIN32)
    void* file_handle_ = nullptr;
    void* map_handle_  = nullptr;
#else
    int fd_ = -1;
#endif
    const std::byte* data_ = nullptr;
    uint64_t size_         = 0;
};

}  // namespace openmeta
OPENMETA_PUBLIC_END
