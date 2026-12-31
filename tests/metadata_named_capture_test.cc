// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_named.h"

#include "../src/openmeta/metadata_named_capture_internal.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace openmeta {
namespace {

    static_assert(!std::is_copy_constructible_v<detail::NamedCapturePlan>);
    static_assert(!std::is_copy_assignable_v<detail::NamedCapturePlan>);
    static_assert(std::is_move_constructible_v<detail::NamedCapturePlan>);
    static_assert(std::is_move_assignable_v<detail::NamedCapturePlan>);

    static void append_test_u16(std::vector<std::byte>* bytes, uint16_t value)
    {
        bytes->push_back(static_cast<std::byte>(value & 0xffU));
        bytes->push_back(static_cast<std::byte>(value >> 8U));
    }

    static void append_test_u32(std::vector<std::byte>* bytes, uint32_t value)
    {
        for (unsigned i = 0U; i < 4U; ++i)
            bytes->push_back(
                static_cast<std::byte>((value >> (8U * i)) & 0xffU));
    }

    static void append_test_rational(std::vector<std::byte>* bytes,
                                     uint32_t numerator, uint32_t denominator)
    {
        append_test_u32(bytes, numerator);
        append_test_u32(bytes, denominator);
    }

    static void add_assignment(std::vector<MetadataAssignment>* fields,
                               std::vector<std::string>* values,
                               std::string_view name, std::string_view value)
    {
        values->emplace_back(value);
        fields->push_back({ name, values->back() });
    }

    TEST(MetadataNamedCapture, CompositeGroupUsesNativeBytesAndOwnsThem)
    {
        detail::NamedCapturePlan plan;
        const std::array<uint32_t, 13> selected
            = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U };
        {
            std::vector<std::string> values = {
                "2 2", "Composite Image Captured While Shooting",
                "1/2", "3/2",
                "0/0", "5/2",
                "0/0", "1/2",
                "0/0", "1",
                "2",   "1/3",
                "1/4",
            };
            const std::array<std::string_view, 13> names = {
                "ExifIFD:CompositeImageCount",
                "ExifIFD:CompositeImage",
                "ExifIFD:CompositeImageExposureTimes/TotalExposurePeriod",
                "ExifIFD:CompositeImageExposureTimes/SumOfExposureTimesOfAll",
                "ExifIFD:CompositeImageExposureTimes/SumOfExposureTimesOfUsed",
                "ExifIFD:CompositeImageExposureTimes/MaxExposureTimesOfAll",
                "ExifIFD:CompositeImageExposureTimes/MaxExposureTimesOfUsed",
                "ExifIFD:CompositeImageExposureTimes/MinExposureTimesOfAll",
                "ExifIFD:CompositeImageExposureTimes/MinExposureTimesOfUsed",
                "ExifIFD:CompositeImageExposureTimes/NumberOfSequences",
                "ExifIFD:CompositeImageExposureTimes/NumberOfImagesInSequences",
                "ExifIFD:CompositeImageExposureTimes/Values",
                "ExifIFD:CompositeImageExposureTimes/Values",
            };
            std::array<MetadataAssignment, 13> fields {};
            for (size_t i = 0U; i < fields.size(); ++i)
                fields[i] = { names[i], values[i] };

            const auto result = detail::plan_named_capture(fields, selected,
                                                           &plan);
            ASSERT_TRUE(result.ok()) << static_cast<unsigned>(result.status)
                                     << " field " << result.failed_field;
            ASSERT_EQ(plan.entries.size(), 3U);
        }

        ASSERT_EQ(plan.entries[0].field, 0U);
        ASSERT_EQ(plan.entries[0].entry.key.kind, MetaKeyKind::ExifTag);
        EXPECT_EQ(plan.entries[0].entry.key.data.exif_tag.tag, 0xa461U);
        EXPECT_EQ(plan.entries[0].entry.wire_type.family, WireFamily::Tiff);
        EXPECT_EQ(plan.entries[0].entry.wire_type.code, 3U);
        EXPECT_EQ(plan.entries[0].entry.wire_count, 2U);
        ASSERT_EQ(plan.entries[0].entry.value.kind, MetaValueKind::Array);
        ASSERT_EQ(plan.entries[0].entry.value.payload.size(), 4U);
        uint16_t counts[2] {};
        std::memcpy(counts, plan.entries[0].entry.value.payload.data(), 4U);
        EXPECT_EQ(counts[0], 2U);
        EXPECT_EQ(counts[1], 2U);

        ASSERT_EQ(plan.entries[1].field, 1U);
        EXPECT_EQ(plan.entries[1].entry.key.data.exif_tag.tag, 0xa460U);
        EXPECT_EQ(plan.entries[1].entry.wire_type.code, 3U);
        EXPECT_EQ(plan.entries[1].entry.wire_count, 1U);
        ASSERT_EQ(plan.entries[1].entry.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(plan.entries[1].entry.value.scalar.u64, 3U);

        ASSERT_EQ(plan.entries[2].field, 2U);
        EXPECT_EQ(plan.entries[2].entry.key.data.exif_tag.tag, 0xa462U);
        EXPECT_EQ(plan.entries[2].entry.wire_type.code, 7U);
        ASSERT_EQ(plan.entries[2].entry.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(plan.entries[2].entry.wire_count, 76U);
        ASSERT_EQ(plan.entries[2].entry.value.payload.size(), 76U);

        std::vector<std::byte> expected;
        append_test_rational(&expected, 1U, 2U);
        append_test_rational(&expected, 3U, 2U);
        append_test_rational(&expected, 0U, 0U);
        append_test_rational(&expected, 5U, 2U);
        append_test_rational(&expected, 0U, 0U);
        append_test_rational(&expected, 1U, 2U);
        append_test_rational(&expected, 0U, 0U);
        append_test_u16(&expected, 1U);
        append_test_u16(&expected, 2U);
        append_test_rational(&expected, 1U, 3U);
        append_test_rational(&expected, 1U, 4U);
        EXPECT_EQ(
            std::vector<std::byte>(plan.entries[2].entry.value.payload.begin(),
                                   plan.entries[2].entry.value.payload.end()),
            expected);
    }

    TEST(MetadataNamedCapture, RejectsDuplicateSingletonAtOriginalIndex)
    {
        const std::array<MetadataAssignment, 2> fields = { {
            { "ExifIFD:CompositeImage", "2" },
            { "ExifIFD:CompositeImage", "1" },
        } };
        const std::array<uint32_t, 2> selected         = { 0U, 1U };
        detail::NamedCapturePlan plan;
        const auto result = detail::plan_named_capture(fields, selected, &plan);
        EXPECT_EQ(result.status, MetadataNamedStatus::Duplicate);
        EXPECT_EQ(result.failed_field, 1U);
        EXPECT_TRUE(plan.entries.empty());
    }

    TEST(MetadataNamedCapture, MixedRequestConvertsAllSixTagsAndRetainsPlan)
    {
        detail::NamedCapturePlan plan;
        std::vector<MetadataAssignment> fields;
        std::vector<std::string> values;
        fields.reserve(40U);
        values.reserve(40U);

        add_assignment(&fields, &values,
                       "ExifIFD:DeviceSettingDescription/Columns", "2");
        add_assignment(&fields, &values, "ExifIFD:OECF/Columns", "2");
        add_assignment(&fields, &values, "ExifIFD:CompositeImageCount", "2 2");
        add_assignment(&fields, &values, "ExifIFD:CompositeImage", "3");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Columns", "2");
        add_assignment(&fields, &values,
                       "ExifIFD:CompositeImageExposureTimes/TotalExposurePeriod",
                       "1/2");
        add_assignment(&fields, &values,
                       "ExifIFD:DeviceSettingDescription/Rows", "2");
        add_assignment(&fields, &values, "ExifIFD:OECF/Rows", "2");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Rows", "2");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/SumOfExposureTimesOfAll",
            "3/2");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/SumOfExposureTimesOfUsed",
            "0/0");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/MaxExposureTimesOfAll", "5/2");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/MaxExposureTimesOfUsed",
            "0/0");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/MinExposureTimesOfAll", "1/2");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/MinExposureTimesOfUsed",
            "0/0");
        add_assignment(&fields, &values,
                       "ExifIFD:CompositeImageExposureTimes/NumberOfSequences",
                       "1");
        add_assignment(
            &fields, &values,
            "ExifIFD:CompositeImageExposureTimes/NumberOfImagesInSequences",
            "2");
        add_assignment(&fields, &values,
                       "ExifIFD:CompositeImageExposureTimes/Values", "1/3");
        add_assignment(&fields, &values,
                       "ExifIFD:CompositeImageExposureTimes/Values", "1/4");
        add_assignment(&fields, &values, "ExifIFD:OECF/Names", "Y");
        add_assignment(&fields, &values, "ExifIFD:OECF/Names", "Cr");
        add_assignment(&fields, &values, "ExifIFD:OECF/Values", "-3/2");
        add_assignment(&fields, &values, "ExifIFD:OECF/Values", "124/10");
        add_assignment(&fields, &values, "ExifIFD:OECF/Values", "-1/-2");
        add_assignment(&fields, &values, "ExifIFD:OECF/Values",
                       "-2147483648/2147483647");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Names", "N");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Names", "S");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Values", "1/10");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Values", "1/1");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Values", "2/10");
        add_assignment(&fields, &values,
                       "ExifIFD:SpatialFrequencyResponse/Values", "9/10");
        add_assignment(&fields, &values,
                       "ExifIFD:DeviceSettingDescription/Values", "A & <");
        add_assignment(&fields, &values,
                       "ExifIFD:DeviceSettingDescription/Values", "日😀");
        add_assignment(&fields, &values,
                       "ExifIFD:DeviceSettingDescription/Values", "");

        std::vector<uint32_t> selected(fields.size());
        for (uint32_t i = 0U; i < selected.size(); ++i)
            selected[i] = i;
        const auto result = detail::plan_named_capture(fields, selected, &plan);
        ASSERT_TRUE(result.ok()) << static_cast<unsigned>(result.status)
                                 << " field " << result.failed_field;
        ASSERT_EQ(plan.entries.size(), 6U);
        const std::array<uint16_t, 6> expected_tags
            = { 0xa40bU, 0x8828U, 0xa461U, 0xa460U, 0xa20cU, 0xa462U };
        const std::array<uint32_t, 6> expected_fields
            = { 0U, 1U, 2U, 3U, 4U, 5U };
        for (size_t i = 0U; i < expected_tags.size(); ++i) {
            EXPECT_EQ(plan.entries[i].entry.key.data.exif_tag.tag,
                      expected_tags[i]);
            EXPECT_EQ(plan.entries[i].field, expected_fields[i]);
            EXPECT_EQ(plan.entries[i].entry.wire_type.family, WireFamily::Tiff);
        }
        EXPECT_EQ(plan.entries[0].entry.wire_type.code, 7U);
        EXPECT_EQ(plan.entries[0].entry.wire_count, 32U);
        EXPECT_EQ(plan.entries[1].entry.wire_type.code, 7U);
        EXPECT_EQ(plan.entries[1].entry.wire_count, 41U);
        EXPECT_EQ(plan.entries[2].entry.wire_type.code, 3U);
        EXPECT_EQ(plan.entries[2].entry.wire_count, 2U);
        EXPECT_EQ(plan.entries[3].entry.wire_type.code, 3U);
        EXPECT_EQ(plan.entries[3].entry.wire_count, 1U);
        EXPECT_EQ(plan.entries[4].entry.wire_type.code, 7U);
        EXPECT_EQ(plan.entries[4].entry.wire_count, 40U);
        EXPECT_EQ(plan.entries[5].entry.wire_type.code, 7U);
        EXPECT_EQ(plan.entries[5].entry.wire_count, 76U);

        const auto& oecf = plan.entries[1].entry.value.payload;
        ASSERT_EQ(oecf.size(), 41U);
        EXPECT_EQ(std::to_integer<uint8_t>(oecf[0]), 2U);
        EXPECT_EQ(std::to_integer<uint8_t>(oecf[1]), 0U);
        EXPECT_EQ(std::to_integer<uint8_t>(oecf[2]), 2U);
        EXPECT_EQ(std::to_integer<uint8_t>(oecf[3]), 0U);
        EXPECT_EQ(std::to_integer<uint8_t>(oecf[9]), 0xfdU);
        EXPECT_EQ(std::to_integer<uint8_t>(oecf[10]), 0xffU);
        const auto& sfr = plan.entries[4].entry.value.payload;
        ASSERT_EQ(sfr.size(), 40U);
        EXPECT_EQ(std::to_integer<uint8_t>(sfr[0]), 2U);
        EXPECT_EQ(std::to_integer<uint8_t>(sfr[1]), 0U);
        EXPECT_EQ(std::to_integer<uint8_t>(sfr[2]), 2U);
        EXPECT_EQ(std::to_integer<uint8_t>(sfr[3]), 0U);

        std::vector<std::byte> expected_device;
        append_test_u16(&expected_device, 2U);
        append_test_u16(&expected_device, 2U);
        append_test_u16(&expected_device, 0xfeffU);
        for (const uint16_t code :
             { 0x0041U, 0x0020U, 0x0026U, 0x0020U, 0x003cU, 0x0000U })
            append_test_u16(&expected_device, code);
        append_test_u16(&expected_device, 0xfeffU);
        for (const uint16_t code : { 0x65e5U, 0xd83dU, 0xde00U, 0x0000U })
            append_test_u16(&expected_device, code);
        append_test_u16(&expected_device, 0xfeffU);
        append_test_u16(&expected_device, 0U);
        const auto& device = plan.entries[0].entry.value.payload;
        ASSERT_EQ(device.size(), expected_device.size());
        EXPECT_EQ(std::vector<std::byte>(device.begin(), device.end()),
                  expected_device);

        std::array<std::vector<std::byte>, 6> before {};
        for (size_t i = 0U; i < plan.entries.size(); ++i) {
            const auto& payload = plan.entries[i].entry.value.payload;
            before[i].assign(payload.begin(), payload.end());
        }
        const std::array<MetadataAssignment, 1> incomplete = { {
            { "ExifIFD:CompositeImageCount", "4 2" },
        } };
        const std::array<uint32_t, 1> incomplete_selected  = { 0U };
        const auto rejected = detail::plan_named_capture(incomplete,
                                                         incomplete_selected,
                                                         &plan);
        EXPECT_EQ(rejected.status, MetadataNamedStatus::InvalidValue);
        EXPECT_EQ(rejected.failed_field, 0U);
        ASSERT_EQ(plan.entries.size(), 6U);
        EXPECT_EQ(plan.entries[3].entry.value.scalar.u64, 3U);
        for (size_t i = 0U; i < plan.entries.size(); ++i) {
            const auto& payload = plan.entries[i].entry.value.payload;
            EXPECT_EQ(std::vector<std::byte>(payload.begin(), payload.end()),
                      before[i]);
        }
    }

}  // namespace
}  // namespace openmeta
