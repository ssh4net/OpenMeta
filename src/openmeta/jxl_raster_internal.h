// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace openmeta::detail {

struct JxlRasterFacts final {
    uint32_t width = 0U;
    uint32_t height = 0U;
    uint16_t orientation = 1U;
    uint16_t samples_per_pixel = 0U;
    std::array<uint16_t, kTransferTargetImageSpecMaxSamples> bits_per_sample {};
    std::array<uint16_t, kTransferTargetImageSpecMaxSamples> sample_format {};
};

namespace jxl_raster_internal {

    struct BitReader final {
        std::span<const std::byte> bytes {};
        size_t byte_offset = 0U;
        uint8_t bit_offset = 0U;
    };

    inline bool read_bits(BitReader* reader, uint8_t count,
                          uint32_t* out) noexcept
    {
        uint32_t value = 0U;
        for (uint8_t i = 0U; i < count; ++i) {
            if (reader->byte_offset >= reader->bytes.size()) {
                return false;
            }
            const uint8_t byte = std::to_integer<uint8_t>(
                reader->bytes[reader->byte_offset]);
            const uint32_t bit = static_cast<uint32_t>(
                (byte >> reader->bit_offset) & 1U);
            value |= bit << i;
            reader->bit_offset = static_cast<uint8_t>(reader->bit_offset + 1U);
            if (reader->bit_offset == 8U) {
                reader->bit_offset = 0U;
                reader->byte_offset += 1U;
            }
        }
        *out = value;
        return true;
    }

    inline bool read_bool(BitReader* reader, bool* out) noexcept
    {
        uint32_t value = 0U;
        if (!read_bits(reader, 1U, &value)) {
            return false;
        }
        *out = value != 0U;
        return true;
    }

    struct U32Choice final {
        uint32_t value_or_offset = 0U;
        uint8_t extra_bits = 0U;
        bool direct = false;
    };

    inline bool read_u32(BitReader* reader,
                         const std::array<U32Choice, 4>& choices,
                         uint32_t* out) noexcept
    {
        uint32_t selector = 0U;
        if (!read_bits(reader, 2U, &selector)) {
            return false;
        }
        const U32Choice& choice = choices[selector];
        if (choice.direct) {
            *out = choice.value_or_offset;
            return true;
        }
        uint32_t extra = 0U;
        if (!read_bits(reader, choice.extra_bits, &extra)
            || extra > UINT32_MAX - choice.value_or_offset) {
            return false;
        }
        *out = choice.value_or_offset + extra;
        return true;
    }

    inline constexpr std::array<U32Choice, 4> kSizeDimensionCode {{
        {1U, 9U, false}, {1U, 13U, false}, {1U, 18U, false},
        {1U, 30U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kIntegerDepthCode {{
        {8U, 0U, true}, {10U, 0U, true}, {12U, 0U, true},
        {1U, 6U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kFloatDepthCode {{
        {32U, 0U, true}, {16U, 0U, true}, {24U, 0U, true},
        {1U, 6U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kExtraChannelCountCode {{
        {0U, 0U, true}, {1U, 0U, true}, {2U, 4U, false}, {1U, 12U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kExtraChannelTypeCode {{
        {0U, 0U, true}, {1U, 0U, true}, {2U, 4U, false}, {18U, 6U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kDimensionShiftCode {{
        {0U, 0U, true}, {3U, 0U, true}, {4U, 0U, true}, {1U, 3U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kNameLengthCode {{
        {0U, 0U, true}, {0U, 4U, false}, {16U, 5U, false}, {48U, 10U, false},
    }};
    inline constexpr std::array<U32Choice, 4> kColorSpaceCode {{
        {0U, 0U, true}, {1U, 0U, true}, {2U, 4U, false}, {18U, 6U, false},
    }};

    inline bool read_size_header(BitReader* reader, uint32_t* width,
                                 uint32_t* height) noexcept
    {
        bool small = false;
        if (!read_bool(reader, &small)) {
            return false;
        }

        uint32_t y = 0U;
        if (small) {
            if (!read_bits(reader, 5U, &y)) {
                return false;
            }
            y = (y + 1U) * 8U;
        } else if (!read_u32(reader, kSizeDimensionCode, &y)) {
            return false;
        }

        uint32_t ratio = 0U;
        if (!read_bits(reader, 3U, &ratio)) {
            return false;
        }

        uint32_t x = 0U;
        if (ratio == 0U) {
            if (small) {
                if (!read_bits(reader, 5U, &x)) {
                    return false;
                }
                x = (x + 1U) * 8U;
            } else if (!read_u32(reader, kSizeDimensionCode, &x)) {
                return false;
            }
        } else {
            uint32_t numerator = 0U;
            uint32_t denominator = 0U;
            switch (ratio) {
            case 1U: numerator = 1U; denominator = 1U; break;
            case 2U: numerator = 12U; denominator = 10U; break;
            case 3U: numerator = 4U; denominator = 3U; break;
            case 4U: numerator = 3U; denominator = 2U; break;
            case 5U: numerator = 16U; denominator = 9U; break;
            case 6U: numerator = 5U; denominator = 4U; break;
            case 7U: numerator = 2U; denominator = 1U; break;
            default: return false;
            }
            x = static_cast<uint32_t>(
                (static_cast<uint64_t>(y) * numerator) / denominator);
        }
        if (x == 0U || y == 0U) {
            return false;
        }
        if (width) {
            *width = x;
        }
        if (height) {
            *height = y;
        }
        return true;
    }

    struct SampleDepth final {
        uint16_t bits = 0U;
        uint16_t sample_format = 0U;
    };

    inline TransferStatus read_sample_depth(BitReader* reader,
                                           SampleDepth* depth) noexcept
    {
        bool floating_point = false;
        if (!read_bool(reader, &floating_point)) {
            return TransferStatus::Malformed;
        }

        uint32_t bits = 0U;
        if (!read_u32(reader,
                      floating_point ? kFloatDepthCode : kIntegerDepthCode,
                      &bits)) {
            return TransferStatus::Malformed;
        }

        if (!floating_point) {
            if (bits == 0U || bits > 31U) {
                return TransferStatus::Malformed;
            }
            depth->bits = static_cast<uint16_t>(bits);
            depth->sample_format = 1U;
            return TransferStatus::Ok;
        }

        uint32_t exponent_bits_minus_one = 0U;
        if (!read_bits(reader, 4U, &exponent_bits_minus_one)) {
            return TransferStatus::Malformed;
        }
        const uint32_t exponent_bits = exponent_bits_minus_one + 1U;
        if (exponent_bits < 2U || exponent_bits > 8U || bits <= exponent_bits
            || bits - exponent_bits - 1U < 2U
            || bits - exponent_bits - 1U > 23U) {
            return TransferStatus::Malformed;
        }
        if (!((bits == 16U && exponent_bits == 5U)
              || (bits == 32U && exponent_bits == 8U))) {
            return TransferStatus::Unsupported;
        }
        depth->bits = static_cast<uint16_t>(bits);
        depth->sample_format = 3U;
        return TransferStatus::Ok;
    }

    inline TransferStatus skip_extra_channel_name(BitReader* reader) noexcept
    {
        uint32_t length = 0U;
        if (!read_u32(reader, kNameLengthCode, &length)) {
            return TransferStatus::Malformed;
        }
        if (length > 1071U) {
            return TransferStatus::Malformed;
        }
        for (uint32_t i = 0U; i < length; ++i) {
            uint32_t ignored = 0U;
            if (!read_bits(reader, 8U, &ignored)) {
                return TransferStatus::Malformed;
            }
        }
        return TransferStatus::Ok;
    }

    inline TransferStatus parse_header(BitReader* reader,
                                       JxlRasterFacts* facts) noexcept
    {
        uint32_t marker = 0U;
        uint32_t marker_end = 0U;
        if (!read_bits(reader, 8U, &marker)
            || !read_bits(reader, 8U, &marker_end)) {
            return TransferStatus::Malformed;
        }
        if (marker != 0xFFU || marker_end != 0x0AU) {
            return TransferStatus::Malformed;
        }
        if (!read_size_header(reader, &facts->width, &facts->height)) {
            return TransferStatus::Malformed;
        }

        bool metadata_all_default = false;
        if (!read_bool(reader, &metadata_all_default)) {
            return TransferStatus::Malformed;
        }
        if (metadata_all_default) {
            facts->orientation = 1U;
            facts->samples_per_pixel = 3U;
            for (uint16_t i = 0U; i < facts->samples_per_pixel; ++i) {
                facts->bits_per_sample[i] = 8U;
                facts->sample_format[i] = 1U;
            }
            return TransferStatus::Ok;
        }

        bool extra_fields = false;
        if (!read_bool(reader, &extra_fields)) {
            return TransferStatus::Malformed;
        }
        facts->orientation = 1U;
        if (extra_fields) {
            uint32_t orientation_minus_one = 0U;
            bool have_intrinsic_size = false;
            bool have_preview = false;
            bool have_animation = false;
            if (!read_bits(reader, 3U, &orientation_minus_one)
                || !read_bool(reader, &have_intrinsic_size)) {
                return TransferStatus::Malformed;
            }
            facts->orientation = static_cast<uint16_t>(
                orientation_minus_one + 1U);
            if (have_intrinsic_size
                && !read_size_header(reader, nullptr, nullptr)) {
                return TransferStatus::Malformed;
            }
            if (!read_bool(reader, &have_preview)) {
                return TransferStatus::Malformed;
            }
            if (have_preview) {
                return TransferStatus::Unsupported;
            }
            if (!read_bool(reader, &have_animation)) {
                return TransferStatus::Malformed;
            }
            if (have_animation) {
                return TransferStatus::Unsupported;
            }
        }

        SampleDepth color_depth;
        TransferStatus status = read_sample_depth(reader, &color_depth);
        if (status != TransferStatus::Ok) {
            return status;
        }
        bool modular_16_bit_buffer_sufficient = false;
        if (!read_bool(reader, &modular_16_bit_buffer_sufficient)) {
            return TransferStatus::Malformed;
        }

        uint32_t extra_channel_count = 0U;
        if (!read_u32(reader, kExtraChannelCountCode, &extra_channel_count)) {
            return TransferStatus::Malformed;
        }
        if (extra_channel_count > 1U) {
            return TransferStatus::Unsupported;
        }

        bool has_alpha = false;
        SampleDepth alpha_depth;
        if (extra_channel_count == 1U) {
            bool extra_channel_all_default = false;
            if (!read_bool(reader, &extra_channel_all_default)) {
                return TransferStatus::Malformed;
            }
            if (extra_channel_all_default) {
                has_alpha = true;
                alpha_depth.bits = 8U;
                alpha_depth.sample_format = 1U;
            } else {
                uint32_t extra_type = 0U;
                if (!read_u32(reader, kExtraChannelTypeCode, &extra_type)) {
                    return TransferStatus::Malformed;
                }
                if (extra_type != 0U) {
                    if (extra_type == 1U || extra_type == 2U
                        || extra_type == 3U || extra_type == 4U
                        || extra_type == 5U || extra_type == 6U
                        || extra_type == 16U || extra_type == 17U) {
                        return TransferStatus::Unsupported;
                    }
                    return TransferStatus::Malformed;
                }
                has_alpha = true;
                status = read_sample_depth(reader, &alpha_depth);
                if (status != TransferStatus::Ok) {
                    return status;
                }
                uint32_t dimension_shift = 0U;
                if (!read_u32(reader, kDimensionShiftCode, &dimension_shift)) {
                    return TransferStatus::Malformed;
                }
                if (dimension_shift > 3U) {
                    return TransferStatus::Malformed;
                }
                if (dimension_shift != 0U) {
                    return TransferStatus::Unsupported;
                }
                status = skip_extra_channel_name(reader);
                if (status != TransferStatus::Ok) {
                    return status;
                }
                bool alpha_associated = false;
                if (!read_bool(reader, &alpha_associated)) {
                    return TransferStatus::Malformed;
                }
            }
        }

        bool xyb_encoded = false;
        bool color_encoding_all_default = false;
        if (!read_bool(reader, &xyb_encoded)
            || !read_bool(reader, &color_encoding_all_default)) {
            return TransferStatus::Malformed;
        }
        uint32_t color_space = 0U;
        bool wants_icc = false;
        if (!color_encoding_all_default) {
            if (!read_bool(reader, &wants_icc)
                || !read_u32(reader, kColorSpaceCode, &color_space)) {
                return TransferStatus::Malformed;
            }
        }

        if (color_space > 3U) {
            return TransferStatus::Malformed;
        }
        uint16_t color_channels = 0U;
        if (color_space == 0U) {
            color_channels = 3U;
        } else if (color_space == 1U) {
            color_channels = 1U;
        } else if (color_space == 3U && !wants_icc) {
            return TransferStatus::Malformed;
        } else {
            return TransferStatus::Unsupported;
        }

        const uint16_t sample_count = static_cast<uint16_t>(
            color_channels + (has_alpha ? 1U : 0U));
        if (sample_count == 0U
            || sample_count > kTransferTargetImageSpecMaxSamples) {
            return TransferStatus::Unsupported;
        }
        facts->samples_per_pixel = sample_count;
        for (uint16_t i = 0U; i < color_channels; ++i) {
            facts->bits_per_sample[i] = color_depth.bits;
            facts->sample_format[i] = color_depth.sample_format;
        }
        if (has_alpha) {
            facts->bits_per_sample[color_channels] = alpha_depth.bits;
            facts->sample_format[color_channels] = alpha_depth.sample_format;
        }
        return TransferStatus::Ok;
    }

}  // namespace jxl_raster_internal

inline TransferStatus parse_jxl_raster_header(
    std::span<const std::byte> codestream_prefix, JxlRasterFacts* facts) noexcept
{
    if (!facts) {
        return TransferStatus::InvalidArgument;
    }
    jxl_raster_internal::BitReader reader;
    reader.bytes = codestream_prefix;
    JxlRasterFacts parsed;
    const TransferStatus status
        = jxl_raster_internal::parse_header(&reader, &parsed);
    if (status == TransferStatus::Ok) {
        *facts = parsed;
    }
    return status;
}

}  // namespace openmeta::detail
