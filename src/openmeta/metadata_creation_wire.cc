// SPDX-License-Identifier: Apache-2.0

#include "metadata_creation_wire_internal.h"

#include "openmeta/container_scan.h"
#include "openmeta/metadata_transfer.h"

#include <array>
#include <cstdint>
#include <cstring>

namespace openmeta::detail {
namespace {

    enum class WireFormat : uint8_t { Png, Webp };
    enum class WalkStatus : uint8_t { Invalid, Done, Chunk };

    struct Chunk final {
        size_t offset      = 0U;
        size_t size        = 0U;
        size_t data_offset = 0U;
        size_t data_size   = 0U;
        uint32_t type      = 0U;
    };

    struct Cursor final {
        std::span<const std::byte> bytes;
        WireFormat format  = WireFormat::Png;
        size_t offset      = 0U;
        size_t end         = 0U;
        size_t exif_count  = 0U;
        size_t xmp_count   = 0U;
        uint8_t vp8x_flags = 0U;
        bool simple        = false;
        bool saw_iend      = false;
    };

    bool read_u32_be(std::span<const std::byte> bytes, size_t offset,
                     uint32_t* value) noexcept
    {
        if (value == nullptr || offset > bytes.size()
            || bytes.size() - offset < 4U) {
            return false;
        }
        *value = (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset]))
                  << 24U)
                 | (static_cast<uint32_t>(
                        std::to_integer<uint8_t>(bytes[offset + 1U]))
                    << 16U)
                 | (static_cast<uint32_t>(
                        std::to_integer<uint8_t>(bytes[offset + 2U]))
                    << 8U)
                 | static_cast<uint32_t>(
                     std::to_integer<uint8_t>(bytes[offset + 3U]));
        return true;
    }

    bool read_u32_le(std::span<const std::byte> bytes, size_t offset,
                     uint32_t* value) noexcept
    {
        if (value == nullptr || offset > bytes.size()
            || bytes.size() - offset < 4U) {
            return false;
        }
        *value = static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset]))
                 | (static_cast<uint32_t>(
                        std::to_integer<uint8_t>(bytes[offset + 1U]))
                    << 8U)
                 | (static_cast<uint32_t>(
                        std::to_integer<uint8_t>(bytes[offset + 2U]))
                    << 16U)
                 | (static_cast<uint32_t>(
                        std::to_integer<uint8_t>(bytes[offset + 3U]))
                    << 24U);
        return true;
    }

    bool parse_chunk(const Cursor& cursor, size_t offset, Chunk* chunk) noexcept
    {
        const std::span<const std::byte> bytes = cursor.bytes;
        if (chunk == nullptr || offset > cursor.end
            || cursor.end > bytes.size()) {
            return false;
        }

        uint32_t data_size = 0U;
        uint32_t type      = 0U;
        uint64_t total     = 0U;
        if (cursor.format == WireFormat::Png) {
            if (cursor.end - offset < 12U
                || !read_u32_be(bytes, offset, &data_size)
                || !read_u32_be(bytes, offset + 4U, &type)) {
                return false;
            }
            total = 12U + static_cast<uint64_t>(data_size);
        } else {
            if (cursor.end - offset < 8U || !read_u32_be(bytes, offset, &type)
                || !read_u32_le(bytes, offset + 4U, &data_size)) {
                return false;
            }
            total = 8U + static_cast<uint64_t>(data_size)
                    + static_cast<uint64_t>(data_size & 1U);
        }
        if (total > static_cast<uint64_t>(cursor.end - offset)) {
            return false;
        }
        chunk->offset      = offset;
        chunk->size        = static_cast<size_t>(total);
        chunk->data_offset = offset + 8U;
        chunk->data_size   = static_cast<size_t>(data_size);
        chunk->type        = type;
        return true;
    }

    bool initialize_cursor(std::span<const std::byte> bytes, WireFormat format,
                           Cursor* cursor) noexcept
    {
        if (cursor == nullptr) {
            return false;
        }
        cursor->bytes  = bytes;
        cursor->format = format;
        cursor->end    = bytes.size();
        if (format == WireFormat::Png) {
            constexpr std::array<std::byte, 8U> kSignature = {
                std::byte { 0x89U }, std::byte { 'P' },   std::byte { 'N' },
                std::byte { 'G' },   std::byte { 0x0DU }, std::byte { 0x0AU },
                std::byte { 0x1AU }, std::byte { 0x0AU },
            };
            if (bytes.size() < kSignature.size()
                || std::memcmp(bytes.data(), kSignature.data(),
                               kSignature.size())
                       != 0) {
                return false;
            }
            cursor->offset = kSignature.size();
            return true;
        }

        uint32_t riff_size = 0U;
        if (bytes.size() < 12U || std::memcmp(bytes.data(), "RIFF", 4U) != 0
            || std::memcmp(bytes.data() + 8U, "WEBP", 4U) != 0
            || !read_u32_le(bytes, 4U, &riff_size) || riff_size < 4U
            || static_cast<uint64_t>(riff_size) + 8U
                   != static_cast<uint64_t>(bytes.size())) {
            return false;
        }

        cursor->offset = 12U;
        Chunk vp8x;
        if (!parse_chunk(*cursor, cursor->offset, &vp8x))
            return false;
        if (vp8x.size == cursor->end - cursor->offset
            && ((vp8x.type == fourcc('V', 'P', '8', ' ')
                 && vp8x.data_size >= 10U)
                || (vp8x.type == fourcc('V', 'P', '8', 'L')
                    && vp8x.data_size >= 5U))) {
            cursor->simple = true;
            if (vp8x.type == fourcc('V', 'P', '8', 'L'))
                cursor->vp8x_flags = std::to_integer<uint8_t>(
                                         bytes[vp8x.data_offset + 4U])
                                     & 0x10U;
            return true;
        }
        if (vp8x.type != fourcc('V', 'P', '8', 'X') || vp8x.data_size != 10U) {
            return false;
        }
        cursor->vp8x_flags = std::to_integer<uint8_t>(bytes[vp8x.data_offset]);
        cursor->offset += vp8x.size;
        return true;
    }

    bool png_chunk_is_xmp(std::span<const std::byte> bytes,
                          const Chunk& chunk) noexcept
    {
        constexpr char kKeyword[]     = "XML:com.adobe.xmp";
        constexpr size_t kKeywordSize = sizeof(kKeyword) - 1U;
        if (chunk.type != fourcc('i', 'T', 'X', 't')
            && chunk.type != fourcc('t', 'E', 'X', 't')
            && chunk.type != fourcc('z', 'T', 'X', 't')) {
            return false;
        }
        return chunk.data_size > kKeywordSize
               && std::memcmp(bytes.data() + chunk.data_offset, kKeyword,
                              kKeywordSize)
                      == 0
               && bytes[chunk.data_offset + kKeywordSize] == std::byte { 0U };
    }

    WalkStatus next_retained_chunk(Cursor* cursor, bool changed_exif,
                                   bool changed_xmp, Chunk* retained) noexcept
    {
        while (cursor->offset < cursor->end) {
            Chunk chunk;
            if (!parse_chunk(*cursor, cursor->offset, &chunk)) {
                return WalkStatus::Invalid;
            }
            cursor->offset += chunk.size;
            if (cursor->format == WireFormat::Png) {
                if (chunk.type == fourcc('e', 'X', 'I', 'f')) {
                    ++cursor->exif_count;
                } else if (png_chunk_is_xmp(cursor->bytes, chunk)) {
                    ++cursor->xmp_count;
                }
                if (chunk.type == fourcc('I', 'E', 'N', 'D')) {
                    if (chunk.data_size != 0U
                        || chunk.offset + chunk.size != cursor->end) {
                        return WalkStatus::Invalid;
                    }
                    cursor->saw_iend = true;
                }
            } else {
                if (chunk.type == fourcc('V', 'P', '8', 'X')) {
                    return WalkStatus::Invalid;
                }
                if (chunk.type == fourcc('E', 'X', 'I', 'F')) {
                    ++cursor->exif_count;
                } else if (chunk.type == fourcc('X', 'M', 'P', ' ')) {
                    ++cursor->xmp_count;
                }
            }

            const bool selected_exif
                = changed_exif
                  && chunk.type
                         == (cursor->format == WireFormat::Png
                                 ? fourcc('e', 'X', 'I', 'f')
                                 : fourcc('E', 'X', 'I', 'F'));
            const bool selected_xmp
                = changed_xmp
                  && (cursor->format == WireFormat::Png
                          ? png_chunk_is_xmp(cursor->bytes, chunk)
                          : chunk.type == fourcc('X', 'M', 'P', ' '));
            if (selected_exif || selected_xmp) {
                continue;
            }
            *retained = chunk;
            return WalkStatus::Chunk;
        }
        if (cursor->format == WireFormat::Png && !cursor->saw_iend) {
            return WalkStatus::Invalid;
        }
        return WalkStatus::Done;
    }

    bool changed_carrier_counts_are_valid(const Cursor& before,
                                          const Cursor& after,
                                          bool changed_exif, bool changed_xmp,
                                          NamedCarrierRemovals removed) noexcept
    {
        const auto valid = [](bool changed, bool erase, size_t old_count,
                              size_t new_count) {
            if (erase)
                return changed && old_count == 1U && new_count == 0U;
            return !changed || (old_count <= 1U && new_count == 1U);
        };
        return valid(changed_exif, removed.exif, before.exif_count,
                     after.exif_count)
               && valid(changed_xmp, removed.xmp, before.xmp_count,
                        after.xmp_count);
    }

    bool compare_webp_vp8x(const Cursor& before, const Cursor& after,
                           uint8_t allowed_flag_changes) noexcept
    {
        const std::span<const std::byte> before_bytes = before.bytes;
        const std::span<const std::byte> after_bytes  = after.bytes;
        constexpr size_t kVp8xOffset                  = 12U;
        constexpr size_t kFlagsOffset                 = 20U;
        if (after.simple)
            return false;
        if (before.simple) {
            if (after.vp8x_flags != (before.vp8x_flags | allowed_flag_changes)
                || after_bytes[21] != std::byte {}
                || after_bytes[22] != std::byte {}
                || after_bytes[23] != std::byte {})
                return false;
            // Cross-check the new canvas against the retained bitstream.
            const auto dimension = [&](size_t offset) {
                return 1U
                       + (std::to_integer<uint32_t>(after_bytes[offset])
                          | (std::to_integer<uint32_t>(after_bytes[offset + 1U])
                             << 8U)
                          | (std::to_integer<uint32_t>(after_bytes[offset + 2U])
                             << 16U));
            };
            TransferTargetImageSpec spec;
            spec.has_dimensions = true;
            spec.width          = dimension(24U);
            spec.height         = dimension(27U);
            return validate_transfer_target_image_spec_for_edit(
                       TransferTargetFormat::Webp, after_bytes, spec)
                   == TransferStatus::Ok;
        }
        if (std::memcmp(before_bytes.data() + kVp8xOffset,
                        after_bytes.data() + kVp8xOffset, 8U)
                != 0
            || std::memcmp(before_bytes.data() + kFlagsOffset + 1U,
                           after_bytes.data() + kFlagsOffset + 1U, 9U)
                   != 0) {
            return false;
        }
        const uint8_t flags_before = std::to_integer<uint8_t>(
            before_bytes[kFlagsOffset]);
        const uint8_t flags_after = std::to_integer<uint8_t>(
            after_bytes[kFlagsOffset]);
        return ((flags_before ^ flags_after) & ~allowed_flag_changes) == 0U;
    }

    bool verify_metadata_edit(std::span<const std::byte> before_bytes,
                              std::span<const std::byte> after_bytes,
                              WireFormat format, bool changed_exif,
                              bool changed_xmp,
                              NamedCarrierRemovals removed) noexcept
    {
        Cursor before;
        Cursor after;
        if (!initialize_cursor(before_bytes, format, &before)
            || !initialize_cursor(after_bytes, format, &after)) {
            return false;
        }
        const uint8_t allowed_flag_changes = static_cast<uint8_t>(
            (changed_exif ? 0x08U : 0U) | (changed_xmp ? 0x04U : 0U));
        if (format == WireFormat::Webp
            && !compare_webp_vp8x(before, after, allowed_flag_changes)) {
            return false;
        }

        while (true) {
            Chunk before_chunk;
            Chunk after_chunk;
            const WalkStatus before_status
                = next_retained_chunk(&before, changed_exif, changed_xmp,
                                      &before_chunk);
            const WalkStatus after_status
                = next_retained_chunk(&after, changed_exif, changed_xmp,
                                      &after_chunk);
            if (before_status == WalkStatus::Invalid
                || after_status == WalkStatus::Invalid
                || before_status != after_status) {
                return false;
            }
            if (before_status == WalkStatus::Done) {
                break;
            }
            if (before_chunk.size != after_chunk.size
                || std::memcmp(before_bytes.data() + before_chunk.offset,
                               after_bytes.data() + after_chunk.offset,
                               before_chunk.size)
                       != 0) {
                return false;
            }
        }

        if (!changed_carrier_counts_are_valid(before, after, changed_exif,
                                              changed_xmp, removed)) {
            return false;
        }
        if (format == WireFormat::Webp
            && ((changed_exif
                 && ((after.vp8x_flags & 0x08U) == 0U) != removed.exif)
                || (changed_xmp
                    && ((after.vp8x_flags & 0x04U) == 0U) != removed.xmp))) {
            return false;
        }
        return true;
    }

}  // namespace

bool
verify_png_metadata_edit(std::span<const std::byte> before,
                         std::span<const std::byte> after, bool changed_exif,
                         bool changed_xmp,
                         NamedCarrierRemovals removed) noexcept
{
    return verify_metadata_edit(before, after, WireFormat::Png, changed_exif,
                                changed_xmp, removed);
}

bool
verify_webp_metadata_edit(std::span<const std::byte> before,
                          std::span<const std::byte> after, bool changed_exif,
                          bool changed_xmp,
                          NamedCarrierRemovals removed) noexcept
{
    return verify_metadata_edit(before, after, WireFormat::Webp, changed_exif,
                                changed_xmp, removed);
}

}  // namespace openmeta::detail
