// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/psd_edit_internal.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    struct ParsedResource final {
        uint16_t id = 0U;
        std::string_view name;
        std::vector<std::byte> payload;
        std::vector<std::byte> raw;
    };

    static uint8_t byte_at(std::span<const std::byte> bytes,
                           size_t offset) noexcept
    {
        return std::to_integer<uint8_t>(bytes[offset]);
    }


    static uint16_t read_u16be(std::span<const std::byte> bytes,
                               size_t offset) noexcept
    {
        return static_cast<uint16_t>(
            (static_cast<uint16_t>(byte_at(bytes, offset)) << 8U)
            | static_cast<uint16_t>(byte_at(bytes, offset + 1U)));
    }


    static uint32_t read_u32be(std::span<const std::byte> bytes,
                               size_t offset) noexcept
    {
        return (static_cast<uint32_t>(byte_at(bytes, offset)) << 24U)
               | (static_cast<uint32_t>(byte_at(bytes, offset + 1U)) << 16U)
               | (static_cast<uint32_t>(byte_at(bytes, offset + 2U)) << 8U)
               | static_cast<uint32_t>(byte_at(bytes, offset + 3U));
    }


    static void append_u16be(std::vector<std::byte>* bytes, uint16_t value)
    {
        bytes->push_back(static_cast<std::byte>(value >> 8U));
        bytes->push_back(static_cast<std::byte>(value & 0xFFU));
    }


    static void append_u32be(std::vector<std::byte>* bytes, uint32_t value)
    {
        bytes->push_back(static_cast<std::byte>(value >> 24U));
        bytes->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
        bytes->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
        bytes->push_back(static_cast<std::byte>(value & 0xFFU));
    }


    static void append_text(std::vector<std::byte>* bytes,
                            std::string_view text)
    {
        for (const char value : text) {
            bytes->push_back(
                static_cast<std::byte>(static_cast<uint8_t>(value)));
        }
    }


    static void append_resource(std::vector<std::byte>* resources, uint16_t id,
                                std::string_view name,
                                std::span<const std::byte> payload,
                                uint8_t name_padding = 0U,
                                uint8_t data_padding = 0U)
    {
        append_text(resources, "8BIM");
        append_u16be(resources, id);
        resources->push_back(static_cast<std::byte>(name.size()));
        append_text(resources, name);
        if (((name.size() + 1U) & 1U) != 0U) {
            resources->push_back(static_cast<std::byte>(name_padding));
        }
        append_u32be(resources, static_cast<uint32_t>(payload.size()));
        resources->insert(resources->end(), payload.begin(), payload.end());
        if ((payload.size() & 1U) != 0U) {
            resources->push_back(static_cast<std::byte>(data_padding));
        }
    }


    static std::vector<std::byte>
    make_psd(std::span<const std::byte> resources, uint16_t channels = 4U,
             uint32_t width = 3U, uint32_t height = 2U, uint16_t depth = 16U,
             uint16_t mode = 3U, uint16_t compression = 0U,
             std::span<const std::byte> color_mode_data = {})
    {
        std::vector<std::byte> bytes;
        append_text(&bytes, "8BPS");
        append_u16be(&bytes, 1U);
        for (uint32_t index = 0U; index < 6U; ++index) {
            bytes.push_back(std::byte { 0U });
        }
        append_u16be(&bytes, channels);
        append_u32be(&bytes, height);
        append_u32be(&bytes, width);
        append_u16be(&bytes, depth);
        append_u16be(&bytes, mode);
        append_u32be(&bytes, static_cast<uint32_t>(color_mode_data.size()));
        bytes.insert(bytes.end(), color_mode_data.begin(),
                     color_mode_data.end());
        append_u32be(&bytes, static_cast<uint32_t>(resources.size()));
        bytes.insert(bytes.end(), resources.begin(), resources.end());
        append_u32be(&bytes, 2U);
        bytes.push_back(std::byte { 0xA1U });
        bytes.push_back(std::byte { 0xB2U });
        append_u16be(&bytes, compression);
        if (compression == 0U) {
            const uint64_t row_bytes
                = (static_cast<uint64_t>(width) * depth + 7U) / 8U;
            const uint64_t raw_size = row_bytes * height
                                      * static_cast<uint64_t>(channels);
            for (uint64_t index = 0U; index < raw_size; ++index) {
                bytes.push_back(static_cast<std::byte>(index & 0xFFU));
            }
        } else if (compression == 1U) {
            const uint64_t row_count = static_cast<uint64_t>(channels) * height;
            const uint64_t row_bytes
                = (static_cast<uint64_t>(width) * depth + 7U) / 8U;
            for (uint64_t row = 0U; row < row_count; ++row) {
                const uint64_t encoded_size = row_bytes
                                              + (row_bytes + 127U) / 128U;
                append_u16be(&bytes, static_cast<uint16_t>(encoded_size));
            }
            for (uint64_t row = 0U; row < row_count; ++row) {
                uint64_t remaining = row_bytes;
                uint64_t value     = row * row_bytes;
                while (remaining > 0U) {
                    const uint64_t chunk = remaining < 128U ? remaining : 128U;
                    bytes.push_back(static_cast<std::byte>(chunk - 1U));
                    for (uint64_t index = 0U; index < chunk; ++index) {
                        bytes.push_back(static_cast<std::byte>(value & 0xFFU));
                        ++value;
                    }
                    remaining -= chunk;
                }
            }
        } else {
            bytes.push_back(std::byte { 0xC3U });
        }
        return bytes;
    }


    static std::vector<ParsedResource>
    parse_resources(std::span<const std::byte> psd)
    {
        std::vector<ParsedResource> resources;
        const size_t resource_length_offset
            = 30U + static_cast<size_t>(read_u32be(psd, 26U));
        const uint32_t resource_size = read_u32be(psd, resource_length_offset);
        const size_t resource_start  = resource_length_offset + 4U;
        const size_t resource_end    = resource_start + resource_size;
        size_t offset                = resource_start;
        while (offset + 12U <= resource_end
               && byte_at(psd, offset) == static_cast<uint8_t>('8')
               && byte_at(psd, offset + 1U) == static_cast<uint8_t>('B')
               && byte_at(psd, offset + 2U) == static_cast<uint8_t>('I')
               && byte_at(psd, offset + 3U) == static_cast<uint8_t>('M')) {
            ParsedResource resource;
            resource.id               = read_u16be(psd, offset + 4U);
            const uint8_t name_length = byte_at(psd, offset + 6U);
            const size_t name_size = (1U + name_length + 1U) & ~size_t { 1U };
            resource.name = std::string_view(reinterpret_cast<const char*>(
                                                 psd.data() + offset + 7U),
                                             name_length);
            const size_t data_size_offset = offset + 6U + name_size;
            const uint32_t data_size      = read_u32be(psd, data_size_offset);
            const size_t data_offset      = data_size_offset + 4U;
            const size_t record_end       = data_offset
                                      + ((static_cast<size_t>(data_size) + 1U)
                                         & ~size_t { 1U });
            const std::span<const std::byte> payload = psd.subspan(data_offset,
                                                                   data_size);
            resource.payload.assign(payload.begin(), payload.end());
            const std::span<const std::byte> raw
                = psd.subspan(offset, record_end - offset);
            resource.raw.assign(raw.begin(), raw.end());
            resources.push_back(resource);
            offset = record_end;
        }
        return resources;
    }


    static void
    expect_non_resource_sections_preserved(std::span<const std::byte> before,
                                           std::span<const std::byte> after)
    {
        const uint32_t before_color_size = read_u32be(before, 26U);
        ASSERT_EQ(before_color_size, read_u32be(after, 26U));
        const size_t resource_length_offset
            = 30U + static_cast<size_t>(before_color_size);
        ASSERT_LE(resource_length_offset + 4U, before.size());
        ASSERT_LE(resource_length_offset + 4U, after.size());
        const size_t before_resource_end
            = resource_length_offset + 4U
              + static_cast<size_t>(read_u32be(before, resource_length_offset));
        const size_t after_resource_end
            = resource_length_offset + 4U
              + static_cast<size_t>(read_u32be(after, resource_length_offset));
        ASSERT_LE(before_resource_end, before.size());
        ASSERT_LE(after_resource_end, after.size());
        EXPECT_TRUE(std::ranges::equal(before.first(resource_length_offset),
                                       after.first(resource_length_offset)));
        EXPECT_TRUE(std::ranges::equal(before.subspan(before_resource_end),
                                       after.subspan(after_resource_end)));
    }


    static TransferTargetImageSpec
    one_channel_spec(uint32_t width, uint32_t height, uint16_t depth) noexcept
    {
        TransferTargetImageSpec spec;
        spec.has_dimensions        = true;
        spec.width                 = width;
        spec.height                = height;
        spec.has_samples_per_pixel = true;
        spec.samples_per_pixel     = 1U;
        spec.bits_per_sample_count = 1U;
        spec.bits_per_sample[0U]   = depth;
        spec.sample_format_count   = 1U;
        spec.sample_format[0U]     = 1U;
        return spec;
    }


    static size_t count_resource(const std::vector<ParsedResource>& resources,
                                 uint16_t id)
    {
        size_t count = 0U;
        for (const ParsedResource& resource : resources) {
            if (resource.id == id) {
                ++count;
            }
        }
        return count;
    }


    static const ParsedResource*
    find_resource(const std::vector<ParsedResource>& resources, uint16_t id)
    {
        for (const ParsedResource& resource : resources) {
            if (resource.id == id) {
                return &resource;
            }
        }
        return nullptr;
    }


    static std::vector<std::byte> make_rgb_icc()
    {
        std::vector<std::byte> profile(128U, std::byte { 0U });
        profile[3U]  = std::byte { 128U };
        profile[16U] = std::byte { 'R' };
        profile[17U] = std::byte { 'G' };
        profile[18U] = std::byte { 'B' };
        profile[19U] = std::byte { ' ' };
        profile[36U] = std::byte { 'a' };
        profile[37U] = std::byte { 'c' };
        profile[38U] = std::byte { 's' };
        profile[39U] = std::byte { 'p' };
        return profile;
    }


    static std::vector<std::byte> make_resource_fixture()
    {
        const std::array<std::byte, 3U> other_data { std::byte { 0x31U },
                                                     std::byte { 0x32U },
                                                     std::byte { 0x33U } };
        const std::array<std::byte, 3U> exif_old { std::byte { 0x01U },
                                                   std::byte { 0x02U },
                                                   std::byte { 0x03U } };
        const std::array<std::byte, 1U> exif_duplicate { std::byte { 0x04U } };
        const std::array<std::byte, 2U> xmp_old { std::byte { '<' },
                                                  std::byte { 'x' } };
        const std::array<std::byte, 1U> iptc_old { std::byte { 0x05U } };
        const std::array<std::byte, 16U> digest {};
        const std::array<std::byte, 4U> old_icc { std::byte { 0x11U },
                                                  std::byte { 0x22U },
                                                  std::byte { 0x33U },
                                                  std::byte { 0x44U } };
        const std::array<std::byte, 1U> untagged { std::byte { 1U } };
        std::vector<std::byte> resources;
        append_resource(&resources, 0x1234U, "keep", other_data, 0x7FU, 0x6EU);
        append_resource(&resources, 0x0422U, "e1", exif_old, 0x00U, 0x51U);
        append_resource(&resources, 0x0422U, "e2", exif_duplicate);
        append_resource(&resources, 0x0423U, "alt", exif_duplicate);
        append_resource(&resources, 0x0424U, "x1", xmp_old);
        append_resource(&resources, 0x0424U, "x2", xmp_old);
        append_resource(&resources, 0x0404U, "i", iptc_old);
        append_resource(&resources, 0x0425U, "digest", digest);
        append_resource(&resources, 0x040FU, "icc", old_icc);
        append_resource(&resources, 0x0411U, "untagged", untagged);
        resources.push_back(std::byte { 0U });
        resources.push_back(std::byte { 0U });
        return resources;
    }


    TEST(PsdEdit, CanonicalizesDuplicatesAndPreservesUnrelatedBytes)
    {
        const std::vector<std::byte> resource_bytes = make_resource_fixture();
        const std::vector<std::byte> input          = make_psd(resource_bytes);
        const std::vector<ParsedResource> before    = parse_resources(input);
        ASSERT_FALSE(before.empty());
        ASSERT_EQ(before.front().id, 0x1234U);

        const std::array<std::byte, 4U> exif { std::byte { 'I' },
                                               std::byte { 'I' },
                                               std::byte { 42U },
                                               std::byte { 0U } };
        const std::array<std::byte, 4U> xmp { std::byte { '<' },
                                              std::byte { 'x' },
                                              std::byte { '/' },
                                              std::byte { '>' } };
        const std::array<std::byte, 3U> iptc { std::byte { 0x1CU },
                                               std::byte { 0x02U },
                                               std::byte { 0x05U } };
        const std::vector<std::byte> icc = make_rgb_icc();

        psd_edit_internal::Edits edits;
        edits.exif.payload = exif;
        edits.xmp.payload  = xmp;
        edits.iptc.payload = iptc;
        edits.icc.payload  = icc;
        std::vector<std::byte> output;
        std::string message;
        ASSERT_EQ(psd_edit_internal::rewrite(input, edits, &output, &message),
                  TransferStatus::Ok)
            << message;
        uint64_t planned_size = 0U;
        ASSERT_EQ(psd_edit_internal::rewrite(input, edits, nullptr, &message,
                                             &planned_size),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(planned_size, output.size());

        const std::vector<ParsedResource> after = parse_resources(output);
        EXPECT_EQ(count_resource(after, 0x1234U), 1U);
        EXPECT_EQ(count_resource(after, 0x0422U), 1U);
        EXPECT_EQ(count_resource(after, 0x0423U), 0U);
        EXPECT_EQ(count_resource(after, 0x0424U), 1U);
        EXPECT_EQ(count_resource(after, 0x0404U), 1U);
        EXPECT_EQ(count_resource(after, 0x0425U), 0U);
        EXPECT_EQ(count_resource(after, 0x040FU), 1U);
        EXPECT_EQ(count_resource(after, 0x0411U), 0U);
        ASSERT_GE(after.size(), 2U);
        EXPECT_EQ(after[0U].raw, before[0U].raw);
        ASSERT_NE(find_resource(after, 0x0422U), nullptr);
        EXPECT_EQ(find_resource(after, 0x0422U)->name, "e1");
        EXPECT_EQ(find_resource(after, 0x0422U)->payload,
                  std::vector<std::byte>(exif.begin(), exif.end()));
        ASSERT_NE(find_resource(after, 0x0424U), nullptr);
        EXPECT_EQ(find_resource(after, 0x0424U)->payload,
                  std::vector<std::byte>(xmp.begin(), xmp.end()));
        ASSERT_NE(find_resource(after, 0x0404U), nullptr);
        EXPECT_EQ(find_resource(after, 0x0404U)->payload,
                  std::vector<std::byte>(iptc.begin(), iptc.end()));
        ASSERT_NE(find_resource(after, 0x040FU), nullptr);
        EXPECT_EQ(find_resource(after, 0x040FU)->payload, icc);

        const size_t input_tail_offset  = 34U + read_u32be(input, 30U);
        const size_t output_tail_offset = 34U + read_u32be(output, 30U);
        const std::span<const std::byte> input_tail
            = std::span<const std::byte>(input).subspan(input_tail_offset);
        const std::span<const std::byte> output_tail
            = std::span<const std::byte>(output).subspan(output_tail_offset);
        EXPECT_EQ(std::vector<std::byte>(input_tail.begin(), input_tail.end()),
                  std::vector<std::byte>(output_tail.begin(),
                                         output_tail.end()));
    }


    TEST(PsdEdit, ValidatesRasterFactsAndRejectsTiffOnlyClaims)
    {
        const std::vector<std::byte> input = make_psd(make_resource_fixture());
        TransferTargetImageSpec spec;
        spec.has_dimensions        = true;
        spec.width                 = 3U;
        spec.height                = 2U;
        spec.has_samples_per_pixel = true;
        spec.samples_per_pixel     = 4U;
        spec.bits_per_sample_count = 1U;
        spec.bits_per_sample[0U]   = 16U;
        spec.sample_format_count   = 1U;
        spec.sample_format[0U]     = 1U;
        std::string message;
        EXPECT_EQ(psd_edit_internal::validate(input, spec, &message),
                  TransferStatus::Ok)
            << message;

        spec.width = 4U;
        EXPECT_EQ(psd_edit_internal::validate(input, spec, &message),
                  TransferStatus::InvalidArgument);
        spec.width           = 3U;
        spec.has_compression = true;
        spec.compression     = 1U;
        EXPECT_EQ(psd_edit_internal::validate(input, spec, &message),
                  TransferStatus::Unsupported);

        const std::vector<std::byte> cmyk = make_psd({}, 4U, 3U, 2U, 8U, 4U);
        spec                              = TransferTargetImageSpec {};
        EXPECT_EQ(psd_edit_internal::validate(cmyk, spec, &message),
                  TransferStatus::Unsupported);

        const std::vector<std::byte> gray32 = make_psd({}, 1U, 3U, 2U, 32U, 1U);
        spec.has_samples_per_pixel          = true;
        spec.samples_per_pixel              = 1U;
        spec.bits_per_sample_count          = 1U;
        spec.bits_per_sample[0U]            = 32U;
        spec.sample_format_count            = 1U;
        spec.sample_format[0U]              = 3U;
        EXPECT_EQ(psd_edit_internal::validate(gray32, spec, &message),
                  TransferStatus::Ok)
            << message;
    }


    TEST(PsdEdit, EditsBitmapAndIndexedRastersWithoutChangingImageBytes)
    {
        const std::vector<std::byte> indexed_palette(768U, std::byte { 0x5AU });
        const std::vector<std::byte> bitmap  = make_psd({}, 1U, 9U, 2U, 1U, 0U);
        const std::vector<std::byte> indexed = make_psd({}, 1U, 9U, 2U, 8U, 2U,
                                                        0U, indexed_palette);
        TransferTargetImageSpec spec         = one_channel_spec(9U, 2U, 1U);
        std::string message;
        ASSERT_EQ(psd_edit_internal::validate(bitmap, spec, &message),
                  TransferStatus::Ok)
            << message;

        const std::array<std::byte, 3U> exif { std::byte { 'I' },
                                               std::byte { 'I' },
                                               std::byte { 42U } };
        psd_edit_internal::Edits edits;
        edits.exif.payload = exif;
        std::vector<std::byte> output;
        ASSERT_EQ(psd_edit_internal::rewrite(bitmap, edits, &output, &message),
                  TransferStatus::Ok)
            << message;
        expect_non_resource_sections_preserved(bitmap, output);

        spec.bits_per_sample[0U] = 8U;
        EXPECT_EQ(psd_edit_internal::validate(bitmap, spec, &message),
                  TransferStatus::InvalidArgument);
        spec.bits_per_sample[0U] = 1U;
        spec.has_orientation     = true;
        EXPECT_EQ(psd_edit_internal::validate(bitmap, spec, &message),
                  TransferStatus::Unsupported);

        spec = one_channel_spec(9U, 2U, 8U);
        ASSERT_EQ(psd_edit_internal::validate(indexed, spec, &message),
                  TransferStatus::Ok)
            << message;
        spec.bits_per_sample[0U] = 1U;
        EXPECT_EQ(psd_edit_internal::validate(indexed, spec, &message),
                  TransferStatus::InvalidArgument);
        spec                                = one_channel_spec(9U, 2U, 8U);
        spec.has_photometric_interpretation = true;
        EXPECT_EQ(psd_edit_internal::validate(indexed, spec, &message),
                  TransferStatus::Unsupported);
        edits             = psd_edit_internal::Edits {};
        edits.xmp.payload = exif;
        ASSERT_EQ(psd_edit_internal::rewrite(indexed, edits, &output, &message),
                  TransferStatus::Ok)
            << message;
        expect_non_resource_sections_preserved(indexed, output);
        const std::vector<ParsedResource> resources = parse_resources(output);
        EXPECT_EQ(count_resource(resources, 0x0424U), 1U);

        const std::vector<std::byte> indexed_rle
            = make_psd({}, 1U, 9U, 2U, 8U, 2U, 1U, indexed_palette);
        ASSERT_EQ(psd_edit_internal::validate(indexed_rle,
                                              TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Ok)
            << message;
        ASSERT_EQ(psd_edit_internal::rewrite(indexed_rle, edits, &output,
                                             &message),
                  TransferStatus::Ok)
            << message;
        expect_non_resource_sections_preserved(indexed_rle, output);

        std::vector<std::byte> truncated_bitmap(bitmap);
        truncated_bitmap.pop_back();
        EXPECT_EQ(psd_edit_internal::validate(truncated_bitmap,
                                              TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Malformed);
    }


    TEST(PsdEdit, RejectsUnsupportedBitmapIndexedLayoutsAndIccReplacements)
    {
        const std::array<std::byte, 1U> color_data { std::byte { 0x01U } };
        const std::vector<std::byte> bitmap_color_data
            = make_psd({}, 1U, 9U, 2U, 1U, 0U, 0U, color_data);
        const std::vector<std::byte> bitmap_extra_channel
            = make_psd({}, 2U, 9U, 2U, 1U, 0U);
        const std::vector<std::byte> bitmap_wrong_depth = make_psd({}, 1U, 9U,
                                                                   2U, 8U, 0U);
        const std::vector<std::byte> short_palette
            = make_psd({}, 1U, 9U, 2U, 8U, 2U, 0U,
                       std::vector<std::byte>(767U, std::byte { 0U }));
        const std::vector<std::byte> long_palette
            = make_psd({}, 1U, 9U, 2U, 8U, 2U, 0U,
                       std::vector<std::byte>(769U, std::byte { 0U }));
        const std::vector<std::byte> indexed_wrong_depth
            = make_psd({}, 1U, 9U, 2U, 16U, 2U, 0U,
                       std::vector<std::byte>(768U, std::byte { 0U }));
        const std::vector<std::byte> indexed_extra_channel
            = make_psd({}, 2U, 9U, 2U, 8U, 2U, 0U,
                       std::vector<std::byte>(768U, std::byte { 0U }));
        std::string message;
        const std::vector<std::byte>* invalid_layouts[] = {
            &bitmap_color_data,    &bitmap_extra_channel, &bitmap_wrong_depth,
            &short_palette,        &long_palette,         &indexed_wrong_depth,
            &indexed_extra_channel
        };
        for (const std::vector<std::byte>* input : invalid_layouts) {
            EXPECT_EQ(psd_edit_internal::validate(*input,
                                                  TransferTargetImageSpec {},
                                                  &message),
                      TransferStatus::Unsupported)
                << message;
        }

        const std::vector<std::byte> bitmap = make_psd({}, 1U, 9U, 2U, 1U, 0U);
        const std::vector<std::byte> indexed
            = make_psd({}, 1U, 9U, 2U, 8U, 2U, 0U,
                       std::vector<std::byte>(768U, std::byte { 0U }));
        const std::vector<std::byte> icc = make_rgb_icc();
        for (const std::vector<std::byte>* input : { &bitmap, &indexed }) {
            psd_edit_internal::Edits edits;
            edits.icc.payload = icc;
            std::vector<std::byte> output { std::byte { 0xEEU } };
            const std::vector<std::byte> original_output = output;
            EXPECT_EQ(psd_edit_internal::rewrite(*input, edits, &output,
                                                 &message),
                      TransferStatus::Unsupported);
            EXPECT_EQ(output, original_output);
        }
    }


    TEST(PsdEdit, RejectsTruncatedSectionsAndPsb)
    {
        const std::vector<std::byte> input = make_psd(make_resource_fixture());
        std::string message;
        std::vector<std::byte> truncated_layer(input);
        const size_t resource_end = 34U + read_u32be(input, 30U);
        truncated_layer.resize(resource_end + 3U);
        EXPECT_EQ(psd_edit_internal::validate(truncated_layer,
                                              TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Malformed);

        std::vector<std::byte> truncated_composite(input);
        truncated_composite.pop_back();
        EXPECT_EQ(psd_edit_internal::validate(truncated_composite,
                                              TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Malformed);

        std::vector<std::byte> psb(input);
        psb[4U] = std::byte { 0U };
        psb[5U] = std::byte { 2U };
        EXPECT_EQ(psd_edit_internal::validate(psb, TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Unsupported);
    }


    TEST(PsdEdit, RejectsRleCompositeWithoutAllDeclaredRows)
    {
        std::vector<std::byte> input = make_psd(make_resource_fixture(), 4U, 3U,
                                                2U, 16U, 3U, 1U);
        std::string message;
        EXPECT_EQ(psd_edit_internal::validate(input, TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Ok)
            << message;
        input.pop_back();
        EXPECT_EQ(psd_edit_internal::validate(input, TransferTargetImageSpec {},
                                              &message),
                  TransferStatus::Malformed);
    }


    TEST(PsdEdit, InvalidIccReplacementLeavesOutputUntouched)
    {
        const std::vector<std::byte> input = make_psd(make_resource_fixture());
        const std::array<std::byte, 4U> replacement { std::byte { 'n' },
                                                      std::byte { 'o' },
                                                      std::byte { 'p' },
                                                      std::byte { 'e' } };
        psd_edit_internal::Edits edits;
        edits.exif.payload = replacement;
        edits.icc.payload  = replacement;
        std::vector<std::byte> output { std::byte { 0xEEU } };
        const std::vector<std::byte> original_output = output;
        std::string message;
        EXPECT_EQ(psd_edit_internal::rewrite(input, edits, &output, &message),
                  TransferStatus::Malformed);
        EXPECT_EQ(output, original_output);
    }


    TEST(PsdEdit, PlanningRejectsResourceCountPastScannerLimit)
    {
        std::vector<std::byte> resources;
        const std::span<const std::byte> empty_payload;
        for (uint32_t index = 0U; index < 65536U; ++index) {
            append_resource(&resources, 0x1234U, "", empty_payload);
        }
        const std::vector<std::byte> input = make_psd(resources);
        const std::array<std::byte, 1U> xmp { std::byte { 'x' } };
        psd_edit_internal::Edits edits;
        edits.xmp.payload = xmp;
        std::vector<std::byte> output { std::byte { 0xEEU } };
        const std::vector<std::byte> original_output = output;
        std::string message;
        EXPECT_EQ(psd_edit_internal::rewrite(input, edits, &output, &message),
                  TransferStatus::LimitExceeded);
        EXPECT_EQ(output, original_output);
    }

}  // namespace
}  // namespace openmeta
