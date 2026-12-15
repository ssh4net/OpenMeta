// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/bmp_edit_internal.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace openmeta {
namespace {

    using bmp_edit_internal::IccAction;
    using bmp_edit_internal::IccEdit;

    constexpr uint32_t kProfileEmbedded = 0x4D424544U;
    constexpr uint32_t kProfileLinked   = 0x4C494E4BU;
    constexpr uint32_t kLcsSrgb         = 0x73524742U;
    constexpr uint32_t kBiRgb           = 0U;
    constexpr uint32_t kBiBitfields     = 3U;

    static void append_u16le(std::vector<std::byte>* bytes, uint16_t value)
    {
        bytes->push_back(static_cast<std::byte>(value & 0xFFU));
        bytes->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    }


    static void append_u32le(std::vector<std::byte>* bytes, uint32_t value)
    {
        bytes->push_back(static_cast<std::byte>(value & 0xFFU));
        bytes->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
        bytes->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
        bytes->push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
    }


    static uint32_t read_u32le(std::span<const std::byte> bytes, size_t offset)
    {
        return static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset]))
               | (static_cast<uint32_t>(
                      std::to_integer<uint8_t>(bytes[offset + 1U]))
                  << 8U)
               | (static_cast<uint32_t>(
                      std::to_integer<uint8_t>(bytes[offset + 2U]))
                  << 16U)
               | (static_cast<uint32_t>(
                      std::to_integer<uint8_t>(bytes[offset + 3U]))
                  << 24U);
    }


    static void write_u32le(std::vector<std::byte>* bytes, size_t offset,
                            uint32_t value)
    {
        (*bytes)[offset]      = static_cast<std::byte>(value & 0xFFU);
        (*bytes)[offset + 1U] = static_cast<std::byte>((value >> 8U) & 0xFFU);
        (*bytes)[offset + 2U] = static_cast<std::byte>((value >> 16U) & 0xFFU);
        (*bytes)[offset + 3U] = static_cast<std::byte>((value >> 24U) & 0xFFU);
    }


    static std::vector<std::byte> make_icc(uint32_t size = 128U)
    {
        std::vector<std::byte> profile(size, std::byte { 0U });
        profile[0U]  = static_cast<std::byte>((size >> 24U) & 0xFFU);
        profile[1U]  = static_cast<std::byte>((size >> 16U) & 0xFFU);
        profile[2U]  = static_cast<std::byte>((size >> 8U) & 0xFFU);
        profile[3U]  = static_cast<std::byte>(size & 0xFFU);
        profile[16U] = std::byte { 'R' };
        profile[17U] = std::byte { 'G' };
        profile[18U] = std::byte { 'B' };
        profile[19U] = std::byte { ' ' };
        profile[36U] = std::byte { 'a' };
        profile[37U] = std::byte { 'c' };
        profile[38U] = std::byte { 's' };
        profile[39U] = std::byte { 'p' };
        for (uint32_t index = 128U; index < size; ++index) {
            profile[index] = static_cast<std::byte>(index & 0xFFU);
        }
        return profile;
    }


    static uint64_t raster_size(uint32_t width, uint32_t height,
                                uint16_t bits_per_pixel)
    {
        const uint64_t row_bytes
            = ((static_cast<uint64_t>(width) * bits_per_pixel + 31U) / 32U)
              * 4U;
        return row_bytes * height;
    }


    static std::vector<std::byte>
    make_bmp(uint32_t width, int32_t height, uint16_t bits_per_pixel,
             uint32_t compression, uint32_t red_mask = 0U,
             uint32_t green_mask = 0U, uint32_t blue_mask = 0U,
             uint32_t alpha_mask = 0U, uint32_t palette_entries = 0U,
             std::span<const std::byte> trailing = {}, uint32_t dib_size = 124U)
    {
        std::vector<std::byte> bytes;
        bytes.push_back(std::byte { 'B' });
        bytes.push_back(std::byte { 'M' });
        append_u32le(&bytes, 0U);
        append_u16le(&bytes, 0U);
        append_u16le(&bytes, 0U);
        const uint32_t pixel_offset = 14U + dib_size + palette_entries * 4U;
        append_u32le(&bytes, pixel_offset);

        append_u32le(&bytes, dib_size);
        append_u32le(&bytes, width);
        append_u32le(&bytes, static_cast<uint32_t>(height));
        append_u16le(&bytes, 1U);
        append_u16le(&bytes, bits_per_pixel);
        append_u32le(&bytes, compression);
        append_u32le(&bytes, static_cast<uint32_t>(
                                 raster_size(width,
                                             static_cast<uint32_t>(
                                                 height < 0 ? -height : height),
                                             bits_per_pixel)));
        append_u32le(&bytes, 0U);
        append_u32le(&bytes, 0U);
        append_u32le(&bytes, palette_entries);
        append_u32le(&bytes, 0U);
        if (dib_size == 124U) {
            append_u32le(&bytes, red_mask);
            append_u32le(&bytes, green_mask);
            append_u32le(&bytes, blue_mask);
            append_u32le(&bytes, alpha_mask);
            append_u32le(&bytes, kLcsSrgb);
            for (uint32_t index = 0U; index < 9U; ++index) {
                append_u32le(&bytes, 0U);
            }
            append_u32le(&bytes, 0U);
            append_u32le(&bytes, 0U);
            append_u32le(&bytes, 0U);
            append_u32le(&bytes, 0U);
            append_u32le(&bytes, 0U);
            append_u32le(&bytes, 0U);
            append_u32le(&bytes, 0U);
        }

        for (uint32_t index = 0U; index < palette_entries * 4U; ++index) {
            bytes.push_back(static_cast<std::byte>(0x40U + index));
        }
        for (uint32_t index = 0U;
             index
             < raster_size(width,
                           static_cast<uint32_t>(height < 0 ? -height : height),
                           bits_per_pixel);
             ++index) {
            bytes.push_back(static_cast<std::byte>(0x80U + index));
        }
        bytes.insert(bytes.end(), trailing.begin(), trailing.end());
        write_u32le(&bytes, 2U, static_cast<uint32_t>(bytes.size()));
        return bytes;
    }


    static std::vector<std::byte>
    attach_profile(std::vector<std::byte> bmp,
                   std::span<const std::byte> profile)
    {
        const uint64_t profile_offset = bmp.size();
        bmp.insert(bmp.end(), profile.begin(), profile.end());
        write_u32le(&bmp, 2U, static_cast<uint32_t>(bmp.size()));
        write_u32le(&bmp, 70U, kProfileEmbedded);
        write_u32le(&bmp, 126U, static_cast<uint32_t>(profile_offset - 14U));
        write_u32le(&bmp, 130U, static_cast<uint32_t>(profile.size()));
        return bmp;
    }


    TEST(BmpEditTest, ReadsTopDown24BitRowsAndChecksCallerClaims)
    {
        const std::vector<std::byte> bmp = make_bmp(3U, -2, 24U, kBiRgb, 0U, 0U,
                                                    0U, 0U, 1U);
        TransferTargetImageSpec claims;
        claims.has_dimensions        = true;
        claims.width                 = 3U;
        claims.height                = 2U;
        claims.has_samples_per_pixel = true;
        claims.samples_per_pixel     = 3U;
        claims.bits_per_sample_count = 1U;
        claims.bits_per_sample[0U]   = 8U;
        claims.sample_format_count   = 1U;
        claims.sample_format[0U]     = 1U;
        TransferTargetImageSpec actual;
        std::string message;

        EXPECT_EQ(bmp_edit_internal::validate(bmp, claims, &message, &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_TRUE(actual.has_dimensions);
        EXPECT_EQ(actual.width, 3U);
        EXPECT_EQ(actual.height, 2U);
        EXPECT_EQ(actual.samples_per_pixel, 3U);
        EXPECT_EQ(actual.bits_per_sample_count, 3U);
        EXPECT_EQ(actual.bits_per_sample[0U], 8U);
        EXPECT_EQ(actual.bits_per_sample[1U], 8U);
        EXPECT_EQ(actual.bits_per_sample[2U], 8U);
        EXPECT_EQ(actual.sample_format_count, 3U);
        EXPECT_FALSE(actual.has_photometric_interpretation);
        EXPECT_FALSE(actual.has_planar_configuration);
        EXPECT_FALSE(actual.has_compression);

        claims.width = 4U;
        actual.width = 99U;
        EXPECT_EQ(bmp_edit_internal::validate(bmp, claims, &message, &actual),
                  TransferStatus::InvalidArgument);
        EXPECT_EQ(actual.width, 99U);
    }


    TEST(BmpEditTest, ReadsOrdinaryInfoHeaderRgbDepths)
    {
        const TransferTargetImageSpec no_claims;
        std::string message;
        TransferTargetImageSpec actual;

        const std::vector<std::byte> rgb16 = make_bmp(2U, 2, 16U, kBiRgb, 0U,
                                                      0U, 0U, 0U, 0U, {}, 40U);
        EXPECT_EQ(bmp_edit_internal::validate(rgb16, no_claims, &message,
                                              &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.width, 2U);
        EXPECT_EQ(actual.height, 2U);
        EXPECT_EQ(actual.samples_per_pixel, 3U);
        EXPECT_EQ(actual.bits_per_sample_count, 3U);
        EXPECT_EQ(actual.bits_per_sample[0U], 5U);
        EXPECT_EQ(actual.bits_per_sample[1U], 5U);
        EXPECT_EQ(actual.bits_per_sample[2U], 5U);

        const std::vector<std::byte> rgb24 = make_bmp(3U, -1, 24U, kBiRgb, 0U,
                                                      0U, 0U, 0U, 0U, {}, 40U);
        EXPECT_EQ(bmp_edit_internal::validate(rgb24, no_claims, &message,
                                              &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.width, 3U);
        EXPECT_EQ(actual.height, 1U);
        EXPECT_EQ(actual.samples_per_pixel, 3U);
        for (uint16_t index = 0U; index < 3U; ++index) {
            EXPECT_EQ(actual.bits_per_sample[index], 8U);
        }

        const std::vector<std::byte> rgb32 = make_bmp(2U, 1, 32U, kBiRgb, 0U,
                                                      0U, 0U, 0U, 0U, {}, 40U);
        EXPECT_EQ(bmp_edit_internal::validate(rgb32, no_claims, &message,
                                              &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.samples_per_pixel, 3U);
        EXPECT_EQ(actual.bits_per_sample_count, 3U);
        EXPECT_EQ(actual.bits_per_sample[0U], 8U);
    }


    TEST(BmpEditTest, ReadsIndexedInfoHeaderIndicesAndChecksPaletteBounds)
    {
        const TransferTargetImageSpec no_claims;
        std::string message;
        TransferTargetImageSpec actual;
        const uint16_t indexed_depths[] = { 1U, 4U, 8U };
        for (const uint16_t depth : indexed_depths) {
            const uint32_t palette_entries = 1U << depth;
            std::vector<std::byte> bmp = make_bmp(5U, 1, depth, kBiRgb, 0U, 0U,
                                                  0U, 0U, palette_entries, {},
                                                  40U);
            write_u32le(&bmp, 46U, 0U);
            EXPECT_EQ(bmp_edit_internal::validate(bmp, no_claims, &message,
                                                  &actual),
                      TransferStatus::Ok)
                << "depth=" << depth << ": " << message;
            EXPECT_EQ(actual.samples_per_pixel, 1U);
            EXPECT_EQ(actual.bits_per_sample_count, 1U);
            EXPECT_EQ(actual.bits_per_sample[0U], depth);
            EXPECT_EQ(actual.sample_format_count, 1U);
            EXPECT_EQ(actual.sample_format[0U], 1U);
        }

        std::vector<std::byte> truncated_palette
            = make_bmp(5U, 1, 4U, kBiRgb, 0U, 0U, 0U, 0U, 16U, {}, 40U);
        write_u32le(&truncated_palette, 46U, 0U);
        write_u32le(&truncated_palette, 10U, 58U);
        EXPECT_EQ(bmp_edit_internal::validate(truncated_palette, no_claims,
                                              &message),
                  TransferStatus::Malformed);

        std::vector<std::byte> oversized_palette
            = make_bmp(5U, 1, 4U, kBiRgb, 0U, 0U, 0U, 0U, 16U, {}, 40U);
        write_u32le(&oversized_palette, 46U, 17U);
        EXPECT_EQ(bmp_edit_internal::validate(oversized_palette, no_claims,
                                              &message),
                  TransferStatus::Malformed);
    }


    TEST(BmpEditTest, RestrictsIccMutationToV5Headers)
    {
        const std::vector<std::byte> info_bmp
            = make_bmp(1U, 1, 24U, kBiRgb, 0U, 0U, 0U, 0U, 0U, {}, 40U);
        const std::vector<std::byte> profile = make_icc();
        const IccEdit edit { IccAction::Replace, profile };
        std::vector<std::byte> output;
        std::string message;

        EXPECT_EQ(bmp_edit_internal::rewrite(info_bmp, edit, &output, &message),
                  TransferStatus::Unsupported);
    }


    TEST(BmpEditTest, DerivesRgbAndAlphaDepthsFromV5Bitfields)
    {
        const std::vector<std::byte> bmp = make_bmp(2U, 1, 32U, kBiBitfields,
                                                    0x00FF0000U, 0x0000FF00U,
                                                    0x000000FFU, 0xFF000000U);
        const TransferTargetImageSpec no_claims;
        TransferTargetImageSpec actual;
        std::string message;

        EXPECT_EQ(bmp_edit_internal::validate(bmp, no_claims, &message, &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.samples_per_pixel, 4U);
        EXPECT_EQ(actual.bits_per_sample_count, 4U);
        for (uint16_t index = 0U; index < 4U; ++index) {
            EXPECT_EQ(actual.bits_per_sample[index], 8U);
            EXPECT_EQ(actual.sample_format[index], 1U);
        }
    }


    TEST(BmpEditTest, InsertsReplacesAndRemovesEmbeddedProfile)
    {
        constexpr std::array<std::byte, 4U> trailer { std::byte { 0xA1U },
                                                      std::byte { 0xB2U },
                                                      std::byte { 0xC3U },
                                                      std::byte { 0xD4U } };
        const std::vector<std::byte> original
            = make_bmp(2U, 1, 24U, kBiRgb, 0U, 0U, 0U, 0U, 1U, trailer);
        const std::vector<std::byte> first_profile  = make_icc();
        const std::vector<std::byte> second_profile = make_icc(132U);
        std::string message;
        uint64_t planned_size = 0U;
        std::vector<std::byte> inserted;
        const IccEdit insert_edit { IccAction::Replace, first_profile };

        EXPECT_EQ(bmp_edit_internal::rewrite(original, insert_edit, nullptr,
                                             &message, &planned_size),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(planned_size, original.size() + first_profile.size());
        EXPECT_EQ(bmp_edit_internal::rewrite(original, insert_edit, &inserted,
                                             &message, &planned_size),
                  TransferStatus::Ok)
            << message;
        ASSERT_EQ(inserted.size(), planned_size);
        const uint32_t relative_profile_offset = read_u32le(inserted, 126U);
        const uint64_t profile_offset          = 14U + relative_profile_offset;
        EXPECT_EQ(profile_offset, original.size());
        EXPECT_EQ(read_u32le(inserted, 70U), kProfileEmbedded);
        EXPECT_EQ(read_u32le(inserted, 130U), first_profile.size());
        EXPECT_TRUE(std::equal(first_profile.begin(), first_profile.end(),
                               inserted.begin()
                                   + static_cast<ptrdiff_t>(profile_offset)));
        EXPECT_TRUE(std::equal(trailer.begin(), trailer.end(),
                               inserted.begin()
                                   + static_cast<ptrdiff_t>(original.size()
                                                            - trailer.size())));

        const std::vector<std::byte> replacement_source
            = attach_profile(original, first_profile);
        std::vector<std::byte> replaced;
        const IccEdit replace_edit { IccAction::Replace, second_profile };
        EXPECT_EQ(bmp_edit_internal::rewrite(replacement_source, replace_edit,
                                             &replaced, &message,
                                             &planned_size),
                  TransferStatus::Ok)
            << message;
        ASSERT_EQ(replaced.size(), replacement_source.size()
                                       - first_profile.size()
                                       + second_profile.size());
        EXPECT_EQ(read_u32le(replaced, 126U), relative_profile_offset);
        EXPECT_EQ(read_u32le(replaced, 130U), second_profile.size());
        EXPECT_TRUE(std::equal(second_profile.begin(), second_profile.end(),
                               replaced.begin()
                                   + static_cast<ptrdiff_t>(profile_offset)));
        EXPECT_TRUE(std::equal(original.begin() + 14, original.begin() + 70,
                               replaced.begin() + 14));

        std::vector<std::byte> removed;
        const IccEdit remove_edit { IccAction::Remove, {} };
        EXPECT_EQ(bmp_edit_internal::rewrite(replaced, remove_edit, &removed,
                                             &message, &planned_size),
                  TransferStatus::Ok)
            << message;
        ASSERT_EQ(removed.size(), original.size());
        EXPECT_EQ(read_u32le(removed, 70U), kLcsSrgb);
        EXPECT_EQ(read_u32le(removed, 126U), 0U);
        EXPECT_EQ(read_u32le(removed, 130U), 0U);
        EXPECT_TRUE(std::equal(original.begin() + 14, original.end(),
                               removed.begin() + 14));
    }


    TEST(BmpEditTest, RejectsLinkedAndAmbiguousNonterminalProfiles)
    {
        const std::vector<std::byte> profile = make_icc();
        std::vector<std::byte> linked        = make_bmp(1U, 1, 24U, kBiRgb);
        write_u32le(&linked, 70U, kProfileLinked);
        write_u32le(&linked, 126U, 124U);
        write_u32le(&linked, 130U, 5U);
        write_u32le(&linked, 138U, 0x004F4F46U);
        std::string message;
        std::vector<std::byte> output;
        const IccEdit replace { IccAction::Replace, profile };
        EXPECT_EQ(bmp_edit_internal::rewrite(linked, replace, &output, &message),
                  TransferStatus::Unsupported);

        std::vector<std::byte> nonterminal
            = attach_profile(make_bmp(1U, 1, 24U, kBiRgb), profile);
        nonterminal.insert(nonterminal.end(),
                           { std::byte { 0x11U }, std::byte { 0x22U },
                             std::byte { 0x33U }, std::byte { 0x44U } });
        write_u32le(&nonterminal, 2U,
                    static_cast<uint32_t>(nonterminal.size()));
        output.assign(1U, std::byte { 0x77U });
        EXPECT_EQ(bmp_edit_internal::rewrite(nonterminal, replace, &output,
                                             &message),
                  TransferStatus::Unsupported);
        ASSERT_EQ(output.size(), 1U);
        EXPECT_EQ(output[0U], std::byte { 0x77U });
    }


    TEST(BmpEditTest, RejectsInvalidProfileExtentAndRasterBounds)
    {
        const std::vector<std::byte> profile = make_icc();
        std::vector<std::byte> bad_profile   = profile;
        bad_profile[3U]                      = std::byte { 0x7FU };
        std::string message;
        std::vector<std::byte> output;
        const IccEdit replace_bad_profile { IccAction::Replace, bad_profile };
        const std::vector<std::byte> bmp = make_bmp(1U, 1, 24U, kBiRgb);
        EXPECT_EQ(bmp_edit_internal::rewrite(bmp, replace_bad_profile, &output,
                                             &message),
                  TransferStatus::Malformed);

        std::vector<std::byte> bad_offset = bmp;
        write_u32le(&bad_offset, 10U, 1U);
        EXPECT_EQ(bmp_edit_internal::validate(bad_offset, {}, &message),
                  TransferStatus::Malformed);

        std::vector<std::byte> bad_extent = attach_profile(bmp, profile);
        write_u32le(&bad_extent, 126U,
                    static_cast<uint32_t>(bad_extent.size() - 14U));
        EXPECT_EQ(bmp_edit_internal::validate(bad_extent, {}, &message),
                  TransferStatus::Malformed);
    }

}  // namespace
}  // namespace openmeta
