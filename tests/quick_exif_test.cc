// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/image_quick_info_internal.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

namespace openmeta::quick_internal {
namespace {

    struct TestResult final {
        QuickInfoStatus status = QuickInfoStatus::Ok;
        bool ok                = false;
        ImageQuickInfo info;
    };

    static void append_u16(std::vector<std::byte>* bytes, uint16_t value,
                           bool little_endian)
    {
        if (little_endian) {
            bytes->push_back(std::byte { static_cast<uint8_t>(value & 0xFFU) });
            bytes->push_back(
                std::byte { static_cast<uint8_t>((value >> 8U) & 0xFFU) });
        } else {
            bytes->push_back(
                std::byte { static_cast<uint8_t>((value >> 8U) & 0xFFU) });
            bytes->push_back(std::byte { static_cast<uint8_t>(value & 0xFFU) });
        }
    }


    static void append_u32(std::vector<std::byte>* bytes, uint32_t value,
                           bool little_endian)
    {
        for (uint32_t index = 0U; index < 4U; ++index) {
            const uint32_t source_index = little_endian ? index : 3U - index;
            bytes->push_back(std::byte {
                static_cast<uint8_t>((value >> (source_index * 8U)) & 0xFFU) });
        }
    }


    static void append_u64(std::vector<std::byte>* bytes, uint64_t value,
                           bool little_endian)
    {
        for (uint32_t index = 0U; index < 8U; ++index) {
            const uint32_t source_index = little_endian ? index : 7U - index;
            bytes->push_back(std::byte {
                static_cast<uint8_t>((value >> (source_index * 8U)) & 0xFFU) });
        }
    }


    static uint32_t inline_short(uint16_t value, bool little_endian)
    {
        return little_endian ? static_cast<uint32_t>(value)
                             : static_cast<uint32_t>(value) << 16U;
    }


    static void append_classic_entry(std::vector<std::byte>* bytes,
                                     bool little_endian, uint16_t tag,
                                     uint16_t type, uint32_t count,
                                     uint32_t value_or_offset)
    {
        append_u16(bytes, tag, little_endian);
        append_u16(bytes, type, little_endian);
        append_u32(bytes, count, little_endian);
        append_u32(bytes, value_or_offset, little_endian);
    }


    static void append_bigtiff_entry(std::vector<std::byte>* bytes,
                                     bool little_endian, uint16_t tag,
                                     uint16_t type, uint64_t count,
                                     uint64_t value_or_offset)
    {
        append_u16(bytes, tag, little_endian);
        append_u16(bytes, type, little_endian);
        append_u64(bytes, count, little_endian);
        append_u64(bytes, value_or_offset, little_endian);
    }


    static void append_classic_header(std::vector<std::byte>* bytes,
                                      bool little_endian, uint16_t version,
                                      uint32_t first_ifd)
    {
        bytes->push_back(little_endian ? std::byte { 'I' } : std::byte { 'M' });
        bytes->push_back(little_endian ? std::byte { 'I' } : std::byte { 'M' });
        append_u16(bytes, version, little_endian);
        append_u32(bytes, first_ifd, little_endian);
    }


    static TestResult read_info(const std::vector<std::byte>& bytes,
                                QuickInfoFields fields, QuickIfd root)
    {
        RandomAccessReadState input;
        Reader reader { make_random_access_source_range(
                            make_memory_random_access_source(
                                std::span<const std::byte>(bytes))),
                        {},
                        &input,
                        {},
                        {} };
        TestResult result;
        result.ok     = read_quick_exif(reader, fields, root, result.info);
        result.status = reader.status;
        return result;
    }


    static std::vector<std::byte> make_bigtiff_dimensions_and_ifd8_scalar()
    {
        std::vector<std::byte> bytes;
        bytes.push_back(std::byte { 'M' });
        bytes.push_back(std::byte { 'M' });
        append_u16(&bytes, 43U, false);
        append_u16(&bytes, 8U, false);
        append_u16(&bytes, 0U, false);
        append_u64(&bytes, 16U, false);

        append_u64(&bytes, 1U, false);
        append_bigtiff_entry(&bytes, false, 0x8769U, 18U, 1U, 52U);
        append_u64(&bytes, 0U, false);

        append_u64(&bytes, 3U, false);
        append_bigtiff_entry(&bytes, false, 0xA002U, 16U, 1U, 6000U);
        append_bigtiff_entry(&bytes, false, 0xA003U, 16U, 1U, 4000U);
        append_bigtiff_entry(&bytes, false, 0xA405U, 18U, 1U, 35U);
        append_u64(&bytes, 0U, false);
        return bytes;
    }


    static std::vector<std::byte>
    make_big_endian_exif_tag_fixture(uint16_t standard_iso)
    {
        std::vector<std::byte> bytes;
        append_classic_header(&bytes, false, 42U, 8U);
        append_u16(&bytes, 1U, false);
        append_classic_entry(&bytes, false, 0x8769U, 4U, 1U, 26U);
        append_u32(&bytes, 0U, false);

        append_u16(&bytes, 5U, false);
        append_classic_entry(&bytes, false, 0xA20EU, 5U, 1U, 0xFFFFFF00U);
        append_classic_entry(&bytes, false, 0x920AU, 5U, 1U, 92U);
        append_classic_entry(&bytes, false, 0x8827U, 3U, 1U,
                             inline_short(standard_iso, false));
        append_classic_entry(&bytes, false, 0x8833U, 3U, 1U,
                             inline_short(320U, false));
        append_classic_entry(&bytes, false, 0xA215U, 3U, 1U,
                             inline_short(800U, false));
        append_u32(&bytes, 0U, false);
        append_u32(&bytes, 50U, false);
        append_u32(&bytes, 1U, false);
        return bytes;
    }


    static std::vector<std::byte>
    make_gps_fixture(bool zero_latitude_denominator, uint16_t type = 5U,
                     uint32_t degrees = 12U, uint32_t denominator = 1U)
    {
        std::vector<std::byte> bytes;
        append_classic_header(&bytes, true, 42U, 8U);
        append_u16(&bytes, 4U, true);
        append_classic_entry(&bytes, true, 0x0001U, 2U, 2U, 0x53U);
        append_classic_entry(&bytes, true, 0x0002U, type, 3U, 62U);
        append_classic_entry(&bytes, true, 0x0003U, 2U, 2U, 0x57U);
        append_classic_entry(&bytes, true, 0x0004U, type, 3U, 86U);
        append_u32(&bytes, 0U, true);

        append_u32(&bytes, degrees, true);
        append_u32(&bytes, denominator, true);
        append_u32(&bytes, 30U, true);
        append_u32(&bytes, zero_latitude_denominator ? 0U : 1U, true);
        append_u32(&bytes, 0U, true);
        append_u32(&bytes, 1U, true);

        append_u32(&bytes, 123U, true);
        append_u32(&bytes, 1U, true);
        append_u32(&bytes, 30U, true);
        append_u32(&bytes, 1U, true);
        append_u32(&bytes, 0U, true);
        append_u32(&bytes, 1U, true);
        return bytes;
    }


    static std::vector<std::byte> make_signed_field_fixture(bool negative_values)
    {
        std::vector<std::byte> bytes;
        append_classic_header(&bytes, true, 42U, 8U);
        append_u16(&bytes, 4U, true);
        append_classic_entry(&bytes, true, 0x0100U, 9U, 1U, 640U);
        append_classic_entry(&bytes, true, 0x0101U, 9U, 1U,
                             negative_values ? 0xFFFFFE20U : 480U);
        append_classic_entry(&bytes, true, 0x0112U, 9U, 1U,
                             negative_values ? 0xFFFFFFFAU : 6U);
        append_classic_entry(&bytes, true, 0x8769U, 4U, 1U, 62U);
        append_u32(&bytes, 0U, true);

        append_u16(&bytes, 2U, true);
        append_classic_entry(&bytes, true, 0x829AU, 10U, 1U, 92U);
        append_classic_entry(&bytes, true, 0x829DU, 10U, 1U, 100U);
        append_u32(&bytes, 0U, true);
        append_u32(&bytes, negative_values ? 0xFFFFFFFFU : 1U, true);
        append_u32(&bytes, 125U, true);
        append_u32(&bytes, 28U, true);
        append_u32(&bytes, negative_values ? 0xFFFFFFF6U : 10U, true);
        return bytes;
    }


    TEST(QuickExif, IgnoresUnrelatedTagsAndUsesIsoFallback)
    {
        const std::vector<std::byte> bytes = make_big_endian_exif_tag_fixture(
            UINT16_MAX);
        const TestResult result = read_info(bytes,
                                            QuickInfoFields::FocalLength
                                                | QuickInfoFields::Iso,
                                            QuickIfd::Ifd0);

        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Ok);
        EXPECT_EQ(result.info.focal_length.numerator, 50U);
        EXPECT_EQ(result.info.focal_length.denominator, 1U);
        EXPECT_EQ(result.info.iso, 320U);
        EXPECT_TRUE(has_quick_info_fields(result.info.present,
                                          QuickInfoFields::FocalLength
                                              | QuickInfoFields::Iso));

        const TestResult preferred
            = read_info(make_big_endian_exif_tag_fixture(100U),
                        QuickInfoFields::Iso, QuickIfd::Ifd0);
        ASSERT_TRUE(preferred.ok);
        EXPECT_EQ(preferred.info.iso, 100U);
    }


    TEST(QuickExif, AcceptsPositiveSignedFieldFormsAndSkipsNegativeValues)
    {
        constexpr QuickInfoFields requested = QuickInfoFields::Dimensions
                                              | QuickInfoFields::Orientation
                                              | QuickInfoFields::ExposureTime
                                              | QuickInfoFields::FNumber;
        const TestResult positive = read_info(make_signed_field_fixture(false),
                                              requested, QuickIfd::Ifd0);
        ASSERT_TRUE(positive.ok);
        EXPECT_EQ(positive.info.ifd0_dimensions.width, 640U);
        EXPECT_EQ(positive.info.ifd0_dimensions.height, 480U);
        EXPECT_EQ(positive.info.orientation, 6U);
        EXPECT_EQ(positive.info.exposure_time.numerator, 1U);
        EXPECT_EQ(positive.info.exposure_time.denominator, 125U);
        EXPECT_EQ(positive.info.f_number.numerator, 28U);
        EXPECT_EQ(positive.info.f_number.denominator, 10U);
        EXPECT_TRUE(has_quick_info_fields(positive.info.present,
                                          QuickInfoFields::Orientation
                                              | QuickInfoFields::ExposureTime
                                              | QuickInfoFields::FNumber));

        const TestResult negative = read_info(make_signed_field_fixture(true),
                                              requested, QuickIfd::Ifd0);
        ASSERT_TRUE(negative.ok);
        EXPECT_FALSE(negative.info.ifd0_dimensions.valid());
        EXPECT_EQ(negative.info.present & requested, QuickInfoFields::None);
    }


    TEST(QuickExif, ReadsBigTiffDimensionsAndRejectsIfd8PhotoScalar)
    {
        const std::vector<std::byte> bytes
            = make_bigtiff_dimensions_and_ifd8_scalar();
        const TestResult result
            = read_info(bytes,
                        QuickInfoFields::Dimensions
                            | QuickInfoFields::FocalLength35mm,
                        QuickIfd::Ifd0);

        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Ok);
        EXPECT_EQ(result.info.exif_dimensions.width, 6000U);
        EXPECT_EQ(result.info.exif_dimensions.height, 4000U);
        EXPECT_FALSE(result.info.ifd0_dimensions.valid());
        EXPECT_FALSE(has_quick_info_fields(result.info.present,
                                           QuickInfoFields::Dimensions));
        EXPECT_FALSE(has_quick_info_fields(result.info.present,
                                           QuickInfoFields::FocalLength35mm));
    }


    TEST(QuickExif, DecodesGpsSignsAndSkipsZeroDenominator)
    {
        const TestResult valid = read_info(make_gps_fixture(false),
                                           QuickInfoFields::Gps, QuickIfd::Gps);
        ASSERT_TRUE(valid.ok);
        ASSERT_TRUE(
            has_quick_info_fields(valid.info.present, QuickInfoFields::Gps));
        EXPECT_DOUBLE_EQ(valid.info.latitude, -12.5);
        EXPECT_DOUBLE_EQ(valid.info.longitude, -123.5);

        const TestResult invalid = read_info(make_gps_fixture(true),
                                             QuickInfoFields::Gps,
                                             QuickIfd::Gps);
        ASSERT_TRUE(invalid.ok);
        EXPECT_FALSE(
            has_quick_info_fields(invalid.info.present, QuickInfoFields::Gps));
        EXPECT_DOUBLE_EQ(invalid.info.latitude, 0.0);
        EXPECT_DOUBLE_EQ(invalid.info.longitude, 0.0);
    }


    TEST(QuickExif, SignedGpsMagnitudesStillUseHemisphereReferences)
    {
        const TestResult result = read_info(make_gps_fixture(false, 10U),
                                            QuickInfoFields::Gps,
                                            QuickIfd::Gps);
        ASSERT_TRUE(result.ok);
        ASSERT_EQ(result.info.present, QuickInfoFields::Gps);
        EXPECT_DOUBLE_EQ(result.info.latitude, -12.5);
        EXPECT_DOUBLE_EQ(result.info.longitude, -123.5);

        // As unsigned numbers these give plausible positions. A negative signed
        // magnitude or divisor must never supply the hemisphere.
        for (const auto& bytes :
             { make_gps_fixture(false, 10U, 0x80000000U, 0x40000000U),
               make_gps_fixture(false, 10U, 1U, UINT32_MAX),
               make_gps_fixture(true, 10U) }) {
            const TestResult bad = read_info(bytes, QuickInfoFields::Gps,
                                             QuickIfd::Gps);
            ASSERT_TRUE(bad.ok);
            EXPECT_EQ(bad.info.present, QuickInfoFields::None);
        }
    }


    TEST(QuickExif, EquivalentFocalLengthRequiresAnExactPositiveInteger)
    {
        struct Case {
            uint32_t numerator;
            uint32_t denominator;
            uint16_t expected;
        };
        constexpr Case cases[] = { { 4800U, 100U, 48U }, { 35U, 1U, 35U },
                                   { 4801U, 100U, 0U },  { 65536U, 1U, 0U },
                                   { 0U, 1U, 0U },       { 35U, 0U, 0U } };
        for (const Case& c : cases) {
            std::vector<std::byte> bytes;
            append_classic_header(&bytes, false, 42U, 8U);
            append_u16(&bytes, 1U, false);
            append_classic_entry(&bytes, false, 0xA405U, 5U, 1U, 26U);
            append_u32(&bytes, 0U, false);
            append_u32(&bytes, c.numerator, false);
            append_u32(&bytes, c.denominator, false);
            const TestResult result
                = read_info(bytes, QuickInfoFields::FocalLength35mm,
                            QuickIfd::Exif);
            ASSERT_TRUE(result.ok);
            EXPECT_EQ(result.info.focal_length_35mm, c.expected);
            EXPECT_EQ(result.info.present,
                      c.expected != 0U ? QuickInfoFields::FocalLength35mm
                                       : QuickInfoFields::None);
        }
    }


    TEST(QuickExif, RejectsDuplicateSelectedTagsAndSkipsUnsupportedCounts)
    {
        std::vector<std::byte> duplicate;
        append_classic_header(&duplicate, true, 42U, 8U);
        append_u16(&duplicate, 2U, true);
        append_classic_entry(&duplicate, true, 0x0112U, 3U, 1U,
                             inline_short(1U, true));
        append_classic_entry(&duplicate, true, 0x0112U, 3U, 1U,
                             inline_short(2U, true));
        append_u32(&duplicate, 0U, true);
        const TestResult duplicate_result
            = read_info(duplicate, QuickInfoFields::Orientation,
                        QuickIfd::Ifd0);
        EXPECT_FALSE(duplicate_result.ok);
        EXPECT_EQ(duplicate_result.status, QuickInfoStatus::Ambiguous);

        std::vector<std::byte> unsupported_count;
        append_classic_header(&unsupported_count, true, 42U, 8U);
        append_u16(&unsupported_count, 1U, true);
        append_classic_entry(&unsupported_count, true, 0x0112U, 3U, 2U,
                             0x00020001U);
        append_u32(&unsupported_count, 0U, true);
        const TestResult count_result = read_info(unsupported_count,
                                                  QuickInfoFields::Orientation,
                                                  QuickIfd::Ifd0);
        ASSERT_TRUE(count_result.ok);
        EXPECT_EQ(count_result.status, QuickInfoStatus::Ok);
        EXPECT_FALSE(has_quick_info_fields(count_result.info.present,
                                           QuickInfoFields::Orientation));
    }


    TEST(QuickExif, RejectsInvalidAndAliasedDirectoryPointers)
    {
        std::vector<std::byte> short_pointer;
        append_classic_header(&short_pointer, true, 42U, 8U);
        append_u16(&short_pointer, 1U, true);
        append_classic_entry(&short_pointer, true, 0x8769U, 3U, 1U,
                             inline_short(26U, true));
        append_u32(&short_pointer, 0U, true);
        const TestResult invalid_type = read_info(short_pointer,
                                                  QuickInfoFields::FocalLength,
                                                  QuickIfd::Ifd0);
        EXPECT_FALSE(invalid_type.ok);
        EXPECT_EQ(invalid_type.status, QuickInfoStatus::Malformed);

        std::vector<std::byte> aliases_ifd0;
        append_classic_header(&aliases_ifd0, true, 42U, 8U);
        append_u16(&aliases_ifd0, 1U, true);
        append_classic_entry(&aliases_ifd0, true, 0x8769U, 4U, 1U, 8U);
        append_u32(&aliases_ifd0, 0U, true);
        const TestResult ifd0_alias = read_info(aliases_ifd0,
                                                QuickInfoFields::FocalLength,
                                                QuickIfd::Ifd0);
        EXPECT_FALSE(ifd0_alias.ok);
        EXPECT_EQ(ifd0_alias.status, QuickInfoStatus::Malformed);

        std::vector<std::byte> aliases_each_other;
        append_classic_header(&aliases_each_other, true, 42U, 8U);
        append_u16(&aliases_each_other, 2U, true);
        append_classic_entry(&aliases_each_other, true, 0x8769U, 4U, 1U, 38U);
        append_classic_entry(&aliases_each_other, true, 0x8825U, 4U, 1U, 38U);
        append_u32(&aliases_each_other, 0U, true);
        const TestResult child_alias = read_info(aliases_each_other,
                                                 QuickInfoFields::FocalLength
                                                     | QuickInfoFields::Gps,
                                                 QuickIfd::Ifd0);
        EXPECT_FALSE(child_alias.ok);
        EXPECT_EQ(child_alias.status, QuickInfoStatus::Malformed);
    }

}  // namespace
}  // namespace openmeta::quick_internal
