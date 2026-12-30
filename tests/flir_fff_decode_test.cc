// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/jpeg_flir_privacy_internal.h"
#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/simple_meta.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using detail::JpegFlirPart;
    using detail::JpegFlirRedaction;
    using detail::plan_jpeg_flir_redactions;

    static void append_bytes(std::vector<std::byte>* out, std::string_view s)
    {
        out->insert(out->end(), reinterpret_cast<const std::byte*>(s.data()),
                    reinterpret_cast<const std::byte*>(s.data() + s.size()));
    }


    static void append_u16be(std::vector<std::byte>* out, uint16_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) });
    }


    static void append_jpeg_segment(std::vector<std::byte>* out,
                                    uint16_t marker,
                                    std::span<const std::byte> payload)
    {
        out->push_back(std::byte { 0xFF });
        out->push_back(std::byte { static_cast<uint8_t>(marker & 0xFF) });
        const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2);
        append_u16be(out, seg_len);
        out->insert(out->end(), payload.begin(), payload.end());
    }


    static std::string_view arena_str(const ByteArena& arena, ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }


    static void set_u16(std::vector<std::byte>* bytes, size_t offset,
                        uint16_t value, bool little_endian)
    {
        if (little_endian) {
            (*bytes)[offset] = std::byte { static_cast<uint8_t>(value & 0xFFU) };
            (*bytes)[offset + 1U]
                = std::byte { static_cast<uint8_t>((value >> 8U) & 0xFFU) };
        } else {
            (*bytes)[offset]
                = std::byte { static_cast<uint8_t>((value >> 8U) & 0xFFU) };
            (*bytes)[offset + 1U]
                = std::byte { static_cast<uint8_t>(value & 0xFFU) };
        }
    }


    static void set_u32(std::vector<std::byte>* bytes, size_t offset,
                        uint32_t value, bool little_endian)
    {
        for (size_t i = 0U; i < 4U; ++i) {
            const size_t shift = little_endian ? i * 8U : (3U - i) * 8U;
            (*bytes)[offset + i]
                = std::byte { static_cast<uint8_t>((value >> shift) & 0xFFU) };
        }
    }


    static void set_record(std::vector<std::byte>* bytes, size_t table_offset,
                           uint16_t type, uint32_t record_offset,
                           uint32_t record_size, bool little_endian)
    {
        set_u16(bytes, table_offset, type, little_endian);
        set_u32(bytes, table_offset + 0x0CU, record_offset, little_endian);
        set_u32(bytes, table_offset + 0x10U, record_size, little_endian);
    }


    static std::vector<std::byte> privacy_fff_stream(bool little_endian)
    {
        constexpr size_t raw_offset    = 0xA0U;
        constexpr size_t gps_offset    = 0xC0U;
        constexpr size_t camera_offset = 0xE0U;
        constexpr size_t camera_size   = 0x23CU;
        std::vector<std::byte> stream(camera_offset + camera_size,
                                      std::byte { 0 });
        stream[0] = std::byte { 'F' };
        stream[1] = std::byte { 'F' };
        stream[2] = std::byte { 'F' };
        set_u32(&stream, 0x14U, 100U, little_endian);
        set_u32(&stream, 0x18U, 0x40U, little_endian);
        set_u32(&stream, 0x1CU, 3U, little_endian);

        set_record(&stream, 0x40U, 0x0001U, raw_offset, 16U, little_endian);
        set_record(&stream, 0x60U, 0x002BU, gps_offset, 8U, little_endian);
        set_record(&stream, 0x80U, 0x0020U, camera_offset, camera_size,
                   little_endian);

        std::fill(stream.begin() + static_cast<std::ptrdiff_t>(raw_offset),
                  stream.begin()
                      + static_cast<std::ptrdiff_t>(raw_offset + 16U),
                  std::byte { 0x77 });
        std::fill(stream.begin() + static_cast<std::ptrdiff_t>(gps_offset),
                  stream.begin() + static_cast<std::ptrdiff_t>(gps_offset + 8U),
                  std::byte { 0x55 });
        std::fill(stream.begin() + static_cast<std::ptrdiff_t>(camera_offset),
                  stream.end(), std::byte { 0x22 });
        std::fill(stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_offset + 0x104U),
                  stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_offset + 0x114U),
                  std::byte { 'C' });
        std::fill(stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_offset + 0x1A0U),
                  stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_offset + 0x1B0U),
                  std::byte { 'L' });
        std::fill(stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_offset + 0x21CU),
                  stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_offset + 0x23CU),
                  std::byte { 'F' });
        return stream;
    }


    static std::vector<std::byte>
    make_flir_part_payload(std::span<const std::byte> stream, uint8_t index,
                           uint8_t count_minus_one)
    {
        std::vector<std::byte> payload;
        append_bytes(&payload, "FLIR");
        payload.push_back(std::byte { 0 });
        payload.push_back(std::byte { 1 });
        payload.push_back(std::byte { index });
        payload.push_back(std::byte { count_minus_one });
        payload.insert(payload.end(), stream.begin(), stream.end());
        return payload;
    }


    static size_t app1_file_offset(size_t app1_offset,
                                   size_t logical_offset) noexcept
    {
        return app1_offset + 8U + logical_offset;
    }


    static void expect_redaction(const JpegFlirRedaction& actual,
                                 size_t expected_offset, size_t expected_size)
    {
        EXPECT_EQ(actual.offset, expected_offset);
        EXPECT_EQ(actual.size, expected_size);
    }


    TEST(FlirPrivacy, PlansLittleAndBigEndianGpsAndSerialRedactions)
    {
        constexpr size_t app1_offset   = 1000U;
        constexpr size_t camera_offset = 0xE0U;
        for (const bool little_endian : { false, true }) {
            std::vector<std::byte> stream = privacy_fff_stream(little_endian);
            if (little_endian) {
                stream[0] = std::byte { 'A' };
            }
            const std::vector<std::byte> payload
                = make_flir_part_payload(stream, 0U, 0U);
            const std::array<JpegFlirPart, 1> parts = {
                JpegFlirPart { app1_offset,
                               std::span<const std::byte>(payload) },
            };
            std::vector<JpegFlirRedaction> redactions = { { 3U, 2U } };
            ASSERT_EQ(plan_jpeg_flir_redactions(parts, true, true, &redactions),
                      TransferStatus::Ok);
            ASSERT_EQ(redactions.size(), 5U);
            expect_redaction(redactions[0],
                             app1_file_offset(app1_offset, 0x60U), 0x20U);
            expect_redaction(redactions[1],
                             app1_file_offset(app1_offset, 0xC0U), 8U);
            expect_redaction(redactions[2],
                             app1_file_offset(app1_offset,
                                              camera_offset + 0x104U),
                             16U);
            expect_redaction(redactions[3],
                             app1_file_offset(app1_offset,
                                              camera_offset + 0x1A0U),
                             16U);
            expect_redaction(redactions[4],
                             app1_file_offset(app1_offset,
                                              camera_offset + 0x21CU),
                             32U);
            EXPECT_GE(redactions[0].offset, app1_offset + 8U);
            EXPECT_LE(redactions.back().offset + redactions.back().size,
                      app1_offset + payload.size());
            const size_t raw_begin = app1_file_offset(app1_offset, 0xA0U);
            const size_t raw_end   = app1_file_offset(app1_offset, 0xB0U);
            for (const JpegFlirRedaction& range : redactions) {
                EXPECT_TRUE(range.offset + range.size <= raw_begin
                            || range.offset >= raw_end);
            }
        }
    }


    TEST(FlirPrivacy, SplitsSerialFieldAcrossOutOfOrderParts)
    {
        constexpr size_t split                     = 0xE0U + 0x1A0U + 7U;
        constexpr size_t first_file_offset         = 2000U;
        constexpr size_t second_file_offset        = 1000U;
        const std::vector<std::byte> stream        = privacy_fff_stream(true);
        const std::vector<std::byte> first_payload = make_flir_part_payload(
            std::span<const std::byte>(stream).first(split), 0U, 1U);
        const std::vector<std::byte> second_payload = make_flir_part_payload(
            std::span<const std::byte>(stream).subspan(split), 1U, 1U);
        const std::array<JpegFlirPart, 2> parts = {
            JpegFlirPart { second_file_offset,
                           std::span<const std::byte>(second_payload) },
            JpegFlirPart { first_file_offset,
                           std::span<const std::byte>(first_payload) },
        };
        std::vector<JpegFlirRedaction> redactions;
        ASSERT_EQ(plan_jpeg_flir_redactions(parts, false, true, &redactions),
                  TransferStatus::Ok);
        ASSERT_EQ(redactions.size(), 4U);
        expect_redaction(redactions[0], second_file_offset + 8U, 9U);
        expect_redaction(redactions[1],
                         second_file_offset + 8U + (0xE0U + 0x21CU - split),
                         32U);
        expect_redaction(redactions[2],
                         app1_file_offset(first_file_offset, 0xE0U + 0x104U),
                         16U);
        expect_redaction(redactions[3],
                         app1_file_offset(first_file_offset, 0xE0U + 0x1A0U),
                         7U);
        for (const JpegFlirRedaction& range : redactions) {
            const bool in_first = range.offset >= first_file_offset + 8U
                                  && range.offset + range.size
                                         <= first_file_offset
                                                + first_payload.size();
            const bool in_second = range.offset >= second_file_offset + 8U
                                   && range.offset + range.size
                                          <= second_file_offset
                                                 + second_payload.size();
            EXPECT_TRUE(in_first || in_second);
        }
    }


    TEST(FlirPrivacy, RejectsOverlapsAndKeepsOutputOnFailure)
    {
        constexpr size_t app1_offset  = 1000U;
        std::vector<std::byte> stream = privacy_fff_stream(false);
        set_u32(&stream, 0x80U + 0x0CU, 0x70U, false);
        const std::vector<std::byte> payload    = make_flir_part_payload(stream,
                                                                         0U, 0U);
        const std::array<JpegFlirPart, 1> parts = {
            JpegFlirPart { app1_offset, std::span<const std::byte>(payload) },
        };
        std::vector<JpegFlirRedaction> redactions = { { 7U, 3U } };
        EXPECT_EQ(plan_jpeg_flir_redactions(parts, false, true, &redactions),
                  TransferStatus::Malformed);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 7U, 3U);

        std::vector<std::byte> record_overlap_stream = privacy_fff_stream(
            false);
        set_u32(&record_overlap_stream, 0x60U + 0x0CU, 0xA0U, false);
        const std::vector<std::byte> record_overlap_payload
            = make_flir_part_payload(record_overlap_stream, 0U, 0U);
        const std::array<JpegFlirPart, 1> record_overlap_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(record_overlap_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(record_overlap_parts, true, false,
                                            &redactions),
                  TransferStatus::Malformed);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 7U, 3U);

        const std::vector<std::byte> valid_stream  = privacy_fff_stream(false);
        const std::vector<std::byte> first_payload = make_flir_part_payload(
            std::span<const std::byte>(valid_stream).first(0x100U), 0U, 1U);
        const std::array<JpegFlirPart, 1> missing_part = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(first_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(missing_part, true, false,
                                            &redactions),
                  TransferStatus::Malformed);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 7U, 3U);

        const std::vector<std::byte> second_payload = make_flir_part_payload(
            std::span<const std::byte>(valid_stream).subspan(0x100U), 0U, 1U);
        const std::array<JpegFlirPart, 2> duplicate_part = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(first_payload) },
            JpegFlirPart { app1_offset + first_payload.size(),
                           std::span<const std::byte>(second_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(duplicate_part, true, false,
                                            &redactions),
                  TransferStatus::Malformed);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 7U, 3U);

        const std::vector<std::byte> indexed_second_payload
            = make_flir_part_payload(
                std::span<const std::byte>(valid_stream).subspan(0x100U), 1U,
                1U);
        const std::array<JpegFlirPart, 2> overlapping_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(first_payload) },
            JpegFlirPart { app1_offset + first_payload.size() - 1U,
                           std::span<const std::byte>(indexed_second_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(overlapping_parts, true, false,
                                            &redactions),
                  TransferStatus::Malformed);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 7U, 3U);
    }


    TEST(FlirPrivacy, RefusesChecksummedGpsAndPersonalRedactions)
    {
        constexpr size_t app1_offset  = 1000U;
        std::vector<std::byte> stream = privacy_fff_stream(false);
        set_u32(&stream, 0x3CU, 1U, false);
        const std::vector<std::byte> header_check_payload
            = make_flir_part_payload(stream, 0U, 0U);
        const std::array<JpegFlirPart, 1> header_check_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(header_check_payload) },
        };
        std::vector<JpegFlirRedaction> redactions = { { 9U, 4U } };
        EXPECT_EQ(plan_jpeg_flir_redactions(header_check_parts, true, false,
                                            &redactions),
                  TransferStatus::Unsupported);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 9U, 4U);

        stream = privacy_fff_stream(false);
        set_u32(&stream, 0x60U + 0x1CU, 1U, false);
        const std::vector<std::byte> gps_check_payload
            = make_flir_part_payload(stream, 0U, 0U);
        const std::array<JpegFlirPart, 1> gps_check_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(gps_check_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(gps_check_parts, true, false,
                                            &redactions),
                  TransferStatus::Unsupported);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 9U, 4U);

        stream = privacy_fff_stream(false);
        set_u32(&stream, 0x80U + 0x1CU, 1U, false);
        const std::vector<std::byte> camera_check_payload
            = make_flir_part_payload(stream, 0U, 0U);
        const std::array<JpegFlirPart, 1> camera_check_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(camera_check_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(camera_check_parts, false, true,
                                            &redactions),
                  TransferStatus::Unsupported);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 9U, 4U);

        EXPECT_EQ(plan_jpeg_flir_redactions(camera_check_parts, true, false,
                                            &redactions),
                  TransferStatus::Ok);
        ASSERT_EQ(redactions.size(), 2U);
        expect_redaction(redactions[0], app1_file_offset(app1_offset, 0x60U),
                         0x20U);
        expect_redaction(redactions[1], app1_file_offset(app1_offset, 0xC0U),
                         8U);
    }


    TEST(FlirPrivacy, RefusesNonzeroTruncatedSerialButAcceptsZeroPrefix)
    {
        constexpr size_t app1_offset  = 1000U;
        constexpr size_t camera_start = 0xE0U;
        std::vector<std::byte> stream = privacy_fff_stream(false);
        set_u32(&stream, 0x80U + 0x10U, 0x104U + 5U, false);
        const std::vector<std::byte> nonzero_payload
            = make_flir_part_payload(stream, 0U, 0U);
        const std::array<JpegFlirPart, 1> nonzero_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(nonzero_payload) },
        };
        std::vector<JpegFlirRedaction> redactions = { { 11U, 6U } };
        EXPECT_EQ(plan_jpeg_flir_redactions(nonzero_parts, false, true,
                                            &redactions),
                  TransferStatus::Unsupported);
        ASSERT_EQ(redactions.size(), 1U);
        expect_redaction(redactions[0], 11U, 6U);

        std::fill(stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_start + 0x104U),
                  stream.begin()
                      + static_cast<std::ptrdiff_t>(camera_start + 0x109U),
                  std::byte { 0 });
        const std::vector<std::byte> zero_payload
            = make_flir_part_payload(stream, 0U, 0U);
        const std::array<JpegFlirPart, 1> zero_parts = {
            JpegFlirPart { app1_offset,
                           std::span<const std::byte>(zero_payload) },
        };
        EXPECT_EQ(plan_jpeg_flir_redactions(zero_parts, false, true,
                                            &redactions),
                  TransferStatus::Ok);
        EXPECT_TRUE(redactions.empty());
    }


    TEST(Flir, MultipartApp1StaysOutOfJumbfDuringCreationAndTransfer)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const auto plain  = container_test::make_jpeg_fixture();
        const auto stream = privacy_fff_stream(true);
        const auto data   = std::span<const std::byte>(stream);
        std::vector<std::byte> parts;
        append_jpeg_segment(&parts, 0xE1U,
                            make_flir_part_payload(data.first(256U), 0U, 1U));
        append_jpeg_segment(&parts, 0xE1U,
                            make_flir_part_payload(data.subspan(256U), 1U, 1U));
        auto jpeg = plain.bytes;
        jpeg.insert(jpeg.begin() + 2, parts.begin(), parts.end());

        const MetadataAssignment fields[] = { { "XMP-dc:Title", "Thermal" } };
        std::vector<std::byte> edited;
        const auto result = create_missing_metadata(jpeg, fields, &edited);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_NE(std::search(edited.begin(), edited.end(), parts.begin(),
                              parts.end()),
                  edited.end());

        ReadTransferSourceSnapshotOptions options;
        options.preserve_raw_carriers = true;
        const auto read = read_transfer_source_snapshot_bytes(edited, options);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        size_t flir_parts  = 0U;
        uint64_t xmp_bytes = 0U;
        for (const auto& carrier : read.snapshot.raw_carriers) {
            if (carrier.block.kind == ContainerBlockKind::Xmp) {
                xmp_bytes += carrier.block.outer_size;
            }
            if (carrier.block.kind == ContainerBlockKind::MakerNote
                && carrier.block.part_count == 2U) {
                ++flir_parts;
            }
        }
        ASSERT_EQ(flir_parts, 2U);
        ASSERT_GT(xmp_bytes, 0U);
        EXPECT_EQ(edited.size(), jpeg.size() + xmp_bytes);

        PrepareTransferRequest request;
        request.target_format        = TransferTargetFormat::Jpeg;
        request.include_exif_app1    = false;
        request.include_iptc_app13   = false;
        request.include_icc_app2     = false;
        request.include_xmp_app1     = true;
        request.xmp_include_existing = true;
        request.xmp_project_exif     = false;
        request.xmp_project_iptc     = false;
        request.raw_carrier_passthrough_mode
            = TransferRawCarrierPassthroughMode::WhenSafe;
        PreparedTransferBundle bundle;
        const auto prepared
            = prepare_metadata_for_target_snapshot(read.snapshot, request,
                                                   &bundle);
        ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
        ASSERT_EQ(bundle.blocks.size(), 1U);
        EXPECT_EQ(bundle.blocks.front().route, "jpeg:app1-xmp");
    }

    TEST(Flir, SimpleMetaReadJpegFff)
    {
        // Minimal JPEG with a single APP1 FLIR segment containing:
        // - FLIR preamble (8 bytes)
        // - FFF header (0x40)
        // - 1 record directory entry (0x20) pointing to a CameraInfo record.
        std::vector<std::byte> jpeg;
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD8 });

        std::vector<std::byte> flir;
        append_bytes(&flir, "FLIR");
        flir.push_back(std::byte { 0x00 });
        flir.push_back(std::byte { 0x01 });
        flir.push_back(std::byte { 0x00 });  // part index
        flir.push_back(std::byte { 0x00 });  // total-1 (1 part)

        std::vector<std::byte> fff;
        fff.resize(0x90, std::byte { 0x00 });
        fff[0x00] = std::byte { 'F' };
        fff[0x01] = std::byte { 'F' };
        fff[0x02] = std::byte { 'F' };
        fff[0x03] = std::byte { 0x00 };
        // CreatorSoftware at 0x04 (string[16]).
        fff[0x04] = std::byte { 'F' };
        fff[0x05] = std::byte { 'L' };
        fff[0x06] = std::byte { 'I' };
        fff[0x07] = std::byte { 'R' };
        // Version (u32) at 0x14, big-endian.
        fff[0x14] = std::byte { 0x00 };
        fff[0x15] = std::byte { 0x00 };
        fff[0x16] = std::byte { 0x00 };
        fff[0x17] = std::byte { 0x64 };  // 100
        // Directory offset at 0x18 -> 0x40.
        fff[0x18] = std::byte { 0x00 };
        fff[0x19] = std::byte { 0x00 };
        fff[0x1A] = std::byte { 0x00 };
        fff[0x1B] = std::byte { 0x40 };
        // Directory count at 0x1c -> 1.
        fff[0x1C] = std::byte { 0x00 };
        fff[0x1D] = std::byte { 0x00 };
        fff[0x1E] = std::byte { 0x00 };
        fff[0x1F] = std::byte { 0x01 };

        // Record directory entry at 0x40.
        // rec_type = 0x20 (CameraInfo)
        fff[0x40] = std::byte { 0x00 };
        fff[0x41] = std::byte { 0x20 };
        // rec_subtype = 1
        fff[0x42] = std::byte { 0x00 };
        fff[0x43] = std::byte { 0x01 };
        // rec_version = 0x64
        fff[0x44] = std::byte { 0x00 };
        fff[0x45] = std::byte { 0x00 };
        fff[0x46] = std::byte { 0x00 };
        fff[0x47] = std::byte { 0x64 };
        // index id = 1
        fff[0x48] = std::byte { 0x00 };
        fff[0x49] = std::byte { 0x00 };
        fff[0x4A] = std::byte { 0x00 };
        fff[0x4B] = std::byte { 0x01 };
        // record offset = 0x60
        fff[0x4C] = std::byte { 0x00 };
        fff[0x4D] = std::byte { 0x00 };
        fff[0x4E] = std::byte { 0x00 };
        fff[0x4F] = std::byte { 0x60 };
        // record length = 0x30
        fff[0x50] = std::byte { 0x00 };
        fff[0x51] = std::byte { 0x00 };
        fff[0x52] = std::byte { 0x00 };
        fff[0x53] = std::byte { 0x30 };

        // CameraInfo record (0x30 bytes) at 0x60.
        // Byte-order check u16 at offset 0: 0x0002 (big-endian).
        fff[0x60] = std::byte { 0x00 };
        fff[0x61] = std::byte { 0x02 };
        // Emissivity float bits at offset 0x20 within record. Leave as 0.

        flir.insert(flir.end(), fff.begin(), fff.end());
        append_jpeg_segment(&jpeg, 0xFFE1, flir);

        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });

        MetaStore store;

        std::array<ContainerBlockRef, 16> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 4096> payload {};
        std::array<uint32_t, 64> scratch_indices {};

        ExifDecodeOptions exif_opts;
        exif_opts.decode_makernote = true;
        PayloadOptions payload_opts;

        const SimpleMetaResult res = simple_meta_read(
            std::span<const std::byte>(jpeg.data(), jpeg.size()), store, blocks,
            ifds, payload, scratch_indices, exif_opts, payload_opts);

        EXPECT_EQ(res.scan.status, ScanStatus::Ok);

        bool found = false;
        for (const Entry& e : store.entries()) {
            if (e.key.kind != MetaKeyKind::ExifTag) {
                continue;
            }
            if (e.key.data.exif_tag.tag != 0x0020u) {
                continue;
            }
            const std::string_view ifd
                = arena_str(store.arena(), e.key.data.exif_tag.ifd);
            if (ifd == "mk_flir_fff_camerainfo_0") {
                found = true;
                EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
                EXPECT_EQ(e.value.elem_type, MetaElementType::F32);
                break;
            }
        }
        EXPECT_TRUE(found);
    }

}  // namespace
}  // namespace openmeta
