// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace openmeta::detail {

struct BmffCodedRasterFacts final {
    uint32_t width            = 0U;
    uint32_t height           = 0U;
    uint16_t color_components = 0U;
    uint16_t bit_depth        = 0U;
};

namespace bmff_raster_codec_internal {

    inline constexpr size_t kMaxHevcConfigurationBytes    = 1024U * 1024U;
    inline constexpr size_t kMaxAv1ConfigurationBytes     = 1024U * 1024U;
    inline constexpr size_t kMaxAv1SequenceHeaderBytes    = 1024U * 1024U;
    inline constexpr size_t kMaxAv1FrameHeaderPrefixBytes = 128U;
    inline constexpr uint32_t kMaxAv1Obus                 = 4096U;

    struct BitReader final {
        std::span<const std::byte> bytes {};
        size_t byte_offset        = 0U;
        uint8_t bit_offset        = 0U;
        uint8_t current_byte      = 0U;
        uint8_t zero_run          = 0U;
        bool emulation_prevention = false;
    };

    inline bool read_bit_byte(BitReader* reader, uint8_t* out) noexcept
    {
        while (reader->byte_offset < reader->bytes.size()) {
            const uint8_t byte = std::to_integer<uint8_t>(
                reader->bytes[reader->byte_offset]);
            reader->byte_offset += 1U;
            if (reader->emulation_prevention && reader->zero_run >= 2U
                && byte == 3U) {
                if (reader->byte_offset >= reader->bytes.size()
                    || std::to_integer<uint8_t>(
                           reader->bytes[reader->byte_offset])
                           > 3U) {
                    return false;
                }
                reader->zero_run = 0U;
                continue;
            }
            if (byte == 0U) {
                if (reader->zero_run < 2U) {
                    reader->zero_run += 1U;
                }
            } else {
                reader->zero_run = 0U;
            }
            *out = byte;
            return true;
        }
        return false;
    }

    inline bool read_bits(BitReader* reader, uint8_t count,
                          uint32_t* out) noexcept
    {
        if (count > 32U) {
            return false;
        }
        uint32_t value = 0U;
        for (uint8_t i = 0U; i < count; ++i) {
            if (reader->bit_offset == 0U) {
                if (!read_bit_byte(reader, &reader->current_byte)) {
                    return false;
                }
            }
            value = (value << 1U)
                    | static_cast<uint32_t>(
                        (reader->current_byte
                         >> static_cast<uint8_t>(7U - reader->bit_offset))
                        & 1U);
            reader->bit_offset = static_cast<uint8_t>(reader->bit_offset + 1U);
            if (reader->bit_offset == 8U) {
                reader->bit_offset = 0U;
            }
        }
        *out = value;
        return true;
    }

    inline bool read_ue(BitReader* reader, uint32_t* out) noexcept
    {
        uint8_t leading_zero_bits = 0U;
        uint32_t bit              = 0U;
        do {
            if (!read_bits(reader, 1U, &bit)) {
                return false;
            }
            if (bit == 0U) {
                if (leading_zero_bits == 31U) {
                    return false;
                }
                leading_zero_bits = static_cast<uint8_t>(leading_zero_bits
                                                         + 1U);
            }
        } while (bit == 0U);

        uint32_t suffix = 0U;
        if (!read_bits(reader, leading_zero_bits, &suffix)) {
            return false;
        }
        const uint64_t value = ((uint64_t { 1U } << leading_zero_bits) - 1U)
                               + suffix;
        if (value > UINT32_MAX) {
            return false;
        }
        *out = static_cast<uint32_t>(value);
        return true;
    }

    struct ByteReader final {
        std::span<const std::byte> bytes {};
        size_t offset = 0U;
    };

    inline bool read_u8(ByteReader* reader, uint8_t* out) noexcept
    {
        if (reader->offset >= reader->bytes.size()) {
            return false;
        }
        *out = std::to_integer<uint8_t>(reader->bytes[reader->offset]);
        reader->offset += 1U;
        return true;
    }

    inline bool read_be16(ByteReader* reader, uint16_t* out) noexcept
    {
        uint8_t high = 0U;
        uint8_t low  = 0U;
        if (!read_u8(reader, &high) || !read_u8(reader, &low)) {
            return false;
        }
        *out = static_cast<uint16_t>((static_cast<uint16_t>(high) << 8U) | low);
        return true;
    }

    inline bool skip_bytes(ByteReader* reader, size_t count) noexcept
    {
        if (count > reader->bytes.size() - reader->offset) {
            return false;
        }
        reader->offset += count;
        return true;
    }

    struct HevcSpsFacts final {
        uint32_t width                  = 0U;
        uint32_t height                 = 0U;
        uint16_t color_components       = 0U;
        uint16_t bit_depth              = 0U;
        uint8_t chroma_format           = 0U;
        uint8_t bit_depth_luma_minus8   = 0U;
        uint8_t bit_depth_chroma_minus8 = 0U;
    };

    inline bool
    skip_hevc_profile_tier_level(BitReader* reader,
                                 uint8_t max_sub_layers_minus1) noexcept
    {
        uint32_t ignored = 0U;
        for (uint8_t i = 0U; i < 96U / 32U; ++i) {
            if (!read_bits(reader, 32U, &ignored)) {
                return false;
            }
        }

        bool sub_layer_profile_present[7] {};
        bool sub_layer_level_present[7] {};
        for (uint8_t i = 0U; i < max_sub_layers_minus1; ++i) {
            uint32_t profile = 0U;
            uint32_t level   = 0U;
            if (!read_bits(reader, 1U, &profile)
                || !read_bits(reader, 1U, &level)) {
                return false;
            }
            sub_layer_profile_present[i] = profile != 0U;
            sub_layer_level_present[i]   = level != 0U;
        }
        if (max_sub_layers_minus1 > 0U) {
            for (uint8_t i = max_sub_layers_minus1; i < 8U; ++i) {
                if (!read_bits(reader, 2U, &ignored) || ignored != 0U) {
                    return false;
                }
            }
        }
        for (uint8_t i = 0U; i < max_sub_layers_minus1; ++i) {
            if (sub_layer_profile_present[i]) {
                for (uint8_t j = 0U; j < 88U / 32U; ++j) {
                    const uint8_t count = j < 2U ? 32U : 24U;
                    if (!read_bits(reader, count, &ignored)) {
                        return false;
                    }
                }
            }
            if (sub_layer_level_present[i]
                && !read_bits(reader, 8U, &ignored)) {
                return false;
            }
        }
        return true;
    }

    inline TransferStatus parse_hevc_sps(std::span<const std::byte> nal,
                                         HevcSpsFacts* facts) noexcept
    {
        if (nal.size() < 3U) {
            return TransferStatus::Malformed;
        }
        const uint8_t header0  = std::to_integer<uint8_t>(nal[0]);
        const uint8_t header1  = std::to_integer<uint8_t>(nal[1]);
        const uint8_t nal_type = static_cast<uint8_t>((header0 >> 1U) & 0x3FU);
        const uint8_t layer_id = static_cast<uint8_t>(((header0 & 1U) << 5U)
                                                      | (header1 >> 3U));
        const uint8_t temporal_id_plus1 = static_cast<uint8_t>(header1 & 7U);
        if ((header0 & 0x80U) != 0U || nal_type != 33U
            || temporal_id_plus1 == 0U) {
            return TransferStatus::Malformed;
        }
        if (layer_id != 0U) {
            return TransferStatus::Unsupported;
        }

        BitReader reader;
        reader.bytes                = nal;
        reader.byte_offset          = 2U;
        reader.emulation_prevention = true;

        uint32_t ignored               = 0U;
        uint32_t max_sub_layers_minus1 = 0U;
        if (!read_bits(&reader, 4U, &ignored)
            || !read_bits(&reader, 3U, &max_sub_layers_minus1)
            || !read_bits(&reader, 1U, &ignored)) {
            return TransferStatus::Malformed;
        }
        if (max_sub_layers_minus1 > 6U) {
            return TransferStatus::Malformed;
        }
        if (!skip_hevc_profile_tier_level(
                &reader, static_cast<uint8_t>(max_sub_layers_minus1))) {
            return TransferStatus::Malformed;
        }

        uint32_t sps_id                     = 0U;
        uint32_t chroma_format_idc          = 0U;
        uint32_t separate_colour_plane_flag = 0U;
        uint32_t coded_width                = 0U;
        uint32_t coded_height               = 0U;
        uint32_t conformance_window_flag    = 0U;
        uint32_t left                       = 0U;
        uint32_t right                      = 0U;
        uint32_t top                        = 0U;
        uint32_t bottom                     = 0U;
        uint32_t luma_minus8                = 0U;
        uint32_t chroma_minus8              = 0U;
        if (!read_ue(&reader, &sps_id) || !read_ue(&reader, &chroma_format_idc)
            || chroma_format_idc > 3U) {
            return TransferStatus::Malformed;
        }
        if (chroma_format_idc == 3U
            && !read_bits(&reader, 1U, &separate_colour_plane_flag)) {
            return TransferStatus::Malformed;
        }
        if (!read_ue(&reader, &coded_width) || !read_ue(&reader, &coded_height)
            || coded_width == 0U || coded_height == 0U
            || !read_bits(&reader, 1U, &conformance_window_flag)) {
            return TransferStatus::Malformed;
        }
        if (conformance_window_flag != 0U
            && (!read_ue(&reader, &left) || !read_ue(&reader, &right)
                || !read_ue(&reader, &top) || !read_ue(&reader, &bottom))) {
            return TransferStatus::Malformed;
        }
        if (!read_ue(&reader, &luma_minus8) || !read_ue(&reader, &chroma_minus8)
            || luma_minus8 > 7U || chroma_minus8 > 7U) {
            return TransferStatus::Malformed;
        }
        if (luma_minus8 != chroma_minus8) {
            return TransferStatus::Unsupported;
        }

        uint32_t sub_width  = 1U;
        uint32_t sub_height = 1U;
        if (chroma_format_idc == 1U) {
            sub_width  = 2U;
            sub_height = 2U;
        } else if (chroma_format_idc == 2U) {
            sub_width = 2U;
        }
        if (chroma_format_idc == 0U || separate_colour_plane_flag != 0U) {
            sub_width  = 1U;
            sub_height = 1U;
        }

        const uint64_t crop_width = static_cast<uint64_t>(sub_width)
                                    * (static_cast<uint64_t>(left) + right);
        const uint64_t crop_height = static_cast<uint64_t>(sub_height)
                                     * (static_cast<uint64_t>(top) + bottom);
        if (crop_width >= coded_width || crop_height >= coded_height) {
            return TransferStatus::Malformed;
        }
        facts->width  = static_cast<uint32_t>(coded_width - crop_width);
        facts->height = static_cast<uint32_t>(coded_height - crop_height);
        facts->color_components      = chroma_format_idc == 0U ? 1U : 3U;
        facts->bit_depth             = static_cast<uint16_t>(8U + luma_minus8);
        facts->chroma_format         = static_cast<uint8_t>(chroma_format_idc);
        facts->bit_depth_luma_minus8 = static_cast<uint8_t>(luma_minus8);
        facts->bit_depth_chroma_minus8 = static_cast<uint8_t>(chroma_minus8);
        return TransferStatus::Ok;
    }

    inline bool same_hevc_sps_facts(const HevcSpsFacts& left,
                                    const HevcSpsFacts& right) noexcept
    {
        return left.width == right.width && left.height == right.height
               && left.color_components == right.color_components
               && left.bit_depth == right.bit_depth
               && left.chroma_format == right.chroma_format
               && left.bit_depth_luma_minus8 == right.bit_depth_luma_minus8
               && left.bit_depth_chroma_minus8 == right.bit_depth_chroma_minus8;
    }

    inline TransferStatus parse_hvcc(std::span<const std::byte> hvcc,
                                     BmffCodedRasterFacts* facts) noexcept
    {
        if (hvcc.size() > kMaxHevcConfigurationBytes) {
            return TransferStatus::LimitExceeded;
        }
        if (hvcc.size() < 23U) {
            return TransferStatus::Malformed;
        }
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(hvcc.data());
        if (bytes[0] != 1U) {
            return TransferStatus::Unsupported;
        }
        if ((bytes[13] & 0xF0U) != 0xF0U || (bytes[15] & 0xFCU) != 0xFCU
            || (bytes[16] & 0xFCU) != 0xFCU || (bytes[17] & 0xF8U) != 0xF8U
            || (bytes[18] & 0xF8U) != 0xF8U) {
            return TransferStatus::Malformed;
        }
        const uint8_t hvcc_chroma_format = static_cast<uint8_t>(bytes[16] & 3U);
        const uint8_t hvcc_luma_minus8   = static_cast<uint8_t>(bytes[17] & 7U);
        const uint8_t hvcc_chroma_minus8 = static_cast<uint8_t>(bytes[18] & 7U);

        ByteReader reader;
        reader.bytes              = hvcc;
        reader.offset             = 23U;
        const uint8_t array_count = bytes[22];
        bool found_sps            = false;
        HevcSpsFacts first_sps;
        for (uint16_t array_index = 0U; array_index < array_count;
             ++array_index) {
            uint8_t array_header = 0U;
            uint16_t nal_count   = 0U;
            if (!read_u8(&reader, &array_header)
                || !read_be16(&reader, &nal_count)) {
                return TransferStatus::Malformed;
            }
            // libheif/x265 writes bit 6 as one in hvcC array headers. It is
            // reserved by ISO/IEC 14496-15, so ignore it while preserving the
            // six-bit NAL type used to locate each parameter set.
            const uint8_t array_type = static_cast<uint8_t>(array_header
                                                            & 0x3FU);
            for (uint32_t nal_index = 0U; nal_index < nal_count; ++nal_index) {
                uint16_t nal_size = 0U;
                if (!read_be16(&reader, &nal_size) || nal_size < 2U
                    || nal_size > reader.bytes.size() - reader.offset) {
                    return TransferStatus::Malformed;
                }
                const std::span<const std::byte> nal
                    = reader.bytes.subspan(reader.offset, nal_size);
                const uint8_t header0  = std::to_integer<uint8_t>(nal[0]);
                const uint8_t header1  = std::to_integer<uint8_t>(nal[1]);
                const uint8_t nal_type = static_cast<uint8_t>((header0 >> 1U)
                                                              & 0x3FU);
                if ((header0 & 0x80U) != 0U || (header1 & 7U) == 0U
                    || nal_type != array_type) {
                    return TransferStatus::Malformed;
                }
                if (array_type == 33U) {
                    HevcSpsFacts parsed_sps;
                    const TransferStatus status = parse_hevc_sps(nal,
                                                                 &parsed_sps);
                    if (status != TransferStatus::Ok) {
                        return status;
                    }
                    if (!found_sps) {
                        first_sps = parsed_sps;
                        found_sps = true;
                    } else if (!same_hevc_sps_facts(first_sps, parsed_sps)) {
                        return TransferStatus::Unsupported;
                    }
                }
                reader.offset += nal_size;
            }
        }
        if (reader.offset != reader.bytes.size()) {
            return TransferStatus::Malformed;
        }
        if (!found_sps) {
            return TransferStatus::Unsupported;
        }
        if (first_sps.chroma_format != hvcc_chroma_format
            || first_sps.bit_depth_luma_minus8 != hvcc_luma_minus8
            || first_sps.bit_depth_chroma_minus8 != hvcc_chroma_minus8) {
            return TransferStatus::Malformed;
        }
        facts->width            = first_sps.width;
        facts->height           = first_sps.height;
        facts->color_components = first_sps.color_components;
        facts->bit_depth        = first_sps.bit_depth;
        return TransferStatus::Ok;
    }

    struct Av1SequenceFacts final {
        uint32_t max_width                   = 0U;
        uint32_t max_height                  = 0U;
        uint32_t frame_width_bits            = 0U;
        uint32_t frame_height_bits           = 0U;
        uint32_t frame_id_length             = 0U;
        uint32_t order_hint_bits             = 0U;
        uint16_t color_components            = 0U;
        uint16_t bit_depth                   = 0U;
        uint8_t profile                      = 0U;
        uint8_t level                        = 0U;
        uint8_t tier                         = 0U;
        uint8_t chroma_position              = 0U;
        bool reduced_still_picture_header    = false;
        bool frame_id_numbers_present        = false;
        bool seq_choose_screen_content_tools = false;
        bool seq_force_screen_content_tools  = false;
        bool seq_choose_integer_mv           = false;
        bool enable_superres                 = false;
        bool monochrome                      = false;
        bool subsampling_x                   = false;
        bool subsampling_y                   = false;
    };

    inline TransferStatus
    parse_av1_color_config(BitReader* reader, Av1SequenceFacts* facts) noexcept
    {
        uint32_t high_bitdepth             = 0U;
        uint32_t twelve_bit                = 0U;
        uint32_t mono                      = 0U;
        uint32_t color_description_present = 0U;
        uint32_t color_primaries           = 2U;
        uint32_t transfer_characteristics  = 2U;
        uint32_t matrix_coefficients       = 2U;
        uint32_t color_range               = 0U;
        uint32_t subsampling_x             = 0U;
        uint32_t subsampling_y             = 0U;
        uint32_t chroma_position           = 0U;
        uint32_t separate_uv_delta_q       = 0U;
        if (!read_bits(reader, 1U, &high_bitdepth)) {
            return TransferStatus::Malformed;
        }
        if (facts->profile == 2U && high_bitdepth != 0U
            && !read_bits(reader, 1U, &twelve_bit)) {
            return TransferStatus::Malformed;
        }
        facts->bit_depth = twelve_bit != 0U      ? 12U
                           : high_bitdepth != 0U ? 10U
                                                 : 8U;
        if (facts->profile != 1U && !read_bits(reader, 1U, &mono)) {
            return TransferStatus::Malformed;
        }
        facts->monochrome = mono != 0U;
        if (!read_bits(reader, 1U, &color_description_present)) {
            return TransferStatus::Malformed;
        }
        if (color_description_present != 0U
            && (!read_bits(reader, 8U, &color_primaries)
                || !read_bits(reader, 8U, &transfer_characteristics)
                || !read_bits(reader, 8U, &matrix_coefficients))) {
            return TransferStatus::Malformed;
        }
        if (facts->monochrome) {
            if (!read_bits(reader, 1U, &color_range)) {
                return TransferStatus::Malformed;
            }
            subsampling_x = 1U;
            subsampling_y = 1U;
        } else if (color_primaries == 1U && transfer_characteristics == 13U
                   && matrix_coefficients == 0U) {
            color_range = 1U;
        } else {
            if (!read_bits(reader, 1U, &color_range)) {
                return TransferStatus::Malformed;
            }
            if (facts->profile == 0U) {
                subsampling_x = 1U;
                subsampling_y = 1U;
            } else if (facts->profile == 1U) {
                subsampling_x = 0U;
                subsampling_y = 0U;
            } else if (facts->bit_depth == 12U) {
                if (!read_bits(reader, 1U, &subsampling_x)) {
                    return TransferStatus::Malformed;
                }
                if (subsampling_x != 0U
                    && !read_bits(reader, 1U, &subsampling_y)) {
                    return TransferStatus::Malformed;
                }
            } else {
                subsampling_x = 1U;
                subsampling_y = 0U;
            }
            if (subsampling_x != 0U && subsampling_y != 0U
                && !read_bits(reader, 2U, &chroma_position)) {
                return TransferStatus::Malformed;
            }
        }
        if (!facts->monochrome
            && !read_bits(reader, 1U, &separate_uv_delta_q)) {
            return TransferStatus::Malformed;
        }
        if (chroma_position == 3U) {
            return TransferStatus::Malformed;
        }
        facts->color_components = facts->monochrome ? 1U : 3U;
        facts->subsampling_x    = subsampling_x != 0U;
        facts->subsampling_y    = subsampling_y != 0U;
        facts->chroma_position  = static_cast<uint8_t>(chroma_position);
        return TransferStatus::Ok;
    }

    inline TransferStatus
    parse_av1_sequence_header(std::span<const std::byte> payload,
                              Av1SequenceFacts* facts) noexcept
    {
        BitReader reader;
        reader.bytes            = payload;
        uint32_t profile        = 0U;
        uint32_t still_picture  = 0U;
        uint32_t reduced_header = 0U;
        if (!read_bits(&reader, 3U, &profile)
            || !read_bits(&reader, 1U, &still_picture)
            || !read_bits(&reader, 1U, &reduced_header) || profile > 2U) {
            return TransferStatus::Malformed;
        }
        if (reduced_header != 0U && still_picture == 0U) {
            return TransferStatus::Malformed;
        }
        facts->profile                      = static_cast<uint8_t>(profile);
        facts->reduced_still_picture_header = reduced_header != 0U;

        uint32_t decoder_model_present         = 0U;
        uint32_t initial_display_delay_present = 0U;
        uint32_t operating_points_minus1       = 0U;
        uint32_t operating_point_idc           = 0U;
        if (facts->reduced_still_picture_header) {
            uint32_t level = 0U;
            if (!read_bits(&reader, 5U, &level)) {
                return TransferStatus::Malformed;
            }
            facts->level = static_cast<uint8_t>(level);
            facts->tier  = 0U;
        } else {
            uint32_t timing_info_present    = 0U;
            uint32_t equal_picture_interval = 0U;
            uint32_t ignored                = 0U;
            if (!read_bits(&reader, 1U, &timing_info_present)) {
                return TransferStatus::Malformed;
            }
            if (timing_info_present != 0U) {
                if (!read_bits(&reader, 32U, &ignored)
                    || !read_bits(&reader, 32U, &ignored)
                    || !read_bits(&reader, 1U, &equal_picture_interval)) {
                    return TransferStatus::Malformed;
                }
                if (equal_picture_interval != 0U) {
                    uint32_t ticks_minus1 = 0U;
                    if (!read_ue(&reader, &ticks_minus1)) {
                        return TransferStatus::Malformed;
                    }
                }
                if (!read_bits(&reader, 1U, &decoder_model_present)) {
                    return TransferStatus::Malformed;
                }
                if (decoder_model_present != 0U) {
                    return TransferStatus::Unsupported;
                }
            }
            if (!read_bits(&reader, 1U, &initial_display_delay_present)
                || !read_bits(&reader, 5U, &operating_points_minus1)) {
                return TransferStatus::Malformed;
            }
            if (operating_points_minus1 != 0U) {
                return TransferStatus::Unsupported;
            }
            uint32_t level = 0U;
            if (!read_bits(&reader, 12U, &operating_point_idc)
                || !read_bits(&reader, 5U, &level)) {
                return TransferStatus::Malformed;
            }
            if (level > 7U) {
                uint32_t tier = 0U;
                if (!read_bits(&reader, 1U, &tier)) {
                    return TransferStatus::Malformed;
                }
                facts->tier = static_cast<uint8_t>(tier);
            }
            facts->level = static_cast<uint8_t>(level);
            if (initial_display_delay_present != 0U) {
                uint32_t initial_delay_present_for_op0 = 0U;
                uint32_t initial_display_delay_minus1  = 0U;
                if (!read_bits(&reader, 1U, &initial_delay_present_for_op0)) {
                    return TransferStatus::Malformed;
                }
                if (initial_delay_present_for_op0 != 0U
                    && !read_bits(&reader, 4U, &initial_display_delay_minus1)) {
                    return TransferStatus::Malformed;
                }
            }
            if (operating_point_idc != 0U) {
                return TransferStatus::Unsupported;
            }
        }

        uint32_t width_bits_minus1  = 0U;
        uint32_t height_bits_minus1 = 0U;
        uint32_t width_minus1       = 0U;
        uint32_t height_minus1      = 0U;
        if (!read_bits(&reader, 4U, &width_bits_minus1)
            || !read_bits(&reader, 4U, &height_bits_minus1)
            || !read_bits(&reader, static_cast<uint8_t>(width_bits_minus1 + 1U),
                          &width_minus1)
            || !read_bits(&reader,
                          static_cast<uint8_t>(height_bits_minus1 + 1U),
                          &height_minus1)) {
            return TransferStatus::Malformed;
        }
        facts->frame_width_bits  = width_bits_minus1 + 1U;
        facts->frame_height_bits = height_bits_minus1 + 1U;
        facts->max_width         = width_minus1 + 1U;
        facts->max_height        = height_minus1 + 1U;

        uint32_t frame_id_numbers_present = 0U;
        if (!facts->reduced_still_picture_header) {
            if (!read_bits(&reader, 1U, &frame_id_numbers_present)) {
                return TransferStatus::Malformed;
            }
            if (frame_id_numbers_present != 0U) {
                uint32_t delta_frame_id_length_minus2      = 0U;
                uint32_t additional_frame_id_length_minus1 = 0U;
                if (!read_bits(&reader, 4U, &delta_frame_id_length_minus2)
                    || !read_bits(&reader, 3U,
                                  &additional_frame_id_length_minus1)) {
                    return TransferStatus::Malformed;
                }
                facts->frame_id_length = delta_frame_id_length_minus2
                                         + additional_frame_id_length_minus1
                                         + 3U;
            }
        }
        facts->frame_id_numbers_present = frame_id_numbers_present != 0U;

        uint32_t ignored = 0U;
        if (!read_bits(&reader, 1U, &ignored)
            || !read_bits(&reader, 1U, &ignored)
            || !read_bits(&reader, 1U, &ignored)) {
            return TransferStatus::Malformed;
        }
        if (!facts->reduced_still_picture_header) {
            uint32_t enable_order_hint  = 0U;
            uint32_t seq_choose_screen  = 0U;
            uint32_t seq_force_screen   = 0U;
            uint32_t seq_choose_integer = 0U;
            uint32_t seq_force_integer  = 0U;
            if (!read_bits(&reader, 1U, &ignored)
                || !read_bits(&reader, 1U, &ignored)
                || !read_bits(&reader, 1U, &ignored)
                || !read_bits(&reader, 1U, &ignored)
                || !read_bits(&reader, 1U, &enable_order_hint)) {
                return TransferStatus::Malformed;
            }
            if (enable_order_hint != 0U
                && (!read_bits(&reader, 1U, &ignored)
                    || !read_bits(&reader, 1U, &ignored))) {
                return TransferStatus::Malformed;
            }
            if (!read_bits(&reader, 1U, &seq_choose_screen)) {
                return TransferStatus::Malformed;
            }
            if (seq_choose_screen == 0U
                && !read_bits(&reader, 1U, &seq_force_screen)) {
                return TransferStatus::Malformed;
            }
            if (seq_choose_screen != 0U || seq_force_screen != 0U) {
                if (!read_bits(&reader, 1U, &seq_choose_integer)) {
                    return TransferStatus::Malformed;
                }
                if (seq_choose_integer == 0U
                    && !read_bits(&reader, 1U, &seq_force_integer)) {
                    return TransferStatus::Malformed;
                }
            } else {
                seq_choose_integer = 1U;
            }
            if (enable_order_hint != 0U) {
                uint32_t order_hint_bits_minus1 = 0U;
                if (!read_bits(&reader, 3U, &order_hint_bits_minus1)) {
                    return TransferStatus::Malformed;
                }
                facts->order_hint_bits = order_hint_bits_minus1 + 1U;
            }
            facts->seq_choose_screen_content_tools = seq_choose_screen != 0U;
            facts->seq_force_screen_content_tools  = seq_choose_screen != 0U
                                                    || seq_force_screen != 0U;
            facts->seq_choose_integer_mv = seq_choose_integer != 0U;
        } else {
            facts->seq_choose_screen_content_tools = true;
            facts->seq_force_screen_content_tools  = true;
            facts->seq_choose_integer_mv           = true;
        }

        uint32_t enable_superres = 0U;
        if (!read_bits(&reader, 1U, &enable_superres)
            || !read_bits(&reader, 1U, &ignored)
            || !read_bits(&reader, 1U, &ignored)) {
            return TransferStatus::Malformed;
        }
        facts->enable_superres = enable_superres != 0U;
        TransferStatus status  = parse_av1_color_config(&reader, facts);
        if (status != TransferStatus::Ok) {
            return status;
        }
        if (!read_bits(&reader, 1U, &ignored)) {
            return TransferStatus::Malformed;
        }
        return TransferStatus::Ok;
    }

    struct Av1ConfigFacts final {
        uint8_t profile                         = 0U;
        uint8_t level                           = 0U;
        uint8_t tier                            = 0U;
        uint8_t chroma_position                 = 0U;
        bool high_bitdepth                      = false;
        bool twelve_bit                         = false;
        bool monochrome                         = false;
        bool subsampling_x                      = false;
        bool subsampling_y                      = false;
        bool initial_presentation_delay_present = false;
    };

    inline TransferStatus
    parse_av1_config_record(std::span<const std::byte> av1c,
                            Av1ConfigFacts* config,
                            std::span<const std::byte>* config_obus) noexcept
    {
        if (av1c.size() > kMaxAv1ConfigurationBytes) {
            return TransferStatus::LimitExceeded;
        }
        if (av1c.size() < 4U) {
            return TransferStatus::Malformed;
        }
        const uint8_t byte0 = std::to_integer<uint8_t>(av1c[0]);
        const uint8_t byte1 = std::to_integer<uint8_t>(av1c[1]);
        const uint8_t byte2 = std::to_integer<uint8_t>(av1c[2]);
        const uint8_t byte3 = std::to_integer<uint8_t>(av1c[3]);
        if ((byte0 & 0x80U) == 0U || (byte0 & 0x7FU) != 1U
            || (byte3 & 0xE0U) != 0U) {
            return TransferStatus::Malformed;
        }
        config->profile         = static_cast<uint8_t>(byte1 >> 5U);
        config->level           = static_cast<uint8_t>(byte1 & 0x1FU);
        config->tier            = static_cast<uint8_t>(byte2 >> 7U);
        config->high_bitdepth   = (byte2 & 0x40U) != 0U;
        config->twelve_bit      = (byte2 & 0x20U) != 0U;
        config->monochrome      = (byte2 & 0x10U) != 0U;
        config->subsampling_x   = (byte2 & 0x08U) != 0U;
        config->subsampling_y   = (byte2 & 0x04U) != 0U;
        config->chroma_position = static_cast<uint8_t>(byte2 & 3U);
        config->initial_presentation_delay_present = (byte3 & 0x10U) != 0U;
        if (config->profile > 2U || config->chroma_position == 3U
            || (!config->high_bitdepth && config->twelve_bit)
            || (config->twelve_bit && config->profile != 2U)
            || (!config->initial_presentation_delay_present
                && (byte3 & 0x0FU) != 0U)) {
            return TransferStatus::Malformed;
        }
        *config_obus = av1c.subspan(4U);
        return TransferStatus::Ok;
    }

    struct Av1ObuSummary final {
        Av1SequenceFacts sequence {};
        std::span<const std::byte> sequence_obu {};
        uint32_t width              = 0U;
        uint32_t height             = 0U;
        uint32_t sequence_count     = 0U;
        uint32_t frame_header_count = 0U;
    };

    inline bool read_leb128(std::span<const std::byte> bytes, size_t* offset,
                            size_t* value) noexcept
    {
        size_t decoded = 0U;
        for (uint8_t byte_index = 0U; byte_index < 8U; ++byte_index) {
            if (*offset >= bytes.size()) {
                return false;
            }
            const uint8_t byte = std::to_integer<uint8_t>(bytes[*offset]);
            *offset += 1U;
            const size_t payload = static_cast<size_t>(byte & 0x7FU);
            const uint8_t shift  = static_cast<uint8_t>(byte_index * 7U);
            if (shift >= sizeof(size_t) * 8U || payload > (SIZE_MAX >> shift)) {
                return false;
            }
            decoded |= payload << shift;
            if ((byte & 0x80U) == 0U) {
                *value = decoded;
                return true;
            }
        }
        return false;
    }

    inline TransferStatus
    parse_av1_frame_header(std::span<const std::byte> payload,
                           const Av1SequenceFacts& sequence, uint32_t* width,
                           uint32_t* height) noexcept
    {
        if (payload.empty()) {
            return TransferStatus::Malformed;
        }
        BitReader reader;
        reader.bytes = payload;
        if (!sequence.reduced_still_picture_header) {
            uint32_t show_existing_frame = 0U;
            uint32_t frame_type          = 0U;
            uint32_t show_frame          = 0U;
            if (!read_bits(&reader, 1U, &show_existing_frame)) {
                return TransferStatus::Malformed;
            }
            if (show_existing_frame != 0U) {
                return TransferStatus::Unsupported;
            }
            if (!read_bits(&reader, 2U, &frame_type)
                || !read_bits(&reader, 1U, &show_frame)) {
                return TransferStatus::Malformed;
            }
            if (frame_type != 0U || show_frame == 0U) {
                return TransferStatus::Unsupported;
            }
        }

        uint32_t ignored = 0U;
        if (!read_bits(&reader, 1U, &ignored)) {
            return TransferStatus::Malformed;
        }
        uint32_t allow_screen_content_tools = 0U;
        if (sequence.seq_choose_screen_content_tools) {
            if (!read_bits(&reader, 1U, &allow_screen_content_tools)) {
                return TransferStatus::Malformed;
            }
        } else {
            allow_screen_content_tools = sequence.seq_force_screen_content_tools
                                             ? 1U
                                             : 0U;
        }
        if (allow_screen_content_tools != 0U && sequence.seq_choose_integer_mv
            && !read_bits(&reader, 1U, &ignored)) {
            return TransferStatus::Malformed;
        }
        if (sequence.frame_id_numbers_present
            && !read_bits(&reader,
                          static_cast<uint8_t>(sequence.frame_id_length),
                          &ignored)) {
            return TransferStatus::Malformed;
        }

        uint32_t frame_size_override = 0U;
        if (!sequence.reduced_still_picture_header
            && !read_bits(&reader, 1U, &frame_size_override)) {
            return TransferStatus::Malformed;
        }
        if (sequence.order_hint_bits != 0U
            && !read_bits(&reader,
                          static_cast<uint8_t>(sequence.order_hint_bits),
                          &ignored)) {
            return TransferStatus::Malformed;
        }

        uint32_t frame_width  = sequence.max_width;
        uint32_t frame_height = sequence.max_height;
        if (frame_size_override != 0U) {
            uint32_t frame_width_minus1  = 0U;
            uint32_t frame_height_minus1 = 0U;
            if (!read_bits(&reader,
                           static_cast<uint8_t>(sequence.frame_width_bits),
                           &frame_width_minus1)
                || !read_bits(&reader,
                              static_cast<uint8_t>(sequence.frame_height_bits),
                              &frame_height_minus1)) {
                return TransferStatus::Malformed;
            }
            frame_width  = frame_width_minus1 + 1U;
            frame_height = frame_height_minus1 + 1U;
        }
        if (frame_width == 0U || frame_height == 0U
            || frame_width > sequence.max_width
            || frame_height > sequence.max_height) {
            return TransferStatus::Malformed;
        }

        if (sequence.enable_superres) {
            uint32_t use_superres = 0U;
            if (!read_bits(&reader, 1U, &use_superres)) {
                return TransferStatus::Malformed;
            }
            if (use_superres != 0U && !read_bits(&reader, 3U, &ignored)) {
                return TransferStatus::Malformed;
            }
        }
        *width  = frame_width;
        *height = frame_height;
        return TransferStatus::Ok;
    }

    inline TransferStatus scan_av1_obus(std::span<const std::byte> bytes,
                                        bool require_sequence,
                                        bool require_frame_header,
                                        Av1ObuSummary* summary) noexcept
    {
        if (!require_frame_header && bytes.size() > kMaxAv1ConfigurationBytes) {
            return TransferStatus::LimitExceeded;
        }
        size_t offset      = 0U;
        uint32_t obu_count = 0U;
        while (offset < bytes.size()) {
            if (obu_count == kMaxAv1Obus) {
                return TransferStatus::LimitExceeded;
            }
            obu_count += 1U;
            const size_t obu_start = offset;
            const uint8_t header   = std::to_integer<uint8_t>(bytes[offset]);
            offset += 1U;
            if ((header & 0x81U) != 0U) {
                return TransferStatus::Malformed;
            }
            const uint8_t obu_type   = static_cast<uint8_t>((header >> 3U)
                                                            & 0x0FU);
            const bool has_extension = (header & 0x04U) != 0U;
            const bool has_size      = (header & 0x02U) != 0U;
            if (has_extension) {
                if (offset >= bytes.size()) {
                    return TransferStatus::Malformed;
                }
                const uint8_t extension = std::to_integer<uint8_t>(
                    bytes[offset]);
                offset += 1U;
                if ((extension & 7U) != 0U) {
                    return TransferStatus::Malformed;
                }
                if ((extension >> 5U) != 0U || ((extension >> 3U) & 3U) != 0U) {
                    return TransferStatus::Unsupported;
                }
            }
            size_t payload_size = 0U;
            if (has_size) {
                if (!read_leb128(bytes, &offset, &payload_size)
                    || payload_size > bytes.size() - offset) {
                    return TransferStatus::Malformed;
                }
            } else {
                if (!require_frame_header) {
                    return TransferStatus::Malformed;
                }
                payload_size = bytes.size() - offset;
            }
            const size_t payload_offset = offset;
            const std::span<const std::byte> payload
                = bytes.subspan(payload_offset, payload_size);
            offset += payload_size;
            const std::span<const std::byte> full_obu
                = bytes.subspan(obu_start, offset - obu_start);

            if (obu_type == 1U) {
                if (summary->sequence_count != 0U
                    || summary->frame_header_count != 0U) {
                    return TransferStatus::Malformed;
                }
                if (payload_size > kMaxAv1SequenceHeaderBytes) {
                    return TransferStatus::LimitExceeded;
                }
                const TransferStatus status
                    = parse_av1_sequence_header(payload, &summary->sequence);
                if (status != TransferStatus::Ok) {
                    return status;
                }
                summary->sequence_count = 1U;
                summary->sequence_obu   = full_obu;
            } else if (obu_type == 3U || obu_type == 6U) {
                if (!require_frame_header) {
                    return TransferStatus::Unsupported;
                }
                if (summary->sequence_count == 0U) {
                    return TransferStatus::Malformed;
                }
                if (summary->frame_header_count != 0U) {
                    return TransferStatus::Unsupported;
                }
                summary->frame_header_count                   = 1U;
                const std::span<const std::byte> frame_prefix = payload.first(
                    payload.size() < kMaxAv1FrameHeaderPrefixBytes
                        ? payload.size()
                        : kMaxAv1FrameHeaderPrefixBytes);
                const TransferStatus frame_status
                    = parse_av1_frame_header(frame_prefix, summary->sequence,
                                             &summary->width, &summary->height);
                if (frame_status != TransferStatus::Ok) {
                    return frame_status;
                }
            }
        }
        if ((require_sequence && summary->sequence_count != 1U)
            || (require_frame_header && summary->frame_header_count != 1U)) {
            return TransferStatus::Malformed;
        }
        return TransferStatus::Ok;
    }

    inline bool equal_bytes(std::span<const std::byte> left,
                            std::span<const std::byte> right) noexcept
    {
        if (left.size() != right.size()) {
            return false;
        }
        for (size_t i = 0U; i < left.size(); ++i) {
            if (left[i] != right[i]) {
                return false;
            }
        }
        return true;
    }

    inline bool
    av1_config_matches_sequence(const Av1ConfigFacts& config,
                                const Av1SequenceFacts& sequence) noexcept
    {
        return config.profile == sequence.profile
               && config.level == sequence.level && config.tier == sequence.tier
               && config.high_bitdepth == (sequence.bit_depth > 8U)
               && config.twelve_bit == (sequence.bit_depth == 12U)
               && config.monochrome == sequence.monochrome
               && config.subsampling_x == sequence.subsampling_x
               && config.subsampling_y == sequence.subsampling_y
               && config.chroma_position == sequence.chroma_position;
    }

    inline TransferStatus
    parse_av1_config_obus(std::span<const std::byte> av1c_obus,
                          Av1ObuSummary* summary) noexcept
    {
        const TransferStatus status = scan_av1_obus(av1c_obus, false, false,
                                                    summary);
        if (status != TransferStatus::Ok) {
            return status;
        }
        if (summary->sequence_count > 1U) {
            return TransferStatus::Malformed;
        }
        if (summary->sequence_count == 1U
            && summary->sequence_obu.data() != av1c_obus.data()) {
            return TransferStatus::Malformed;
        }
        return TransferStatus::Ok;
    }

    inline TransferStatus
    parse_av1_item_obus(std::span<const std::byte> coded_item,
                        Av1ObuSummary* summary) noexcept
    {
        return scan_av1_obus(coded_item, true, true, summary);
    }

    inline TransferStatus
    parse_av1_configured_item(std::span<const std::byte> av1c,
                              std::span<const std::byte> coded_item,
                              BmffCodedRasterFacts* facts) noexcept
    {
        Av1ConfigFacts config;
        std::span<const std::byte> config_obus;
        TransferStatus status = parse_av1_config_record(av1c, &config,
                                                        &config_obus);
        if (status != TransferStatus::Ok) {
            return status;
        }
        Av1ObuSummary config_summary;
        status = parse_av1_config_obus(config_obus, &config_summary);
        if (status != TransferStatus::Ok) {
            return status;
        }
        Av1ObuSummary item_summary;
        status = parse_av1_item_obus(coded_item, &item_summary);
        if (status != TransferStatus::Ok) {
            return status;
        }
        if (config_summary.sequence_count == 1U
            && !equal_bytes(config_summary.sequence_obu,
                            item_summary.sequence_obu)) {
            return TransferStatus::Malformed;
        }
        if (!av1_config_matches_sequence(config, item_summary.sequence)) {
            return TransferStatus::Malformed;
        }
        facts->width            = item_summary.width;
        facts->height           = item_summary.height;
        facts->color_components = item_summary.sequence.color_components;
        facts->bit_depth        = item_summary.sequence.bit_depth;
        return TransferStatus::Ok;
    }

}  // namespace bmff_raster_codec_internal

inline TransferStatus
parse_hevc_still_raster(std::span<const std::byte> hvcc,
                        BmffCodedRasterFacts* facts) noexcept
{
    if (!facts) {
        return TransferStatus::InvalidArgument;
    }
    BmffCodedRasterFacts parsed;
    const TransferStatus status
        = bmff_raster_codec_internal::parse_hvcc(hvcc, &parsed);
    if (status == TransferStatus::Ok) {
        *facts = parsed;
    }
    return status;
}

inline TransferStatus
parse_av1_still_raster(std::span<const std::byte> av1c,
                       std::span<const std::byte> coded_item,
                       BmffCodedRasterFacts* facts) noexcept
{
    if (!facts) {
        return TransferStatus::InvalidArgument;
    }
    if (coded_item.empty()) {
        return TransferStatus::Malformed;
    }
    BmffCodedRasterFacts parsed;
    const TransferStatus status
        = bmff_raster_codec_internal::parse_av1_configured_item(av1c,
                                                                coded_item,
                                                                &parsed);
    if (status == TransferStatus::Ok) {
        *facts = parsed;
    }
    return status;
}

}  // namespace openmeta::detail
