// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
#    include <zlib.h>
#endif

namespace openmeta::detail {

inline TransferStatus
validate_png_iccp_for_edit(std::span<const std::byte> payload,
                           uint8_t color_type) noexcept
{
    if (payload.size() > static_cast<size_t>(0x7FFFFFFFU)) {
        return TransferStatus::Malformed;
    }

    size_t name_size = 0U;
    while (name_size < payload.size() && name_size < 80U
           && payload[name_size] != std::byte { 0U }) {
        ++name_size;
    }
    if (name_size == 0U || name_size > 79U || name_size >= payload.size()
        || payload.size() - name_size < 2U) {
        return TransferStatus::Malformed;
    }

    bool previous_space = false;
    for (size_t index = 0U; index < name_size; ++index) {
        const uint8_t value         = std::to_integer<uint8_t>(payload[index]);
        const bool printable_latin1 = (value >= 32U && value <= 126U)
                                      || value >= 161U;
        const bool is_space = value == static_cast<uint8_t>(' ');
        if (!printable_latin1
            || (is_space
                && (index == 0U || index + 1U == name_size || previous_space))) {
            return TransferStatus::Malformed;
        }
        previous_space = is_space;
    }

    const size_t method_offset = name_size + 1U;
    if (payload[method_offset] != std::byte { 0U }) {
        return TransferStatus::Unsupported;
    }

    const size_t compressed_offset = method_offset + 1U;
    const size_t compressed_size   = payload.size() - compressed_offset;
    if (compressed_size == 0U) {
        return TransferStatus::Malformed;
    }

#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
    if (compressed_size
        > static_cast<size_t>(std::numeric_limits<uInt>::max())) {
        return TransferStatus::Malformed;
    }

    std::array<std::byte, 128U> header {};
    z_stream stream {};
    stream.next_in = reinterpret_cast<Bytef*>(
        const_cast<std::byte*>(payload.data() + compressed_offset));
    stream.avail_in  = static_cast<uInt>(compressed_size);
    stream.next_out  = reinterpret_cast<Bytef*>(header.data());
    stream.avail_out = static_cast<uInt>(header.size());
    if (inflateInit(&stream) != Z_OK) {
        return TransferStatus::InternalError;
    }

    const int inflate_status         = inflate(&stream, Z_NO_FLUSH);
    const size_t header_size         = header.size() - stream.avail_out;
    const uint64_t decompressed_size = stream.total_out;
    inflateEnd(&stream);
    if ((inflate_status != Z_OK && inflate_status != Z_STREAM_END)
        || header_size != header.size()) {
        return TransferStatus::Malformed;
    }

    const uint32_t profile_size
        = (static_cast<uint32_t>(std::to_integer<uint8_t>(header[0U])) << 24U)
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(header[1U])) << 16U)
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(header[2U])) << 8U)
          | static_cast<uint32_t>(std::to_integer<uint8_t>(header[3U]));
    if (profile_size < 132U
        || (inflate_status == Z_STREAM_END
            && decompressed_size < static_cast<uint64_t>(profile_size))
        || std::memcmp(header.data() + 36U, "acsp", 4U) != 0) {
        return TransferStatus::Malformed;
    }

    const bool gray_profile = std::memcmp(header.data() + 16U, "GRAY", 4U) == 0;
    const bool rgb_profile  = std::memcmp(header.data() + 16U, "RGB ", 4U) == 0;
    if ((color_type == 0U || color_type == 4U) && gray_profile) {
        return TransferStatus::Ok;
    }
    if ((color_type == 2U || color_type == 3U || color_type == 6U)
        && rgb_profile) {
        return TransferStatus::Ok;
    }
    if (color_type != 0U && color_type != 2U && color_type != 3U
        && color_type != 4U && color_type != 6U) {
        return TransferStatus::Malformed;
    }
    return TransferStatus::Unsupported;
#else
    (void)color_type;
    return TransferStatus::Unsupported;
#endif
}

}  // namespace openmeta::detail
