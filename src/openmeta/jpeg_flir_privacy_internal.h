// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace openmeta::detail {

struct JpegFlirPart final {
    // Physical offset of the FLIR APP1 payload, including its preamble.
    size_t offset = 0U;
    std::span<const std::byte> payload;
};

struct JpegFlirRedaction final {
    size_t offset = 0U;
    size_t size   = 0U;
};

namespace jpeg_flir_privacy_internal {

    inline constexpr size_t kPreambleBytes         = 8U;
    inline constexpr size_t kFffHeaderBytes        = 0x40U;
    inline constexpr size_t kDirectoryEntryBytes   = 0x20U;
    inline constexpr uint32_t kMaxPartCount        = 256U;
    inline constexpr uint32_t kMaxDirectoryEntries = 4096U;
    inline constexpr size_t kMaxApp1PayloadBytes   = 65533U;
    inline constexpr size_t kMaxRedactionRanges    = 16384U;

    struct Record final {
        uint16_t type       = 0U;
        size_t offset       = 0U;
        size_t size         = 0U;
        size_t table_offset = 0U;
        uint32_t checksum   = 0U;
    };

    inline uint8_t byte_value(std::byte value) noexcept
    {
        return std::to_integer<uint8_t>(value);
    }

    inline bool read_u16(bool little_endian, std::span<const std::byte> bytes,
                         size_t offset, uint16_t* out) noexcept
    {
        if (!out || offset > bytes.size() || bytes.size() - offset < 2U) {
            return false;
        }
        const uint16_t first  = byte_value(bytes[offset]);
        const uint16_t second = byte_value(bytes[offset + 1U]);
        *out = little_endian ? static_cast<uint16_t>(first | (second << 8U))
                             : static_cast<uint16_t>((first << 8U) | second);
        return true;
    }

    inline bool read_u32(bool little_endian, std::span<const std::byte> bytes,
                         size_t offset, uint32_t* out) noexcept
    {
        if (!out || offset > bytes.size() || bytes.size() - offset < 4U) {
            return false;
        }
        const uint32_t b0 = byte_value(bytes[offset]);
        const uint32_t b1 = byte_value(bytes[offset + 1U]);
        const uint32_t b2 = byte_value(bytes[offset + 2U]);
        const uint32_t b3 = byte_value(bytes[offset + 3U]);
        *out = little_endian ? b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U)
                             : (b0 << 24U) | (b1 << 16U) | (b2 << 8U) | b3;
        return true;
    }

    struct FragmentRange final {
        const JpegFlirPart* part = nullptr;
        size_t local_offset      = 0U;
        size_t size              = 0U;
    };

    // FFF offsets address a single logical stream. JPEG headers, part
    // preambles and unrelated markers between fragments are outside it.
    struct FragmentedReader final {
        std::array<const JpegFlirPart*, kMaxPartCount> parts {};
        std::array<size_t, kMaxPartCount> starts {};
        uint32_t part_count = 0U;
        size_t size         = 0U;

        bool next(size_t offset, size_t length, uint32_t* cursor,
                  FragmentRange* out) const noexcept
        {
            if (!cursor || !out || *cursor > part_count || offset > size
                || length > size - offset) {
                return false;
            }
            const size_t end = offset + length;
            while (*cursor < part_count) {
                const size_t index = static_cast<size_t>(*cursor);
                *cursor += 1U;
                const JpegFlirPart& part   = *parts[index];
                const size_t fragment_size = part.payload.size()
                                             - kPreambleBytes;
                const size_t fragment_start = starts[index];
                const size_t fragment_end   = fragment_start + fragment_size;
                const size_t begin          = std::max(offset, fragment_start);
                const size_t finish         = std::min(end, fragment_end);
                if (begin < finish) {
                    out->part         = &part;
                    out->local_offset = begin - fragment_start;
                    out->size         = finish - begin;
                    return true;
                }
            }
            return false;
        }

        bool read(size_t offset,
                  std::span<std::byte> destination) const noexcept
        {
            if (offset > size || destination.size() > size - offset) {
                return false;
            }
            uint32_t cursor = 0U;
            size_t copied   = 0U;
            while (copied < destination.size()) {
                FragmentRange fragment;
                if (!next(offset + copied, destination.size() - copied, &cursor,
                          &fragment)) {
                    return false;
                }
                std::memcpy(destination.data() + copied,
                            fragment.part->payload.data() + kPreambleBytes
                                + fragment.local_offset,
                            fragment.size);
                copied += fragment.size;
            }
            return true;
        }

        TransferStatus
        append_ranges(size_t offset, size_t length,
                      std::vector<JpegFlirRedaction>* out) const noexcept
        {
            if (!out || offset > size || length > size - offset) {
                return TransferStatus::Malformed;
            }
            uint32_t cursor = 0U;
            size_t copied   = 0U;
            while (copied < length) {
                FragmentRange fragment;
                if (!next(offset + copied, length - copied, &cursor,
                          &fragment)) {
                    return TransferStatus::Malformed;
                }
                if (out->size() >= kMaxRedactionRanges) {
                    return TransferStatus::LimitExceeded;
                }
                if (fragment.local_offset
                        > fragment.part->payload.size() - kPreambleBytes
                    || fragment.size > fragment.part->payload.size()
                                           - kPreambleBytes
                                           - fragment.local_offset) {
                    return TransferStatus::Malformed;
                }
                out->push_back({ fragment.part->offset + kPreambleBytes
                                     + fragment.local_offset,
                                 fragment.size });
                copied += fragment.size;
            }
            return TransferStatus::Ok;
        }
    };

    inline bool record_less(const Record& left, const Record& right) noexcept
    {
        if (left.offset != right.offset) {
            return left.offset < right.offset;
        }
        return left.size < right.size;
    }

    inline bool redaction_less(const JpegFlirRedaction& left,
                               const JpegFlirRedaction& right) noexcept
    {
        if (left.offset != right.offset) {
            return left.offset < right.offset;
        }
        return left.size < right.size;
    }

    inline bool field_nonzero(const FragmentedReader& reader,
                              size_t logical_offset, size_t logical_length,
                              bool* out_nonzero) noexcept
    {
        if (!out_nonzero || logical_length > 32U) {
            return false;
        }
        std::array<std::byte, 32> field {};
        const std::span<std::byte> target(field.data(), logical_length);
        if (!reader.read(logical_offset, target)) {
            return false;
        }
        *out_nonzero = false;
        for (size_t i = 0U; i < logical_length; ++i) {
            if (field[i] != std::byte { 0 }) {
                *out_nonzero = true;
                break;
            }
        }
        return true;
    }

}  // namespace jpeg_flir_privacy_internal

// Plan fixed-size changes only. Validate the entire index before selecting
// records so an overlapping image or calibration record cannot be cleared.
// On error the caller retains its previous plan.
inline TransferStatus
plan_jpeg_flir_redactions(std::span<const JpegFlirPart> parts, bool omit_gps,
                          bool omit_personal,
                          std::vector<JpegFlirRedaction>* out) noexcept
{
    using namespace jpeg_flir_privacy_internal;

    if (!out) {
        return TransferStatus::InvalidArgument;
    }
    if (parts.empty() || (!omit_gps && !omit_personal)) {
        out->clear();
        return TransferStatus::Ok;
    }
    if (parts.size() > kMaxPartCount) {
        return TransferStatus::LimitExceeded;
    }

    FragmentedReader reader;
    std::array<bool, kMaxPartCount> seen {};
    uint32_t part_count = 0U;
    for (const JpegFlirPart& part : parts) {
        if (part.payload.size() < kPreambleBytes
            || part.payload.size() > kMaxApp1PayloadBytes
            || part.offset
                   > std::numeric_limits<size_t>::max() - part.payload.size()) {
            return TransferStatus::Malformed;
        }
        const std::span<const std::byte> preamble = part.payload.first(
            kPreambleBytes);
        if (byte_value(preamble[0]) != 'F' || byte_value(preamble[1]) != 'L'
            || byte_value(preamble[2]) != 'I' || byte_value(preamble[3]) != 'R'
            || preamble[4] != std::byte { 0 }) {
            return TransferStatus::Malformed;
        }
        if (byte_value(preamble[5]) != 1U) {
            return TransferStatus::Unsupported;
        }
        const uint32_t index = byte_value(preamble[6]);
        const uint32_t count = static_cast<uint32_t>(byte_value(preamble[7]))
                               + 1U;
        if (count == 0U || count > kMaxPartCount || index >= count
            || (part_count != 0U && part_count != count) || seen[index]) {
            return TransferStatus::Malformed;
        }
        part_count          = count;
        seen[index]         = true;
        reader.parts[index] = &part;
    }
    if (parts.size() != part_count) {
        return TransferStatus::Malformed;
    }
    reader.part_count = part_count;
    for (uint32_t i = 0U; i < part_count; ++i) {
        if (!seen[i] || !reader.parts[i]) {
            return TransferStatus::Malformed;
        }
    }
    for (uint32_t i = 0U; i < part_count; ++i) {
        const JpegFlirPart& left = *reader.parts[i];
        const size_t left_end    = left.offset + left.payload.size();
        for (uint32_t j = i + 1U; j < part_count; ++j) {
            const JpegFlirPart& right = *reader.parts[j];
            const size_t right_end    = right.offset + right.payload.size();
            if (left.offset < right_end && right.offset < left_end) {
                return TransferStatus::Malformed;
            }
        }
    }

    for (uint32_t i = 0U; i < part_count; ++i) {
        reader.starts[i]           = reader.size;
        const size_t fragment_size = reader.parts[i]->payload.size()
                                     - kPreambleBytes;
        if (fragment_size > std::numeric_limits<size_t>::max() - reader.size) {
            return TransferStatus::LimitExceeded;
        }
        reader.size += fragment_size;
    }
    if (reader.size < kFffHeaderBytes) {
        return TransferStatus::Malformed;
    }

    std::array<std::byte, kFffHeaderBytes> header {};
    if (!reader.read(0U, header)) {
        return TransferStatus::Malformed;
    }
    const bool is_fff = byte_value(header[0]) == 'F'
                        && byte_value(header[1]) == 'F'
                        && byte_value(header[2]) == 'F'
                        && header[3] == std::byte { 0 };
    const bool is_aff = byte_value(header[0]) == 'A'
                        && byte_value(header[1]) == 'F'
                        && byte_value(header[2]) == 'F'
                        && header[3] == std::byte { 0 };
    if (!is_fff && !is_aff) {
        return TransferStatus::Unsupported;
    }

    uint32_t version_big    = 0U;
    uint32_t version_little = 0U;
    if (!read_u32(false, header, 0x14U, &version_big)
        || !read_u32(true, header, 0x14U, &version_little)) {
        return TransferStatus::Malformed;
    }
    bool little_endian = false;
    if (version_big >= 100U && version_big < 200U) {
        little_endian = false;
    } else if (version_little >= 100U && version_little < 200U) {
        little_endian = true;
    } else {
        return TransferStatus::Unsupported;
    }

    uint32_t directory_offset_u32 = 0U;
    uint32_t directory_count      = 0U;
    if (!read_u32(little_endian, header, 0x18U, &directory_offset_u32)
        || !read_u32(little_endian, header, 0x1CU, &directory_count)) {
        return TransferStatus::Malformed;
    }
    if (directory_count > kMaxDirectoryEntries) {
        return TransferStatus::LimitExceeded;
    }
    const uint64_t directory_offset = directory_offset_u32;
    const uint64_t directory_bytes  = static_cast<uint64_t>(directory_count)
                                     * kDirectoryEntryBytes;
    if (directory_offset > reader.size
        || directory_bytes > reader.size - directory_offset
        || (directory_count != 0U && directory_offset < kFffHeaderBytes)) {
        return TransferStatus::Malformed;
    }
    const size_t directory_start = static_cast<size_t>(directory_offset);
    const size_t directory_end   = directory_start
                                 + static_cast<size_t>(directory_bytes);

    std::vector<Record> records;
    records.reserve(directory_count);
    for (uint32_t i = 0U; i < directory_count; ++i) {
        const size_t table_offset
            = directory_start + static_cast<size_t>(i) * kDirectoryEntryBytes;
        std::array<std::byte, kDirectoryEntryBytes> table_entry {};
        if (!reader.read(table_offset, table_entry)) {
            return TransferStatus::Malformed;
        }
        uint16_t type              = 0U;
        uint32_t record_offset_u32 = 0U;
        uint32_t record_size_u32   = 0U;
        uint32_t checksum          = 0U;
        if (!read_u16(little_endian, table_entry, 0U, &type)
            || !read_u32(little_endian, table_entry, 0x0CU, &record_offset_u32)
            || !read_u32(little_endian, table_entry, 0x10U, &record_size_u32)
            || !read_u32(little_endian, table_entry, 0x1CU, &checksum)) {
            return TransferStatus::Malformed;
        }
        if (type == 0U) {
            continue;
        }
        const uint64_t record_offset = record_offset_u32;
        const uint64_t record_size   = record_size_u32;
        if (record_offset > reader.size
            || record_size > reader.size - record_offset) {
            return TransferStatus::Malformed;
        }
        if (record_size != 0U) {
            const uint64_t record_end = record_offset + record_size;
            if (record_offset < kFffHeaderBytes
                || (record_offset < directory_end
                    && directory_start < record_end)) {
                return TransferStatus::Malformed;
            }
        }
        records.push_back({ type, static_cast<size_t>(record_offset),
                            static_cast<size_t>(record_size), table_offset,
                            checksum });
    }
    std::sort(records.begin(), records.end(), record_less);
    size_t prior_record_end = 0U;
    bool have_prior_record  = false;
    for (const Record& record : records) {
        if (record.size == 0U) {
            continue;
        }
        const size_t record_end = record.offset + record.size;
        if (have_prior_record && record.offset < prior_record_end) {
            return TransferStatus::Malformed;
        }
        prior_record_end  = record_end;
        have_prior_record = true;
    }

    std::vector<JpegFlirRedaction> planned;
    planned.reserve(32U);
    for (const Record& record : records) {
        if (record.type == 0x002BU && omit_gps) {
            // Type zero denotes an unused index entry. Erase both the
            // reference and its bytes without shifting subsequent records.
            if (record.checksum != 0U) {
                return TransferStatus::Unsupported;
            }
            TransferStatus status = reader.append_ranges(record.table_offset,
                                                         kDirectoryEntryBytes,
                                                         &planned);
            if (status != TransferStatus::Ok) {
                return status;
            }
            status = reader.append_ranges(record.offset, record.size, &planned);
            if (status != TransferStatus::Ok) {
                return status;
            }
        } else if (record.type == 0x0020U && omit_personal) {
            // CameraInfo camera, lens and filter serial fields, in the
            // same order as decode_flir_camerainfo.
            constexpr std::array<size_t, 3> field_offsets = {
                0x104U,
                0x1A0U,
                0x21CU,
            };
            constexpr std::array<size_t, 3> field_sizes = {
                16U,
                16U,
                32U,
            };
            bool record_selected = false;
            for (size_t i = 0U; i < field_offsets.size(); ++i) {
                if (field_offsets[i] >= record.size) {
                    continue;
                }
                const size_t available_size
                    = std::min(field_sizes[i], record.size - field_offsets[i]);
                bool nonzero = false;
                if (!field_nonzero(reader, record.offset + field_offsets[i],
                                   available_size, &nonzero)) {
                    return TransferStatus::Malformed;
                }
                if (available_size < field_sizes[i]) {
                    if (nonzero) {
                        return TransferStatus::Unsupported;
                    }
                    continue;
                }
                if (!nonzero) {
                    continue;
                }
                record_selected = true;
                const TransferStatus status
                    = reader.append_ranges(record.offset + field_offsets[i],
                                           field_sizes[i], &planned);
                if (status != TransferStatus::Ok) {
                    return status;
                }
            }
            if (record_selected && record.checksum != 0U) {
                return TransferStatus::Unsupported;
            }
        }
    }

    if (!planned.empty()) {
        // The header checksum covers the directory too. Leave checksummed
        // data untouched until its integrity fields can be regenerated.
        uint32_t header_checksum = 0U;
        if (!read_u32(little_endian, header, 0x3CU, &header_checksum)) {
            return TransferStatus::Malformed;
        }
        if (header_checksum != 0U) {
            return TransferStatus::Unsupported;
        }
    }

    std::sort(planned.begin(), planned.end(), redaction_less);
    size_t prior_range_end = 0U;
    bool have_prior_range  = false;
    for (const JpegFlirRedaction& range : planned) {
        if (range.offset > std::numeric_limits<size_t>::max() - range.size) {
            return TransferStatus::Malformed;
        }
        if (have_prior_range && range.offset < prior_range_end) {
            return TransferStatus::Malformed;
        }
        prior_range_end  = range.offset + range.size;
        have_prior_range = true;
    }

    out->swap(planned);
    return TransferStatus::Ok;
}

}  // namespace openmeta::detail
