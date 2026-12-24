// SPDX-License-Identifier: Apache-2.0

#include "image_quick_info_internal.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace openmeta::quick_internal {
namespace {

    constexpr uint32_t kMaxHeaderItems   = 4096U;
    constexpr uint32_t kMaxJpegFillBytes = 256U;

    static uint8_t byte_value(std::byte value) noexcept
    {
        return std::to_integer<uint8_t>(value);
    }

    static uint16_t read_u16be(std::span<const std::byte> bytes,
                               size_t offset) noexcept
    {
        return static_cast<uint16_t>(
            (static_cast<uint16_t>(byte_value(bytes[offset])) << 8U)
            | static_cast<uint16_t>(byte_value(bytes[offset + 1U])));
    }

    static uint32_t read_u32be(std::span<const std::byte> bytes,
                               size_t offset) noexcept
    {
        return (static_cast<uint32_t>(byte_value(bytes[offset])) << 24U)
               | (static_cast<uint32_t>(byte_value(bytes[offset + 1U])) << 16U)
               | (static_cast<uint32_t>(byte_value(bytes[offset + 2U])) << 8U)
               | static_cast<uint32_t>(byte_value(bytes[offset + 3U]));
    }

    static uint32_t read_u32le(std::span<const std::byte> bytes,
                               size_t offset) noexcept
    {
        return static_cast<uint32_t>(byte_value(bytes[offset]))
               | (static_cast<uint32_t>(byte_value(bytes[offset + 1U])) << 8U)
               | (static_cast<uint32_t>(byte_value(bytes[offset + 2U])) << 16U)
               | (static_cast<uint32_t>(byte_value(bytes[offset + 3U])) << 24U);
    }

    static uint64_t read_u64be(std::span<const std::byte> bytes,
                               size_t offset) noexcept
    {
        uint64_t value = 0U;
        for (size_t index = 0U; index < 8U; ++index) {
            value = (value << 8U) | byte_value(bytes[offset + index]);
        }
        return value;
    }

    static bool read_exact(Reader& reader, uint64_t offset, size_t count,
                           std::span<const std::byte>* bytes) noexcept
    {
        *bytes = reader.read(offset, count);
        return !bytes->empty();
    }

    static bool jpeg_sof_marker(uint8_t marker) noexcept
    {
        switch (marker) {
        case 0xC0U:
        case 0xC1U:
        case 0xC2U:
        case 0xC3U:
        case 0xC5U:
        case 0xC6U:
        case 0xC7U:
        case 0xC9U:
        case 0xCAU:
        case 0xCBU:
        case 0xCDU:
        case 0xCEU:
        case 0xCFU: return true;
        default: return false;
        }
    }

    static bool validate_tiff_range(Reader& reader,
                                    const ExifRange& range) noexcept
    {
        if (range.offset > reader.source.size
            || range.size > reader.source.size - range.offset
            || range.size < 8U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }

        std::span<const std::byte> header;
        if (!read_exact(reader, range.offset, 8U, &header)) {
            return false;
        }
        const bool little = byte_value(header[0U]) == 'I'
                            && byte_value(header[1U]) == 'I';
        const bool big = byte_value(header[0U]) == 'M'
                         && byte_value(header[1U]) == 'M';
        if (!little && !big) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const uint16_t magic = little ? static_cast<uint16_t>(
                                            byte_value(header[2U])
                                            | (byte_value(header[3U]) << 8U))
                                      : read_u16be(header, 2U);
        if (magic == 42U) {
            return true;
        }
        if (magic != 43U || range.size < 16U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const uint16_t offset_size
            = little ? static_cast<uint16_t>(byte_value(header[4U])
                                             | (byte_value(header[5U]) << 8U))
                     : read_u16be(header, 4U);
        const uint16_t reserved = little ? static_cast<uint16_t>(
                                               byte_value(header[6U])
                                               | (byte_value(header[7U]) << 8U))
                                         : read_u16be(header, 6U);
        if (offset_size != 8U || reserved != 0U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        return true;
    }

    static bool read_exif_payload(Reader& reader, uint64_t offset,
                                  uint64_t size, bool allow_preamble,
                                  ExifRange* exif) noexcept
    {
        ExifRange range { offset, size };
        if (allow_preamble && size >= 4U) {
            const size_t prefix_size = static_cast<size_t>(size < 6U ? size
                                                                     : 6U);
            std::span<const std::byte> prefix;
            if (!read_exact(reader, offset, prefix_size, &prefix)) {
                return false;
            }
            const bool starts_exif = byte_value(prefix[0U]) == 'E'
                                     && byte_value(prefix[1U]) == 'x'
                                     && byte_value(prefix[2U]) == 'i'
                                     && byte_value(prefix[3U]) == 'f';
            if (starts_exif) {
                if (prefix_size != 6U || byte_value(prefix[4U]) != 0U
                    || byte_value(prefix[5U]) != 0U) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                range.offset += 6U;
                range.size -= 6U;
            }
        }
        if (!validate_tiff_range(reader, range)) {
            return false;
        }
        *exif = range;
        return true;
    }

    static bool checked_jpeg_sos(Reader& reader, uint64_t length_offset,
                                 uint8_t frame_components) noexcept
    {
        if (length_offset > reader.source.size
            || reader.source.size - length_offset < 3U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }

        std::span<const std::byte> bytes;
        if (!read_exact(reader, length_offset, 2U, &bytes)) {
            return false;
        }
        const uint16_t segment_length = read_u16be(bytes, 0U);
        if (segment_length < 8U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const uint64_t payload_offset = length_offset + 2U;
        const uint64_t payload_size   = static_cast<uint64_t>(segment_length
                                                              - 2U);
        if (payload_size > reader.source.size - payload_offset) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        if (!read_exact(reader, payload_offset, 1U, &bytes)) {
            return false;
        }
        const uint8_t scan_components = byte_value(bytes[0U]);
        const uint64_t expected_payload
            = 4U + 2U * static_cast<uint64_t>(scan_components);
        if (scan_components == 0U || scan_components > frame_components
            || payload_size != expected_payload) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        return true;
    }

    static bool read_jpeg_header(Reader& reader, bool check_dimensions,
                                 bool find_exif, ImageDimensions* dimensions,
                                 ExifRange* exif) noexcept
    {
        if (!check_dimensions && !find_exif) {
            return true;
        }
        if (reader.source.size < 2U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        std::span<const std::byte> bytes;
        if (!read_exact(reader, 0U, 2U, &bytes)) {
            return false;
        }
        if (byte_value(bytes[0U]) != 0xFFU || byte_value(bytes[1U]) != 0xD8U) {
            return reader.fail(QuickInfoStatus::Unsupported);
        }

        ImageDimensions found_dimensions;
        ExifRange found_exif;
        uint64_t offset          = 2U;
        uint32_t markers         = 0U;
        bool have_sof            = false;
        uint8_t frame_components = 0U;
        for (;;) {
            if (++markers > kMaxHeaderItems) {
                return reader.fail(QuickInfoStatus::LimitExceeded);
            }
            if (offset >= reader.source.size) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (!read_exact(reader, offset, 1U, &bytes)) {
                return false;
            }
            if (byte_value(bytes[0U]) != 0xFFU) {
                return reader.fail(QuickInfoStatus::Malformed);
            }

            uint32_t fill_bytes = 0U;
            uint8_t marker      = 0xFFU;
            do {
                ++offset;
                if (offset >= reader.source.size) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                if (!read_exact(reader, offset, 1U, &bytes)) {
                    return false;
                }
                marker = byte_value(bytes[0U]);
                if (marker == 0xFFU && ++fill_bytes > kMaxJpegFillBytes) {
                    return reader.fail(QuickInfoStatus::LimitExceeded);
                }
            } while (marker == 0xFFU);
            ++offset;

            if (marker == 0xDAU) {
                if (check_dimensions) {
                    if (!have_sof) {
                        return reader.fail(QuickInfoStatus::Malformed);
                    }
                    if (!checked_jpeg_sos(reader, offset, frame_components)) {
                        return false;
                    }
                }
                *dimensions = found_dimensions;
                *exif       = found_exif;
                return true;
            }
            if (marker == 0xD9U) {
                if (check_dimensions) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                *dimensions = found_dimensions;
                *exif       = found_exif;
                return true;
            }
            if (marker >= 0xD0U && marker <= 0xD7U) {
                if (check_dimensions) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                continue;
            }
            if (marker == 0x01U) {
                continue;
            }
            if (marker == 0xD8U || marker == 0x00U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (marker == 0xDCU && check_dimensions) {
                return reader.fail(QuickInfoStatus::Unsupported);
            }
            if (offset > reader.source.size
                || reader.source.size - offset < 2U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (!read_exact(reader, offset, 2U, &bytes)) {
                return false;
            }
            const uint16_t segment_length = read_u16be(bytes, 0U);
            if (segment_length < 2U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            const uint64_t payload_offset = offset + 2U;
            const uint64_t payload_size   = static_cast<uint64_t>(segment_length
                                                                  - 2U);
            if (payload_size > reader.source.size - payload_offset) {
                return reader.fail(QuickInfoStatus::Malformed);
            }

            if (marker == 0xE1U && find_exif && found_exif.size == 0U
                && payload_size >= 4U) {
                const size_t prefix_size = static_cast<size_t>(
                    payload_size < 6U ? payload_size : 6U);
                if (!read_exact(reader, payload_offset, prefix_size, &bytes)) {
                    return false;
                }
                const bool starts_exif = byte_value(bytes[0U]) == 'E'
                                         && byte_value(bytes[1U]) == 'x'
                                         && byte_value(bytes[2U]) == 'i'
                                         && byte_value(bytes[3U]) == 'f';
                if (starts_exif) {
                    if (prefix_size != 6U || byte_value(bytes[4U]) != 0U
                        || byte_value(bytes[5U]) != 0U || payload_size < 14U) {
                        return reader.fail(QuickInfoStatus::Malformed);
                    }
                    ExifRange candidate { payload_offset + 6U,
                                          payload_size - 6U };
                    if (!validate_tiff_range(reader, candidate)) {
                        return false;
                    }
                    found_exif = candidate;
                    if (!check_dimensions) {
                        *dimensions = found_dimensions;
                        *exif       = found_exif;
                        return true;
                    }
                }
            }

            if (check_dimensions && jpeg_sof_marker(marker)) {
                if (have_sof || payload_size < 6U || payload_size > 771U) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                if (!read_exact(reader, payload_offset, 6U, &bytes)) {
                    return false;
                }
                const uint8_t precision = byte_value(bytes[0U]);
                const uint32_t height
                    = (static_cast<uint32_t>(byte_value(bytes[1U])) << 8U)
                      | static_cast<uint32_t>(byte_value(bytes[2U]));
                const uint32_t width
                    = (static_cast<uint32_t>(byte_value(bytes[3U])) << 8U)
                      | static_cast<uint32_t>(byte_value(bytes[4U]));
                const uint8_t component_count = byte_value(bytes[5U]);
                const uint64_t expected_payload
                    = 6U + 3U * static_cast<uint64_t>(component_count);
                if (precision == 0U || width == 0U || height == 0U
                    || component_count == 0U
                    || payload_size != expected_payload) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                if (!read_exact(reader, payload_offset,
                                static_cast<size_t>(expected_payload),
                                &bytes)) {
                    return false;
                }
                for (uint32_t component = 0U; component < component_count;
                     ++component) {
                    const size_t sampling_offset
                        = 7U + static_cast<size_t>(3U * component);
                    const uint8_t sampling = byte_value(bytes[sampling_offset]);
                    if ((sampling >> 4U) == 0U || (sampling & 0x0FU) == 0U) {
                        return reader.fail(QuickInfoStatus::Malformed);
                    }
                }
                found_dimensions.width  = width;
                found_dimensions.height = height;
                frame_components        = component_count;
                have_sof                = true;
            }
            offset = payload_offset + payload_size;
        }
    }

    static bool read_png_header(Reader& reader, bool check_dimensions,
                                bool find_exif, ImageDimensions* dimensions,
                                ExifRange* exif) noexcept
    {
        if (!check_dimensions && !find_exif) {
            return true;
        }
        constexpr std::array<std::byte, 8U> signature {
            std::byte { 0x89U }, std::byte { 'P' },   std::byte { 'N' },
            std::byte { 'G' },   std::byte { 0x0DU }, std::byte { 0x0AU },
            std::byte { 0x1AU }, std::byte { 0x0AU },
        };
        if (reader.source.size < 33U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        std::span<const std::byte> bytes;
        if (!read_exact(reader, 0U, signature.size(), &bytes)) {
            return false;
        }
        for (size_t index = 0U; index < signature.size(); ++index) {
            if (bytes[index] != signature[index]) {
                return reader.fail(QuickInfoStatus::Unsupported);
            }
        }
        if (!read_exact(reader, 8U, 8U, &bytes)) {
            return false;
        }
        if (read_u32be(bytes, 0U) != 13U
            || read_u32be(bytes, 4U) != fourcc('I', 'H', 'D', 'R')) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        if (reader.source.size - 16U < 17U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        ImageDimensions found_dimensions;
        if (check_dimensions) {
            if (!read_exact(reader, 16U, 8U, &bytes)) {
                return false;
            }
            found_dimensions.width  = read_u32be(bytes, 0U);
            found_dimensions.height = read_u32be(bytes, 4U);
            if (!found_dimensions.valid()
                || found_dimensions.width > 0x7FFFFFFFU
                || found_dimensions.height > 0x7FFFFFFFU) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
        }
        if (!find_exif) {
            *dimensions = found_dimensions;
            return true;
        }

        uint64_t offset = 33U;
        for (uint32_t item = 0U; item < kMaxHeaderItems; ++item) {
            if (offset == reader.source.size) {
                *dimensions = found_dimensions;
                return true;
            }
            if (offset > reader.source.size
                || reader.source.size - offset < 12U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (!read_exact(reader, offset, 8U, &bytes)) {
                return false;
            }
            const uint32_t chunk_size = read_u32be(bytes, 0U);
            const uint32_t chunk_type = read_u32be(bytes, 4U);
            if (static_cast<uint64_t>(chunk_size)
                > reader.source.size - offset - 12U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            const uint64_t payload_offset = offset + 8U;
            if (chunk_type == fourcc('e', 'X', 'I', 'f')) {
                ExifRange found_exif { payload_offset, chunk_size };
                if (!validate_tiff_range(reader, found_exif)) {
                    return false;
                }
                *dimensions = found_dimensions;
                *exif       = found_exif;
                return true;
            }
            if (chunk_type == fourcc('I', 'E', 'N', 'D')) {
                *dimensions = found_dimensions;
                return true;
            }
            offset += 12U + static_cast<uint64_t>(chunk_size);
        }
        return reader.fail(QuickInfoStatus::LimitExceeded);
    }

    static bool read_webp_header(Reader& reader, bool check_dimensions,
                                 bool find_exif, ImageDimensions* dimensions,
                                 ExifRange* exif) noexcept
    {
        if (!check_dimensions && !find_exif) {
            return true;
        }
        if (reader.source.size < 12U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        std::span<const std::byte> bytes;
        if (!read_exact(reader, 0U, 12U, &bytes)) {
            return false;
        }
        if (read_u32be(bytes, 0U) != fourcc('R', 'I', 'F', 'F')
            || read_u32be(bytes, 8U) != fourcc('W', 'E', 'B', 'P')) {
            return reader.fail(QuickInfoStatus::Unsupported);
        }
        const uint64_t riff_size = read_u32le(bytes, 4U);
        if (riff_size < 4U || riff_size > reader.source.size - 8U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const uint64_t file_end = riff_size + 8U;
        uint64_t offset         = 12U;
        ImageDimensions found_dimensions;
        bool have_dimensions = false;
        bool first_chunk     = true;
        for (uint32_t item = 0U; offset < file_end; ++item) {
            if (item >= kMaxHeaderItems) {
                return reader.fail(QuickInfoStatus::LimitExceeded);
            }
            if (file_end - offset < 8U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (!read_exact(reader, offset, 8U, &bytes)) {
                return false;
            }
            const uint32_t type        = read_u32be(bytes, 0U);
            const uint64_t data_size   = read_u32le(bytes, 4U);
            const uint64_t data_offset = offset + 8U;
            const uint64_t padded_size = data_size + (data_size & 1U);
            if (padded_size > file_end - data_offset) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (first_chunk && type != fourcc('V', 'P', '8', 'X')
                && type != fourcc('V', 'P', '8', ' ')
                && type != fourcc('V', 'P', '8', 'L')) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            first_chunk = false;

            if (check_dimensions && type == fourcc('V', 'P', '8', 'X')) {
                if (offset != 12U || data_size != 10U || have_dimensions) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                if (!read_exact(reader, data_offset, 10U, &bytes)) {
                    return false;
                }
                found_dimensions.width
                    = 1U + static_cast<uint32_t>(byte_value(bytes[4U]))
                      + (static_cast<uint32_t>(byte_value(bytes[5U])) << 8U)
                      + (static_cast<uint32_t>(byte_value(bytes[6U])) << 16U);
                found_dimensions.height
                    = 1U + static_cast<uint32_t>(byte_value(bytes[7U]))
                      + (static_cast<uint32_t>(byte_value(bytes[8U])) << 8U)
                      + (static_cast<uint32_t>(byte_value(bytes[9U])) << 16U);
                if (static_cast<uint64_t>(found_dimensions.width)
                        * found_dimensions.height
                    > 0xFFFFFFFFULL) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                have_dimensions = true;
            } else if (check_dimensions && !have_dimensions
                       && type == fourcc('V', 'P', '8', ' ')) {
                if (data_size < 10U) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                if (!read_exact(reader, data_offset, 10U, &bytes)) {
                    return false;
                }
                const uint32_t frame_tag
                    = read_u32le(std::span<const std::byte>(bytes.data(), 4U),
                                 0U)
                      & 0x00FFFFFFU;
                if ((frame_tag & 1U) != 0U || byte_value(bytes[3U]) != 0x9DU
                    || byte_value(bytes[4U]) != 0x01U
                    || byte_value(bytes[5U]) != 0x2AU) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                const uint16_t raw_width = static_cast<uint16_t>(
                    byte_value(bytes[6U])
                    | (static_cast<uint16_t>(byte_value(bytes[7U])) << 8U));
                const uint16_t raw_height = static_cast<uint16_t>(
                    byte_value(bytes[8U])
                    | (static_cast<uint16_t>(byte_value(bytes[9U])) << 8U));
                found_dimensions.width  = raw_width & 0x3FFFU;
                found_dimensions.height = raw_height & 0x3FFFU;
                if (!found_dimensions.valid()) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                have_dimensions = true;
            } else if (check_dimensions && !have_dimensions
                       && type == fourcc('V', 'P', '8', 'L')) {
                if (data_size < 5U) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                if (!read_exact(reader, data_offset, 5U, &bytes)) {
                    return false;
                }
                if (byte_value(bytes[0U]) != 0x2FU) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                const uint32_t packed = read_u32le(bytes, 1U);
                if ((packed >> 29U) != 0U) {
                    return reader.fail(QuickInfoStatus::Unsupported);
                }
                found_dimensions.width  = (packed & 0x3FFFU) + 1U;
                found_dimensions.height = ((packed >> 14U) & 0x3FFFU) + 1U;
                have_dimensions         = true;
            }

            if (find_exif && type == fourcc('E', 'X', 'I', 'F')) {
                ExifRange found_exif;
                if (!read_exif_payload(reader, data_offset, data_size, true,
                                       &found_exif)) {
                    return false;
                }
                *dimensions = found_dimensions;
                *exif       = found_exif;
                return true;
            }
            if (check_dimensions && have_dimensions && !find_exif) {
                *dimensions = found_dimensions;
                return true;
            }
            offset = data_offset + padded_size;
        }
        if (check_dimensions && !have_dimensions) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        *dimensions = found_dimensions;
        return true;
    }

    static bool read_psd_header(Reader& reader, bool check_dimensions,
                                bool find_exif, ImageDimensions* dimensions,
                                ExifRange* exif) noexcept
    {
        if (!check_dimensions && !find_exif) {
            return true;
        }
        if (reader.source.size < 26U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        std::span<const std::byte> bytes;
        if (!read_exact(reader, 0U, 26U, &bytes)) {
            return false;
        }
        if (read_u32be(bytes, 0U) != fourcc('8', 'B', 'P', 'S')) {
            return reader.fail(QuickInfoStatus::Unsupported);
        }
        if (read_u16be(bytes, 4U) != 1U) {
            return reader.fail(QuickInfoStatus::Unsupported);
        }
        ImageDimensions found_dimensions;
        if (check_dimensions) {
            found_dimensions.height = read_u32be(bytes, 14U);
            found_dimensions.width  = read_u32be(bytes, 18U);
            if (!found_dimensions.valid() || found_dimensions.width > 30000U
                || found_dimensions.height > 30000U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
        }
        if (!find_exif) {
            *dimensions = found_dimensions;
            return true;
        }
        if (reader.source.size < 30U || !read_exact(reader, 26U, 4U, &bytes)) {
            if (reader.status == QuickInfoStatus::Ok) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            return false;
        }
        const uint64_t color_mode_size = read_u32be(bytes, 0U);
        if (color_mode_size > reader.source.size - 30U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const uint64_t resource_length_offset = 30U + color_mode_size;
        if (reader.source.size - resource_length_offset < 4U
            || !read_exact(reader, resource_length_offset, 4U, &bytes)) {
            if (reader.status == QuickInfoStatus::Ok) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            return false;
        }
        const uint64_t resource_size   = read_u32be(bytes, 0U);
        const uint64_t resource_offset = resource_length_offset + 4U;
        if (resource_size > reader.source.size - resource_offset) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const uint64_t resource_end = resource_offset + resource_size;
        uint64_t offset             = resource_offset;
        for (uint32_t item = 0U; offset < resource_end; ++item) {
            if (item >= kMaxHeaderItems) {
                return reader.fail(QuickInfoStatus::LimitExceeded);
            }
            if (resource_end - offset < 7U
                || !read_exact(reader, offset, 7U, &bytes)) {
                if (reader.status == QuickInfoStatus::Ok) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                return false;
            }
            if (read_u32be(bytes, 0U) != fourcc('8', 'B', 'I', 'M')) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            const uint16_t resource_id       = read_u16be(bytes, 4U);
            const uint64_t name_size         = 1U + byte_value(bytes[6U]);
            const uint64_t padded_name_size  = name_size + (name_size & 1U);
            const uint64_t bytes_before_size = 6U + padded_name_size;
            if (bytes_before_size > resource_end - offset
                || resource_end - offset - bytes_before_size < 4U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            const uint64_t size_offset = offset + bytes_before_size;
            if (!read_exact(reader, size_offset, 4U, &bytes)) {
                if (reader.status == QuickInfoStatus::Ok) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                return false;
            }
            const uint64_t data_size        = read_u32be(bytes, 0U);
            const uint64_t data_offset      = size_offset + 4U;
            const uint64_t padded_data_size = data_size + (data_size & 1U);
            if (padded_data_size > resource_end - data_offset) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (resource_id == 0x0422U) {
                ExifRange found_exif;
                if (!read_exif_payload(reader, data_offset, data_size, true,
                                       &found_exif)) {
                    return false;
                }
                *dimensions = found_dimensions;
                *exif       = found_exif;
                return true;
            }
            offset = data_offset + padded_data_size;
        }
        *dimensions = found_dimensions;
        return true;
    }

    static bool read_jp2_box(Reader& reader, uint64_t offset, uint64_t limit,
                             uint32_t* type, uint64_t* payload_offset,
                             uint64_t* box_end) noexcept
    {
        if (offset > limit || limit - offset < 8U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        std::span<const std::byte> bytes;
        if (!read_exact(reader, offset, 8U, &bytes)) {
            return false;
        }
        const uint32_t size32 = read_u32be(bytes, 0U);
        *type                 = read_u32be(bytes, 4U);
        uint64_t header_size  = 8U;
        uint64_t box_size     = size32;
        if (size32 == 1U) {
            if (limit - offset < 16U
                || !read_exact(reader, offset + 8U, 8U, &bytes)) {
                if (reader.status == QuickInfoStatus::Ok) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                return false;
            }
            header_size = 16U;
            box_size    = read_u64be(bytes, 0U);
        } else if (size32 == 0U) {
            box_size = limit - offset;
        }
        if (box_size < header_size || box_size > limit - offset) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        *payload_offset = offset + header_size;
        *box_end        = offset + box_size;
        return true;
    }

    static bool read_jp2_header(Reader& reader,
                                ImageDimensions* dimensions) noexcept
    {
        std::span<const std::byte> bytes;
        if (reader.source.size < 12U || !read_exact(reader, 0U, 12U, &bytes)) {
            if (reader.status == QuickInfoStatus::Ok) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            return false;
        }
        if (read_u32be(bytes, 0U) != 12U
            || read_u32be(bytes, 4U) != fourcc('j', 'P', ' ', ' ')
            || read_u32be(bytes, 8U) != 0x0D0A870AU) {
            return reader.fail(QuickInfoStatus::Unsupported);
        }
        uint64_t offset = 12U;
        for (uint32_t item = 0U; offset < reader.source.size; ++item) {
            if (item >= kMaxHeaderItems) {
                return reader.fail(QuickInfoStatus::LimitExceeded);
            }
            uint32_t type           = 0U;
            uint64_t payload_offset = 0U;
            uint64_t box_end        = 0U;
            if (!read_jp2_box(reader, offset, reader.source.size, &type,
                              &payload_offset, &box_end)) {
                return false;
            }
            if (type == fourcc('j', 'p', '2', 'h')) {
                uint64_t child_offset = payload_offset;
                uint32_t child        = 0U;
                for (; child < kMaxHeaderItems && child_offset < box_end;
                     ++child) {
                    uint32_t child_type    = 0U;
                    uint64_t child_payload = 0U;
                    uint64_t child_end     = 0U;
                    if (!read_jp2_box(reader, child_offset, box_end,
                                      &child_type, &child_payload,
                                      &child_end)) {
                        return false;
                    }
                    if (child_type == fourcc('i', 'h', 'd', 'r')) {
                        if (child_end - child_payload != 14U
                            || !read_exact(reader, child_payload, 8U, &bytes)) {
                            if (reader.status == QuickInfoStatus::Ok) {
                                return reader.fail(QuickInfoStatus::Malformed);
                            }
                            return false;
                        }
                        dimensions->height = read_u32be(bytes, 0U);
                        dimensions->width  = read_u32be(bytes, 4U);
                        if (!dimensions->valid()) {
                            return reader.fail(QuickInfoStatus::Malformed);
                        }
                        return true;
                    }
                    child_offset = child_end;
                }
                if (child_offset != box_end) {
                    return reader.fail(QuickInfoStatus::LimitExceeded);
                }
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (type == fourcc('j', 'p', '2', 'c')) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            offset = box_end;
        }
        return reader.fail(QuickInfoStatus::Malformed);
    }

}  // namespace

bool
read_quick_header(Reader& reader, ContainerFormat format, bool check_dimensions,
                  bool find_exif, ImageDimensions& dimensions,
                  ExifRange& exif) noexcept
{
    dimensions = {};
    exif       = {};
    ImageDimensions found_dimensions;
    ExifRange found_exif;
    bool ok = false;
    switch (format) {
    case ContainerFormat::Jpeg:
        ok = read_jpeg_header(reader, check_dimensions, find_exif,
                              &found_dimensions, &found_exif);
        break;
    case ContainerFormat::Png:
        ok = read_png_header(reader, check_dimensions, find_exif,
                             &found_dimensions, &found_exif);
        break;
    case ContainerFormat::Webp:
        ok = read_webp_header(reader, check_dimensions, find_exif,
                              &found_dimensions, &found_exif);
        break;
    case ContainerFormat::Psd:
        ok = read_psd_header(reader, check_dimensions, find_exif,
                             &found_dimensions, &found_exif);
        break;
    case ContainerFormat::Jp2:
        if (check_dimensions) {
            ok = read_jp2_header(reader, &found_dimensions);
        } else {
            ok = true;
        }
        break;
    default: return reader.fail(QuickInfoStatus::Unsupported);
    }
    if (ok) {
        dimensions = found_dimensions;
        exif       = found_exif;
    }
    return ok;
}

}  // namespace openmeta::quick_internal
