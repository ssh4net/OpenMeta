// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"

#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    static std::string_view text_value(const MetaStore& store,
                                       const MetaKeyView& key)
    {
        const auto found = store.find_all(key);
        if (found.size() != 1U) {
            return {};
        }
        const MetaValue& value = store.entry(found.front()).value;
        if (value.kind != MetaValueKind::Text) {
            return {};
        }
        const std::span<const std::byte> bytes = store.arena().span(
            value.data.span);
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static void append_box(Bytes* output, std::array<char, 4U> type,
                           std::span<const std::byte> payload)
    {
        container_test::append_u32_be(output, static_cast<uint32_t>(
                                                  8U + payload.size()));
        for (const char byte : type) {
            output->push_back(static_cast<std::byte>(byte));
        }
        output->insert(output->end(), payload.begin(), payload.end());
    }

    static Bytes c2pa_jpeg_fixture()
    {
        const std::array<std::byte, 23U> jumd = {
            std::byte { 0x63U }, std::byte { 0x62U }, std::byte { 0x6FU },
            std::byte { 0x72U }, std::byte { 0x00U }, std::byte { 0x11U },
            std::byte { 0x00U }, std::byte { 0x10U }, std::byte { 0x80U },
            std::byte { 0x00U }, std::byte { 0x00U }, std::byte { 0xAAU },
            std::byte { 0x00U }, std::byte { 0x38U }, std::byte { 0x9BU },
            std::byte { 0x71U }, std::byte { 0x03U }, std::byte { 'c' },
            std::byte { '2' },   std::byte { 'p' },   std::byte { 'a' },
            std::byte { 0U },    std::byte { 0U },
        };
        const std::array<std::byte, 4U> cbor = {
            std::byte { 0xA1U },
            std::byte { 0x61U },
            std::byte { 0x61U },
            std::byte { 0x01U },
        };
        Bytes jumd_box;
        append_box(&jumd_box, { 'j', 'u', 'm', 'd' }, jumd);
        Bytes cbor_box;
        append_box(&cbor_box, { 'c', 'b', 'o', 'r' }, cbor);
        Bytes jumb_payload = jumd_box;
        jumb_payload.insert(jumb_payload.end(), cbor_box.begin(),
                            cbor_box.end());
        Bytes jumb_box;
        append_box(&jumb_box, { 'j', 'u', 'm', 'b' }, jumb_payload);

        Bytes segment_payload = {
            std::byte { 'J' }, std::byte { 'P' }, std::byte { 0U },
            std::byte { 0U },  std::byte { 0U },  std::byte { 0U },
            std::byte { 0U },  std::byte { 1U },
        };
        segment_payload.insert(segment_payload.end(), jumb_box.begin(),
                               jumb_box.end());
        Bytes jpeg = { std::byte { 0xFFU }, std::byte { 0xD8U },
                       std::byte { 0xFFU }, std::byte { 0xEBU } };
        const uint16_t segment_length = static_cast<uint16_t>(
            segment_payload.size() + 2U);
        jpeg.push_back(static_cast<std::byte>((segment_length >> 8U) & 0xFFU));
        jpeg.push_back(static_cast<std::byte>(segment_length & 0xFFU));
        jpeg.insert(jpeg.end(), segment_payload.begin(), segment_payload.end());
        jpeg.push_back(std::byte { 0xFFU });
        jpeg.push_back(std::byte { 0xD9U });
        return jpeg;
    }

    TEST(MetadataCreateOnly, AddsToJpegAndTiffAndKeepsImageBytes)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const std::array<MetadataAssignment, 2U> fields = { {
            { "IFD0:Artist", "Demo" },
            { "XMP-dc:Title", "New title" },
        } };
        const container_test::JpegFixture jpeg
            = container_test::make_jpeg_fixture();
        Bytes jpeg_output;
        const MetadataCreateOnlyResult jpeg_result
            = create_missing_metadata(jpeg.bytes, fields, &jpeg_output);
        ASSERT_TRUE(jpeg_result.ok())
            << metadata_create_only_status_name(jpeg_result.status);
        EXPECT_EQ(jpeg_result.created, 2U);
        const std::span<const std::byte> jpeg_scan(jpeg.bytes.data()
                                                       + jpeg.scan_offset,
                                                   jpeg.bytes.size()
                                                       - jpeg.scan_offset);
        const auto copied_scan_start
            = std::search(jpeg_output.begin(), jpeg_output.end(),
                          jpeg_scan.begin(), jpeg_scan.end());
        ASSERT_NE(copied_scan_start, jpeg_output.end());
        const std::span<const std::byte> copied_scan(&*copied_scan_start,
                                                     jpeg_scan.size());
        EXPECT_TRUE(std::equal(jpeg_scan.begin(), jpeg_scan.end(),
                               copied_scan.begin(), copied_scan.end()));
        constexpr std::array<std::byte, 8U> comment_segment = {
            std::byte { 0xFFU }, std::byte { 0xFEU }, std::byte { 0x00U },
            std::byte { 0x06U }, std::byte { 'k' },   std::byte { 'e' },
            std::byte { 'e' },   std::byte { 'p' },
        };
        EXPECT_NE(std::search(jpeg_output.begin(), jpeg_output.end(),
                              comment_segment.begin(), comment_segment.end()),
                  jpeg_output.end());
        const auto jpeg_read = read_transfer_source_snapshot_bytes(jpeg_output);
        ASSERT_EQ(jpeg_read.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(jpeg_read.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x013BU)),
                  "Demo");
        EXPECT_FALSE(jpeg_read.snapshot.store
                         .find_all(make_xmp_property_key_view(
                             "http://purl.org/dc/elements/1.1/",
                             "title[@xml:lang=x-default]"))
                         .empty());

        const Bytes tiff = container_test::make_tiff_fixture({});
        Bytes tiff_output;
        const MetadataCreateOnlyResult tiff_result
            = create_missing_metadata(tiff, fields, &tiff_output);
        ASSERT_TRUE(tiff_result.ok())
            << metadata_create_only_status_name(tiff_result.status) << ": "
            << static_cast<unsigned int>(tiff_result.transfer_status);
        EXPECT_EQ(tiff_result.created, 2U);
        constexpr std::array<std::byte, 4U> pixels = {
            std::byte { 0x11U },
            std::byte { 0x22U },
            std::byte { 0x33U },
            std::byte { 0x44U },
        };
        EXPECT_NE(std::search(tiff_output.begin(), tiff_output.end(),
                              pixels.begin(), pixels.end()),
                  tiff_output.end());
        const auto tiff_read = read_transfer_source_snapshot_bytes(tiff_output);
        ASSERT_EQ(tiff_read.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(tiff_read.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x013BU)),
                  "Demo");
        EXPECT_FALSE(tiff_read.snapshot.store
                         .find_all(make_xmp_property_key_view(
                             "http://purl.org/dc/elements/1.1/",
                             "title[@xml:lang=x-default]"))
                         .empty());
    }

#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    TEST(MetadataCreateOnly, UnverifiableXmpDoesNotReplaceOutput)
    {
        const MetadataAssignment fields[] = { { "XMP-dc:Title", "Sky" } };
        const Bytes sentinel { std::byte { 42U } };
        auto output = sentinel;
        const auto result
            = create_missing_metadata(container_test::make_jpeg_fixture().bytes,
                                      fields, &output);
        EXPECT_FALSE(result.ok());
        EXPECT_EQ(output, sentinel);
    }
#endif

    TEST(MetadataCreateOnly, PreservesOldArtistAddsCreditAndIsIdempotent)
    {
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 1U> original = { {
            { "IFD0:Artist", "Old" },
        } };
        Bytes seeded;
        const MetadataCreateOnlyResult initial
            = create_missing_metadata(fixture.bytes, original, &seeded);
        ASSERT_TRUE(initial.ok())
            << metadata_create_only_status_name(initial.status);

        const std::array<MetadataAssignment, 2U> fields = { {
            { "IFD0:Artist", "New" },
            { "IPTC:Credit", "More" },
        } };
        Bytes edited;
        const MetadataCreateOnlyResult first
            = create_missing_metadata(seeded, fields, &edited);
        ASSERT_TRUE(first.ok())
            << metadata_create_only_status_name(first.status);
        EXPECT_EQ(first.created, 1U);
        EXPECT_EQ(first.preserved, 1U);
        EXPECT_EQ(first.rejected, 0U);

        const auto read = read_transfer_source_snapshot_bytes(edited);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(read.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x013BU)),
                  "Old");
        EXPECT_FALSE(
            read.snapshot.store.find_all(make_iptc_dataset_key_view(2U, 110U))
                .empty());

        Bytes repeated;
        const MetadataCreateOnlyResult second
            = create_missing_metadata(edited, fields, &repeated);
        ASSERT_TRUE(second.ok())
            << metadata_create_only_status_name(second.status);
        EXPECT_EQ(second.created, 0U);
        EXPECT_EQ(second.preserved, 2U);
        EXPECT_EQ(second.rejected, 0U);
        EXPECT_EQ(repeated, edited);
    }

    TEST(MetadataCreateOnly, ReEditsJpegWithArtistAndIsoBeforeAddingMake)
    {
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 2U> first_fields = { {
            { "IFD0:Artist", "First Author" },
            { "ExifIFD:ISO", "200" },
        } };
        Bytes seeded;
        const MetadataCreateOnlyResult initial
            = create_missing_metadata(fixture.bytes, first_fields, &seeded);
        ASSERT_TRUE(initial.ok())
            << metadata_create_only_status_name(initial.status);

        const std::array<MetadataAssignment, 2U> second_fields = { {
            { "IFD0:Artist", "Replacement Author" },
            { "IFD0:Make", "Example" },
        } };
        Bytes edited;
        const MetadataCreateOnlyResult second
            = create_missing_metadata(seeded, second_fields, &edited);
        ASSERT_TRUE(second.ok())
            << metadata_create_only_status_name(second.status);
        EXPECT_EQ(second.created, 1U);
        EXPECT_EQ(second.preserved, 1U);

        const auto decoded = read_transfer_source_snapshot_bytes(edited);
        ASSERT_EQ(decoded.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(decoded.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x013BU)),
                  "First Author");
        EXPECT_EQ(text_value(decoded.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x010FU)),
                  "Example");
        const auto iso = decoded.snapshot.store.find_all(
            make_exif_tag_key_view("exififd", 0x8827U));
        ASSERT_EQ(iso.size(), 1U);
        EXPECT_EQ(decoded.snapshot.store.entry(iso.front()).value.data.u64,
                  200U);
    }

    TEST(MetadataCreateOnly, AddsToJpegWithNativeChromaPositioning)
    {
        using namespace container_test;
        for (const bool be : { false, true }) {
            auto jpeg  = make_jpeg_fixture().bytes;
            Bytes app1 = { std::byte { 0xFF }, std::byte { 0xE1 },
                           std::byte { 0 },    std::byte { 34 },
                           std::byte { 'E' },  std::byte { 'x' },
                           std::byte { 'i' },  std::byte { 'f' },
                           std::byte { 0 },    std::byte { 0 } };
            append_tiff_uint(&app1, 2U, be ? 0x4D4DU : 0x4949U, be);
            append_tiff_uint(&app1, 2U, 42U, be);
            append_tiff_uint(&app1, 4U, 8U, be);
            append_tiff_uint(&app1, 2U, 1U, be);
            append_tiff_scalar_entry(&app1, { false, be, false }, 0x0213U, 3U,
                                     2U);
            append_tiff_uint(&app1, 4U, 0U, be);
            jpeg.insert(jpeg.begin() + 2, app1.begin(), app1.end());
            const MetadataAssignment fields[] = {
                { "IFD0:Software", "OpenMeta" }, { "ExifIFD:FNumber", "2.8" }
            };
            Bytes edited;
            const auto result = create_missing_metadata(jpeg, fields, &edited);
            ASSERT_TRUE(result.ok())
                << metadata_create_only_status_name(result.status);
            const auto check = read_transfer_source_snapshot_bytes(edited);
            ASSERT_EQ(check.status, TransferStatus::Ok);
            const auto& store = check.snapshot.store;
            const auto tag    = store.find_all(
                make_exif_tag_key_view("ifd0", 0x0213U));
            ASSERT_EQ(tag.size(), 1U);
            EXPECT_EQ(store.entry(tag.front()).value.data.u64, 2U);
            EXPECT_EQ(text_value(store, make_exif_tag_key_view("ifd0", 0x0131U)),
                      "OpenMeta");
        }
    }

    TEST(MetadataCreateOnly, PreservesUnselectedXmpDuringExifEdit)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 1U> title = { {
            { "XMP-dc:Title", "Existing title" },
        } };
        Bytes seeded;
        const MetadataCreateOnlyResult initial
            = create_missing_metadata(fixture.bytes, title, &seeded);
        ASSERT_TRUE(initial.ok())
            << metadata_create_only_status_name(initial.status);

        const std::array<MetadataAssignment, 1U> make = { {
            { "IFD0:Make", "Example" },
        } };
        Bytes edited;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(seeded, make, &edited);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        const auto decoded = read_transfer_source_snapshot_bytes(edited);
        ASSERT_EQ(decoded.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(decoded.snapshot.store,
                             make_xmp_property_key_view(
                                 "http://purl.org/dc/elements/1.1/",
                                 "title[@xml:lang=x-default]")),
                  "Existing title");
        EXPECT_EQ(text_value(decoded.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x010FU)),
                  "Example");

        const Bytes tiff = container_test::make_tiff_fixture({});
        Bytes tiff_seeded;
        const MetadataCreateOnlyResult tiff_initial
            = create_missing_metadata(tiff, title, &tiff_seeded);
        ASSERT_TRUE(tiff_initial.ok())
            << metadata_create_only_status_name(tiff_initial.status);
        Bytes tiff_edited;
        const MetadataCreateOnlyResult tiff_result
            = create_missing_metadata(tiff_seeded, make, &tiff_edited);
        ASSERT_TRUE(tiff_result.ok())
            << metadata_create_only_status_name(tiff_result.status);
        const auto tiff_decoded = read_transfer_source_snapshot_bytes(
            tiff_edited);
        ASSERT_EQ(tiff_decoded.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(tiff_decoded.snapshot.store,
                             make_xmp_property_key_view(
                                 "http://purl.org/dc/elements/1.1/",
                                 "title[@xml:lang=x-default]")),
                  "Existing title");
        EXPECT_EQ(text_value(tiff_decoded.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x010FU)),
                  "Example");
    }

    TEST(MetadataCreateOnly, DoesNotPublishPartialNamedCreation)
    {
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 2U> fields = { {
            { "IFD0:Artist", "Would be accepted alone" },
            { "IFD0:Artist", "duplicate singleton" },
        } };
        Bytes output       = { std::byte { 0xAAU }, std::byte { 0x55U } };
        const Bytes before = output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(fixture.bytes, fields, &output);
        EXPECT_FALSE(result.ok());
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::NamedCreationFailed);
        EXPECT_EQ(result.failed_field, 1U);
        EXPECT_EQ(output, before);
    }

    TEST(MetadataCreateOnly, KeepsExistingBagAsAWholeAndLocalizedSiblings)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 1U> initial_subject = { {
            { "XMP-dc:Subject", "old keyword" },
        } };
        Bytes with_subject;
        const MetadataCreateOnlyResult initial
            = create_missing_metadata(fixture.bytes, initial_subject,
                                      &with_subject);
        ASSERT_TRUE(initial.ok())
            << metadata_create_only_status_name(initial.status);

        const std::array<MetadataAssignment, 2U> new_subjects = { {
            { "XMP-dc:Subject", "new one" },
            { "XMP-dc:Subject", "new two" },
        } };
        Bytes unchanged;
        const MetadataCreateOnlyResult bag_result
            = create_missing_metadata(with_subject, new_subjects, &unchanged);
        ASSERT_TRUE(bag_result.ok())
            << metadata_create_only_status_name(bag_result.status);
        EXPECT_EQ(bag_result.created, 0U);
        EXPECT_EQ(bag_result.preserved, 1U);
        EXPECT_EQ(bag_result.rejected, 1U);
        EXPECT_EQ(unchanged, with_subject);

        const std::array<MetadataAssignment, 1U> french = { {
            { "XMP-xmpRights:UsageTerms-fr", "Droits en francais" },
        } };
        Bytes with_french;
        const MetadataCreateOnlyResult french_result
            = create_missing_metadata(fixture.bytes, french, &with_french);
        ASSERT_TRUE(french_result.ok())
            << metadata_create_only_status_name(french_result.status);

        // A third-party packet identifies its previous toolkit. Rewriting
        // it must keep the author's localized value when xmptk changes.
        const auto label = std::as_bytes(std::span("OpenMeta", 8U));
        auto at          = std::search(with_french.begin(), with_french.end(),
                                       label.begin(), label.end());
        ASSERT_NE(at, with_french.end());
        const auto previous = std::as_bytes(std::span("OtherKit", 8U));
        std::copy(previous.begin(), previous.end(), at);
        const std::array<MetadataAssignment, 1U> default_rights = { {
            { "XMP-xmpRights:UsageTerms", "Default terms" },
        } };
        Bytes with_both;
        const MetadataCreateOnlyResult default_result
            = create_missing_metadata(with_french, default_rights, &with_both);
        ASSERT_TRUE(default_result.ok())
            << metadata_create_only_status_name(default_result.status) << ": "
            << static_cast<unsigned int>(default_result.transfer_status);
        EXPECT_EQ(default_result.created, 1U);
        const auto decoded = read_transfer_source_snapshot_bytes(with_both);
        ASSERT_EQ(decoded.status, TransferStatus::Ok);
        EXPECT_FALSE(decoded.snapshot.store
                         .find_all(make_xmp_property_key_view(
                             "http://ns.adobe.com/xap/1.0/rights/",
                             "UsageTerms[@xml:lang=fr]"))
                         .empty());
        EXPECT_FALSE(decoded.snapshot.store
                         .find_all(make_xmp_property_key_view(
                             "http://ns.adobe.com/xap/1.0/rights/",
                             "UsageTerms[@xml:lang=x-default]"))
                         .empty());
    }

    TEST(MetadataCreateOnly, DoesNotMixNewCaptureTimeWithExistingCompanions)
    {
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 1U> first_time = { {
            { "ExifIFD:DateTimeOriginal", "2023:09:23 11:12:13.254+09:00" },
        } };
        Bytes seeded;
        const MetadataCreateOnlyResult initial
            = create_missing_metadata(fixture.bytes, first_time, &seeded);
        ASSERT_TRUE(initial.ok())
            << metadata_create_only_status_name(initial.status);
        EXPECT_EQ(initial.created, 3U);

        const std::array<MetadataAssignment, 1U> changed_time = { {
            { "ExifIFD:DateTimeOriginal", "2024:01:02 03:04:05.001-05:00" },
        } };
        Bytes output;
        const MetadataCreateOnlyResult repeated
            = create_missing_metadata(seeded, changed_time, &output);
        ASSERT_TRUE(repeated.ok())
            << metadata_create_only_status_name(repeated.status);
        EXPECT_EQ(repeated.created, 0U);
        EXPECT_EQ(repeated.preserved, 3U);
        EXPECT_EQ(repeated.rejected, 0U);
        EXPECT_EQ(output, seeded);
    }

    TEST(MetadataCreateOnly, KeepsRepeatedIptcValuesInRequestOrder)
    {
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 2U> fields = { {
            { "IPTC:Keywords", "sky" },
            { "IPTC:Keywords", "night" },
        } };
        Bytes created;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(fixture.bytes, fields, &created);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 2U);

        const auto read = read_transfer_source_snapshot_bytes(created);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        const auto keywords = read.snapshot.store.find_all(
            make_iptc_dataset_key_view(2U, 25U));
        ASSERT_EQ(keywords.size(), 2U);
        const MetaValue& first  = read.snapshot.store.entry(keywords[0U]).value;
        const MetaValue& second = read.snapshot.store.entry(keywords[1U]).value;
        ASSERT_TRUE(first.kind == MetaValueKind::Text
                    || first.kind == MetaValueKind::Bytes);
        ASSERT_TRUE(second.kind == MetaValueKind::Text
                    || second.kind == MetaValueKind::Bytes);
        const auto first_bytes = read.snapshot.store.arena().span(
            first.data.span);
        const auto second_bytes = read.snapshot.store.arena().span(
            second.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                       first_bytes.data()),
                                   first_bytes.size()),
                  "sky");
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                       second_bytes.data()),
                                   second_bytes.size()),
                  "night");

        Bytes repeated;
        const MetadataCreateOnlyResult second_result
            = create_missing_metadata(created, fields, &repeated);
        ASSERT_TRUE(second_result.ok())
            << metadata_create_only_status_name(second_result.status);
        EXPECT_EQ(second_result.created, 0U);
        EXPECT_EQ(second_result.preserved, 2U);
        EXPECT_EQ(repeated, created);
    }

    TEST(MetadataCreateOnly, DoesNotAddUtf8MarkerForBlockedIptcValue)
    {
        const container_test::JpegFixture fixture
            = container_test::make_jpeg_fixture();
        const std::array<MetadataAssignment, 1U> original = { {
            { "IPTC:By-line", "Old ASCII" },
        } };
        Bytes seeded;
        const MetadataCreateOnlyResult initial
            = create_missing_metadata(fixture.bytes, original, &seeded);
        ASSERT_TRUE(initial.ok())
            << metadata_create_only_status_name(initial.status);

        const std::array<MetadataAssignment, 1U> replacement = { {
            { "IPTC:By-line", "Renée" },
        } };
        Bytes unchanged;
        const MetadataCreateOnlyResult blocked
            = create_missing_metadata(seeded, replacement, &unchanged);
        ASSERT_TRUE(blocked.ok())
            << metadata_create_only_status_name(blocked.status);
        EXPECT_EQ(blocked.created, 0U);
        EXPECT_EQ(blocked.preserved, 1U);
        EXPECT_GT(blocked.rejected, 0U);
        EXPECT_EQ(unchanged, seeded);
        const auto read = read_transfer_source_snapshot_bytes(unchanged);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_TRUE(
            read.snapshot.store.find_all(make_iptc_dataset_key_view(1U, 90U))
                .empty());
    }

    TEST(MetadataCreateOnly, ReEditingExifAndGpsKeepsDirectoryValues)
    {
        const container_test::JpegFixture jpeg
            = container_test::make_jpeg_fixture();
        const Bytes tiff = container_test::make_tiff_fixture({});
        const std::array<MetadataAssignment, 2U> initial  = { {
            { "ExifIFD:DateTimeOriginal", "2023:09:23 11:12:13.254+09:00" },
            { "GPS:GPSLatitude", "-33.75" },
        } };
        const std::array<MetadataAssignment, 1U> addition = { {
            { "IFD0:Make", "Example camera" },
        } };

        Bytes jpeg_seeded;
        const MetadataCreateOnlyResult jpeg_initial
            = create_missing_metadata(jpeg.bytes, initial, &jpeg_seeded);
        ASSERT_TRUE(jpeg_initial.ok())
            << metadata_create_only_status_name(jpeg_initial.status);
        Bytes jpeg_edited;
        const MetadataCreateOnlyResult jpeg_edit
            = create_missing_metadata(jpeg_seeded, addition, &jpeg_edited);
        ASSERT_TRUE(jpeg_edit.ok())
            << metadata_create_only_status_name(jpeg_edit.status);
        const auto jpeg_read = read_transfer_source_snapshot_bytes(jpeg_edited);
        ASSERT_EQ(jpeg_read.status, TransferStatus::Ok);
        EXPECT_FALSE(jpeg_read.snapshot.store
                         .find_all(make_exif_tag_key_view("exififd", 0x9003U))
                         .empty());
        EXPECT_FALSE(jpeg_read.snapshot.store
                         .find_all(make_exif_tag_key_view("gpsifd", 2U))
                         .empty());
        EXPECT_EQ(text_value(jpeg_read.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x010FU)),
                  "Example camera");

        Bytes tiff_seeded;
        const MetadataCreateOnlyResult tiff_initial
            = create_missing_metadata(tiff, initial, &tiff_seeded);
        ASSERT_TRUE(tiff_initial.ok())
            << metadata_create_only_status_name(tiff_initial.status);
        Bytes tiff_edited;
        const MetadataCreateOnlyResult tiff_edit
            = create_missing_metadata(tiff_seeded, addition, &tiff_edited);
        ASSERT_TRUE(tiff_edit.ok())
            << metadata_create_only_status_name(tiff_edit.status);
        const auto tiff_read = read_transfer_source_snapshot_bytes(tiff_edited);
        ASSERT_EQ(tiff_read.status, TransferStatus::Ok);
        EXPECT_FALSE(tiff_read.snapshot.store
                         .find_all(make_exif_tag_key_view("exififd", 0x9003U))
                         .empty());
        EXPECT_FALSE(tiff_read.snapshot.store
                         .find_all(make_exif_tag_key_view("gpsifd", 2U))
                         .empty());
        EXPECT_EQ(text_value(tiff_read.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x010FU)),
                  "Example camera");
    }

    TEST(MetadataCreateOnly, RefusesDngWithoutChangingOutput)
    {
        container_test::TiffFixtureVariant variant;
        variant.dng       = true;
        const Bytes input = container_test::make_tiff_fixture(variant);
        const std::array<MetadataAssignment, 1U> fields = { {
            { "IFD0:Artist", "Do not rewrite a DNG" },
        } };
        Bytes output       = { std::byte { 0x33U }, std::byte { 0x44U } };
        const Bytes before = output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, fields, &output);
        EXPECT_FALSE(result.ok());
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::UnsafeCarrier);
        EXPECT_EQ(output, before);
    }

    TEST(MetadataCreateOnly, RefusesC2paCarrierWithoutChangingOutput)
    {
        const Bytes input                               = c2pa_jpeg_fixture();
        const std::array<MetadataAssignment, 1U> fields = { {
            { "IFD0:Artist", "Do not rewrite a C2PA file" },
        } };
        Bytes output       = { std::byte { 0x33U }, std::byte { 0x44U } };
        const Bytes before = output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, fields, &output);
        EXPECT_FALSE(result.ok());
        EXPECT_EQ(output, before);
    }

}  // namespace
}  // namespace openmeta
