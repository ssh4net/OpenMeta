// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/netpbm_transfer_internal.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static std::vector<std::byte> netpbm_bytes(std::string_view header,
                                               std::span<const uint8_t> raster)
    {
        std::vector<std::byte> bytes;
        bytes.reserve(header.size() + raster.size());
        for (const char value : header) {
            bytes.push_back(static_cast<std::byte>(
                static_cast<uint8_t>(value)));
        }
        for (const uint8_t value : raster) {
            bytes.push_back(static_cast<std::byte>(value));
        }
        return bytes;
    }

    TEST(NetpbmTransfer, P4UsesRowPaddedBitmapExtentAndOneBitSamples)
    {
        constexpr uint8_t raster[] = { 0x80U, 0x00U, 0xAAU, 0x80U };
        const std::vector<std::byte> input
            = netpbm_bytes("P4\n# row-padded bitmap\n9 2\n", raster);
        TransferTargetImageSpec actual;
        std::string message;
        EXPECT_EQ(netpbm_transfer_internal::validate(input, {}, &message,
                                                      &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_TRUE(actual.has_dimensions);
        EXPECT_EQ(actual.width, 9U);
        EXPECT_EQ(actual.height, 2U);
        EXPECT_EQ(actual.samples_per_pixel, 1U);
        ASSERT_EQ(actual.bits_per_sample_count, 1U);
        EXPECT_EQ(actual.bits_per_sample[0], 1U);
        ASSERT_EQ(actual.sample_format_count, 1U);
        EXPECT_EQ(actual.sample_format[0], 1U);
        EXPECT_TRUE(actual.has_orientation);
        EXPECT_EQ(actual.orientation, 1U);
        EXPECT_FALSE(actual.has_compression);
        EXPECT_FALSE(actual.has_planar_configuration);
        EXPECT_FALSE(actual.has_exif_color_space);

        std::vector<std::byte> truncated = input;
        truncated.pop_back();
        EXPECT_EQ(netpbm_transfer_internal::validate(truncated, {}, &message),
                  TransferStatus::Malformed);
        std::vector<std::byte> oversized = input;
        oversized.push_back(std::byte { 0U });
        EXPECT_EQ(netpbm_transfer_internal::validate(oversized, {}, &message),
                  TransferStatus::Malformed);
    }

    TEST(NetpbmTransfer, P5UsesMaxvalStorageAndConsumesOneBinaryDelimiter)
    {
        constexpr uint8_t eight_bit_raster[] = { '\n', 0xFFU };
        const std::vector<std::byte> eight_bit
            = netpbm_bytes("P5\n2 1\n255 ", eight_bit_raster);
        TransferTargetImageSpec expected;
        expected.has_orientation = true;
        expected.orientation = 1U;
        expected.bits_per_sample_count = 1U;
        expected.bits_per_sample[0] = 8U;
        expected.sample_format_count = 1U;
        expected.sample_format[0] = 1U;
        TransferTargetImageSpec actual;
        std::string message;
        EXPECT_EQ(netpbm_transfer_internal::validate(eight_bit, expected,
                                                      &message, &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.bits_per_sample[0], 8U);
        EXPECT_EQ(actual.sample_format[0], 1U);

        constexpr uint8_t sixteen_bit_raster[] = { 0x01U, 0x00U };
        const std::vector<std::byte> sixteen_bit
            = netpbm_bytes("P5\n1 1\n256\n", sixteen_bit_raster);
        expected.bits_per_sample[0] = 16U;
        EXPECT_EQ(netpbm_transfer_internal::validate(sixteen_bit, expected,
                                                      &message, &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.bits_per_sample[0], 16U);

        expected.sample_format[0] = 3U;
        EXPECT_EQ(netpbm_transfer_internal::validate(sixteen_bit, expected,
                                                      &message),
                  TransferStatus::InvalidArgument);
        expected.sample_format[0] = 1U;
        expected.orientation = 6U;
        EXPECT_EQ(netpbm_transfer_internal::validate(sixteen_bit, expected,
                                                      &message),
                  TransferStatus::InvalidArgument);
    }

    TEST(NetpbmTransfer, PlainPbmAndPpmExposeTheirChannelFacts)
    {
        const std::vector<std::byte> pbm
            = netpbm_bytes("P1\n2 1\n01", {});
        TransferTargetImageSpec actual;
        std::string message;
        EXPECT_EQ(netpbm_transfer_internal::validate(pbm, {}, &message,
                                                      &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.bits_per_sample[0], 1U);
        EXPECT_EQ(actual.samples_per_pixel, 1U);

        const std::vector<std::byte> pbm_with_extra_sample
            = netpbm_bytes("P1\n1 1\n0 \n1", {});
        EXPECT_EQ(netpbm_transfer_internal::validate(pbm_with_extra_sample, {},
                                                      &message),
                  TransferStatus::Malformed);

        const std::vector<std::byte> ppm
            = netpbm_bytes("P3\n1 1\n255\n12 34 56\n", {});
        EXPECT_EQ(netpbm_transfer_internal::validate(ppm, {}, &message,
                                                      &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.samples_per_pixel, 3U);
        EXPECT_EQ(actual.bits_per_sample_count, 3U);
        EXPECT_EQ(actual.bits_per_sample[0], 8U);
        EXPECT_EQ(actual.sample_format_count, 3U);
        EXPECT_EQ(actual.sample_format[2], 1U);
    }

    TEST(NetpbmTransfer, PamValidatesCommonTupleDepthAndUnsigned16BitExtent)
    {
        constexpr uint8_t raster[] = { 0x00U, 0x01U, 0x00U, 0x02U,
                                       0x00U, 0x03U, 0x00U, 0x04U };
        const std::vector<std::byte> input = netpbm_bytes(
            "P7\n# rgba samples\nWIDTH 1\nHEIGHT 1\nDEPTH 4\nMAXVAL 65535\n"
            "TUPLTYPE RGB_ALPHA\nENDHDR\n",
            raster);
        TransferTargetImageSpec expected;
        expected.has_orientation = true;
        expected.orientation = 1U;
        expected.has_samples_per_pixel = true;
        expected.samples_per_pixel = 4U;
        expected.bits_per_sample_count = 4U;
        expected.sample_format_count = 4U;
        for (uint16_t index = 0U; index < 4U; ++index) {
            expected.bits_per_sample[index] = 16U;
            expected.sample_format[index] = 1U;
        }
        TransferTargetImageSpec actual;
        std::string message;
        EXPECT_EQ(netpbm_transfer_internal::validate(input, expected, &message,
                                                      &actual),
                  TransferStatus::Ok)
            << message;
        EXPECT_EQ(actual.samples_per_pixel, 4U);
        EXPECT_EQ(actual.bits_per_sample[3], 16U);
        EXPECT_FALSE(actual.has_compression);

        expected.sample_format[2] = 3U;
        EXPECT_EQ(netpbm_transfer_internal::validate(input, expected, &message),
                  TransferStatus::InvalidArgument);

        const std::vector<std::byte> bad_tuple = netpbm_bytes(
            "P7\nWIDTH 1\nHEIGHT 1\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB\n"
            "ENDHDR\n",
            raster);
        EXPECT_EQ(netpbm_transfer_internal::validate(bad_tuple, {}, &message),
                  TransferStatus::Malformed);
    }

    TEST(NetpbmTransfer, RawCommentCrLfEndsBeforeRaster)
    {
        constexpr uint8_t raster[] = { '\n' };
        const std::vector<std::byte> input
            = netpbm_bytes("P5\n1 1\n255# terminal comment\r\n", raster);
        std::string message;
        EXPECT_EQ(netpbm_transfer_internal::validate(input, {}, &message),
                  TransferStatus::Ok)
            << message;
    }

    TEST(NetpbmTransfer, ExplicitTiffCompressionClaimsAreUnsupported)
    {
        constexpr uint8_t raster[] = { 0U };
        const std::vector<std::byte> input
            = netpbm_bytes("P5\n1 1\n255\n", raster);
        TransferTargetImageSpec expected;
        expected.has_compression = true;
        expected.compression = 1U;
        std::string message;
        EXPECT_EQ(netpbm_transfer_internal::validate(input, expected, &message),
                  TransferStatus::Unsupported);
    }

}  // namespace
}  // namespace openmeta
