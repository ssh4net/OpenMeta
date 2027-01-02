// SPDX-License-Identifier: Apache-2.0

#include "jumbf_test_fixture.h"
#include "metadata_container_test_fixture.h"

#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_named_editing.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/validate.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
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

    static Bytes jpeg_with_jumbf(std::string_view label)
    {
        const auto jumd = jumbf_test::cbor_description(label);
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
            std::byte { 7U },  std::byte { 0U },  std::byte { 0U },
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
        const auto blank = container_test::make_jpeg_fixture();
        jpeg.insert(jpeg.end(), blank.bytes.begin() + 2, blank.bytes.end());
        return jpeg;
    }

    static Bytes little_endian_tiff_header()
    {
        return { std::byte { 'I' }, std::byte { 'I' }, std::byte { 42U },
                 std::byte { 0U },  std::byte { 8U },  std::byte { 0U },
                 std::byte { 0U },  std::byte { 0U } };
    }

    static Bytes
    jpeg_with_app1(std::span<const std::byte> signature,
                   std::span<const std::byte> data,
                   Bytes jpeg = container_test::make_jpeg_fixture().bytes)
    {
        Bytes app1            = { std::byte { 0xFFU }, std::byte { 0xE1U } };
        const uint16_t length = static_cast<uint16_t>(signature.size()
                                                      + data.size() + 2U);
        app1.push_back(static_cast<std::byte>(length >> 8U));
        app1.push_back(static_cast<std::byte>(length & 0xFFU));
        app1.insert(app1.end(), signature.begin(), signature.end());
        app1.insert(app1.end(), data.begin(), data.end());
        jpeg.insert(jpeg.begin() + 2, app1.begin(), app1.end());
        return jpeg;
    }

    static Bytes jpeg_with_exif(std::span<const std::byte> tiff)
    {
        return jpeg_with_app1(std::as_bytes(std::span("Exif\0\0", 6U)), tiff);
    }

    static Bytes jpeg_with_xmp(std::string_view packet)
    {
        return jpeg_with_app1(std::as_bytes(
                                  std::span("http://ns.adobe.com/xap/1.0/")),
                              std::as_bytes(std::span(packet)));
    }

    static bool contains_bytes(std::span<const std::byte> bytes,
                               std::string_view text)
    {
        const auto sought = std::as_bytes(std::span(text));
        return std::search(bytes.begin(), bytes.end(), sought.begin(),
                           sought.end())
               != bytes.end();
    }

    static Bytes jpeg_with_zero_denominator_rational()
    {
        Bytes tiff = little_endian_tiff_header();
        container_test::append_tiff_uint(&tiff, 2U, 1U, false);
        container_test::append_tiff_scalar_entry(&tiff, {}, 0x8769U, 4U, 26U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        container_test::append_tiff_uint(&tiff, 2U, 1U, false);
        container_test::append_tiff_entry(&tiff, {}, 0x829DU, 5U, 1U, {}, 44U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        container_test::append_tiff_uint(&tiff, 4U, 28U, false);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        return jpeg_with_exif(tiff);
    }

    static Bytes tiff_with_note(const char (&make)[6], uint32_t note_size)
    {
        Bytes tiff = little_endian_tiff_header();
        container_test::append_tiff_uint(&tiff, 2U, 2U, false);
        container_test::append_tiff_entry(&tiff, {}, 0x010FU, 2U, 6U, {}, 38U);
        container_test::append_tiff_scalar_entry(&tiff, {}, 0x8769U, 4U, 44U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        container_test::append_bytes(&tiff, std::as_bytes(std::span(make)));
        container_test::append_tiff_uint(&tiff, 2U, 1U, false);
        container_test::append_tiff_entry(&tiff, {}, 0x927CU, 7U, note_size, {},
                                          62U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        return tiff;
    }

    static Bytes jpeg_with_incomplete_maker_text()
    {
        // The outer TIFF and opaque note are complete. The vendor directory
        // refers to text that the camera did not include after the note.
        Bytes tiff           = tiff_with_note("SIGMA", 28U);
        const auto signature = std::as_bytes(std::span("SIGMA\0\0\0\0\1", 10U));
        tiff.insert(tiff.end(), signature.begin(), signature.end());
        container_test::append_tiff_uint(&tiff, 2U, 1U, false);
        container_test::append_tiff_entry(&tiff, {}, 0x0002U, 2U, 8U, {}, 90U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        return jpeg_with_exif(tiff);
    }

    static Bytes webp_with_canon_text()
    {
        Bytes tiff = tiff_with_note("Canon", 26U);
        container_test::append_tiff_uint(&tiff, 2U, 1U, false);
        container_test::append_tiff_entry(&tiff, {}, 0x0006U, 2U, 8U, {}, 80U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        container_test::append_bytes(&tiff,
                                     std::as_bytes(std::span("Body\0\0\0")));
        Bytes webp = container_test::make_webp_fixture();
        webp[20] |= std::byte { 8U };
        container_test::append_webp_chunk(&webp, fourcc('E', 'X', 'I', 'F'),
                                          tiff);
        const uint32_t size = static_cast<uint32_t>(webp.size() - 8U);
        for (uint32_t i = 0U; i < 4U; ++i)
            webp[4U + i] = static_cast<std::byte>((size >> (8U * i)) & 0xffU);
        return webp;
    }

    static Bytes jpeg_with_printim()
    {
        constexpr std::array<uint8_t, 22U> printim
            = { 'P', 'r', 'i', 'n', 't', 'I', 'M', 0U, '0', '3', '0',
                '0', 0U,  0U,  1U,  0U,  1U,  0U,  0U, 3U,  2U,  1U };
        const auto payload = std::as_bytes(std::span(printim));
        Bytes tiff         = little_endian_tiff_header();
        container_test::append_tiff_uint(&tiff, 2U, 1U, false);
        container_test::append_tiff_entry(&tiff, {}, 0xC4A5U, 7U,
                                          payload.size(), payload, 26U);
        container_test::append_tiff_uint(&tiff, 4U, 0U, false);
        tiff.insert(tiff.end(), payload.begin(), payload.end());
        return jpeg_with_exif(tiff);
    }

    static bool
    jpeg_without_single_xmp_matches(std::span<const std::byte> jpeg,
                                    std::span<const std::byte> original)
    {
        std::array<ContainerBlockRef, 8U> blocks {};
        const ScanResult scan = scan_jpeg(jpeg, blocks);
        if (scan.status != ScanStatus::Ok) {
            return false;
        }
        const ContainerBlockRef* xmp = nullptr;
        for (uint32_t index = 0U; index < scan.written; ++index) {
            const ContainerBlockRef& block = blocks[index];
            if (block.kind == ContainerBlockKind::Xmp
                || block.kind == ContainerBlockKind::XmpExtended) {
                if (xmp != nullptr) {
                    return false;
                }
                xmp = &block;
            }
        }
        if (xmp == nullptr || xmp->outer_offset > jpeg.size()
            || xmp->outer_size > jpeg.size() - xmp->outer_offset
            || jpeg.size() - xmp->outer_size != original.size()) {
            return false;
        }
        const size_t begin = static_cast<size_t>(xmp->outer_offset);
        const size_t end   = static_cast<size_t>(xmp->outer_offset
                                                 + xmp->outer_size);
        return std::ranges::equal(jpeg.first(begin), original.first(begin))
               && std::ranges::equal(jpeg.subspan(end),
                                     original.subspan(begin));
    }

    static MetaKeyView printim_key(std::string_view field)
    {
        MetaKeyView key;
        key.kind                     = MetaKeyKind::PrintImField;
        key.data.printim_field.field = field;
        return key;
    }

    static MetadataCreateOnlyResult create_xmp_and_replay(
        std::span<const std::byte> input, std::span<const std::byte> original,
        const MetadataAssignment& field, MetaKeyView key, Bytes* output)
    {
        const std::span<const MetadataAssignment> fields(&field, 1U);
        const MetadataCreateOnlyResult created
            = create_missing_metadata(input, fields, output);
        if (!created.ok()) {
            return created;
        }
        EXPECT_EQ(created.created, 1U);
        EXPECT_TRUE(jpeg_without_single_xmp_matches(*output, original));
        const auto read = read_transfer_source_snapshot_bytes(*output);
        EXPECT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(read.snapshot.store, key), field.value);
        Bytes replay;
        const MetadataCreateOnlyResult repeated
            = create_missing_metadata(*output, fields, &replay);
        EXPECT_TRUE(repeated.ok())
            << metadata_create_only_status_name(repeated.status);
        EXPECT_EQ(repeated.created, 0U);
        EXPECT_EQ(repeated.preserved, 1U);
        EXPECT_EQ(replay, *output);
        return created;
    }

    static Bytes without_comment(Bytes input)
    {
        const auto fixture = container_test::make_jpeg_fixture();
        const auto begin   = fixture.bytes.begin() + 2;
        const auto end     = fixture.bytes.begin()
                         + static_cast<std::ptrdiff_t>(fixture.scan_offset);
        const auto marker = std::search(input.begin(), input.end(), begin, end);
        if (marker != input.end())
            input.erase(marker, marker + (end - begin));
        return input;
    }

    TEST(MetadataCreateOnly, JpegCommentsProtectTheWholeSequence)
    {
        const MetadataAssignment fields[] = {
            { "JPEG:Comment", "one" },
            { "File:Comment", "two" },
        };
        Bytes markers;
        const auto made = create_metadata_text_frames(ContainerFormat::Jpeg,
                                                      fields, &markers);
        ASSERT_TRUE(made.ok());
        EXPECT_EQ(made.created, 2U);
        const Bytes expected {
            std::byte { 0xff }, std::byte { 0xfe }, std::byte { 0 },
            std::byte { 5 },    std::byte { 'o' },  std::byte { 'n' },
            std::byte { 'e' },  std::byte { 0xff }, std::byte { 0xfe },
            std::byte { 0 },    std::byte { 5 },    std::byte { 't' },
            std::byte { 'w' },  std::byte { 'o' },
        };
        EXPECT_EQ(markers, expected);
        const auto input = without_comment(
            container_test::make_jpeg_fixture().bytes);
        Bytes edited     = input;
        const auto added = create_missing_metadata(edited, fields, &edited);
        ASSERT_TRUE(added.ok())
            << metadata_create_only_status_name(added.status);
        EXPECT_EQ(added.created, 2U);
        Bytes wanted = input;
        wanted.insert(wanted.begin() + 2, markers.begin(), markers.end());
        EXPECT_EQ(edited, wanted);
        MetadataNamedOptions strict;
        strict.synchronize = true;
        const auto same    = create_missing_metadata(edited, fields, &edited,
                                                     strict);
        ASSERT_TRUE(same.ok());
        EXPECT_EQ(same.created, 0U);
        EXPECT_EQ(same.preserved, 2U);
        EXPECT_EQ(edited, wanted);
        const MetadataAssignment reversed[] = { fields[1], fields[0] };
        EXPECT_EQ(
            create_missing_metadata(edited, reversed, &edited, strict).status,
            MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(edited, wanted);

        Bytes late = input;
        late.insert(late.end() - 2, markers.begin(), markers.end());
        const auto kept = create_missing_metadata(late, reversed, &edited);
        ASSERT_TRUE(kept.ok());
        EXPECT_EQ(kept.created, 0U);
        EXPECT_EQ(kept.preserved, 2U);
        EXPECT_EQ(edited, late);
        const auto late_match = create_missing_metadata(late, fields, &edited,
                                                        strict);
        ASSERT_TRUE(late_match.ok());
        EXPECT_EQ(late_match.preserved, 2U);
        const MetadataAssignment also_artist[]
            = { fields[0], { "IFD0:Artist", "Author" } };
        const auto mixed = create_missing_metadata(late, also_artist, &edited);
        ASSERT_TRUE(mixed.ok());
        EXPECT_EQ(mixed.preserved, 2U);
        EXPECT_EQ(mixed.created, 1U);
        ASSERT_GE(edited.size(), late.size());
        EXPECT_TRUE(
            std::equal(late.begin() + 2, late.end(),
                       edited.end()
                           - static_cast<std::ptrdiff_t>(late.size() - 2U)));
        ASSERT_TRUE(create_missing_metadata(input, also_artist, &edited).ok());
        const auto read = read_transfer_source_snapshot_bytes(edited);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(read.snapshot.store, make_comment_key_view()),
                  "one");
        EXPECT_EQ(text_value(read.snapshot.store,
                             make_exif_tag_key_view("ifd0", 0x013BU)),
                  "Author");
    }

    TEST(MetadataCreateOnly, EmptyExistingCommentProtectsMaximumLengthRequest)
    {
        const std::string full(kMetadataJpegCommentMaxBytes, 'x');
        const MetadataAssignment fields[] = { { "JPEG:Comment", full } };
        Bytes frames;
        ASSERT_TRUE(
            create_metadata_text_frames(ContainerFormat::Jpeg, fields, &frames)
                .ok());
        ASSERT_EQ(frames.size(), full.size() + 4U);
        EXPECT_EQ(frames[2], std::byte { 0xff });
        EXPECT_EQ(frames[3], std::byte { 0xff });
        Bytes input = without_comment(
            container_test::make_jpeg_fixture().bytes);
        Bytes edited;
        ASSERT_TRUE(create_missing_metadata(input, fields, &edited).ok());
        input.insert(input.begin() + 2, frames.begin(), frames.end());
        EXPECT_EQ(edited, input);
        input.erase(input.begin() + 6,
                    input.begin() + 6
                        + static_cast<std::ptrdiff_t>(full.size()));
        input[4]          = std::byte { 0 };
        input[5]          = std::byte { 2 };
        const auto result = create_missing_metadata(input, fields, &edited);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 0U);
        EXPECT_EQ(result.preserved, 1U);
        EXPECT_EQ(edited, input);
        MetadataNamedOptions strict;
        strict.synchronize = true;
        EXPECT_EQ(create_missing_metadata(input, fields, &edited, strict).status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(edited, input);
    }

    TEST(MetadataCreateOnly, CommentOnlyKeepsUnrelatedCameraBytes)
    {
        const auto source = without_comment(
            jpeg_with_zero_denominator_rational());
        const MetadataAssignment field[] = { { "JPEG:Comment", "keep" } };
        Bytes edited;
        const auto result = create_missing_metadata(source, field, &edited);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 1U);
        EXPECT_EQ(without_comment(edited), source);
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
        const MetadataAssignment both[] = { field[0],
                                            { "XMP-dc:Title", "Source" } };
        const auto added = create_missing_metadata(source, both, &edited);
        ASSERT_TRUE(added.ok());
        EXPECT_EQ(added.created, 2U);
        EXPECT_TRUE(
            jpeg_without_single_xmp_matches(without_comment(edited), source));
#endif
    }

    TEST(MetadataCreateOnly, NativeTextCannotPublishTheWrongCarrier)
    {
        const auto jpeg = container_test::make_jpeg_fixture().bytes;
        const auto tiff = container_test::make_tiff_fixture({});
        const MetadataAssignment both[] = { { "JPEG:Comment", "comment" },
                                            { "PNG:Title", "text" } };
        const Bytes before              = { std::byte { 0x55 } };
        Bytes output                    = before;
        for (const auto format :
             { ContainerFormat::Jpeg, ContainerFormat::Png }) {
            EXPECT_EQ(create_metadata_text_frames(format, both, &output).status,
                      MetadataCreateOnlyStatus::IncompatibleMetadata);
            EXPECT_EQ(output, before);
        }
        EXPECT_EQ(create_metadata_text_frames(ContainerFormat::Tiff, both,
                                              &output)
                      .status,
                  MetadataCreateOnlyStatus::UnsupportedFormat);
        EXPECT_EQ(create_missing_metadata(jpeg, both, &output).status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        const auto comment = std::span(both).first(1U);
        EXPECT_EQ(create_missing_metadata(tiff, comment, &output).status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(create_missing_metadata(jpeg_with_jumbf("c2pa"), comment,
                                          &output)
                      .status,
                  MetadataCreateOnlyStatus::UnsafeCarrier);
        const auto truncated = std::span(jpeg).first(jpeg.size() - 2U);
        EXPECT_FALSE(create_missing_metadata(truncated, comment, &output).ok());
        EXPECT_EQ(output, before);
    }

    TEST(MetadataCreateOnly, KeepsPrivateWebpTextInPlaceDuringIfd0Addition)
    {
        const Bytes input = webp_with_canon_text();
        ReadTransferSourceSnapshotOptions inspect;
        inspect.decode_makernote      = true;
        inspect.preserve_raw_carriers = true;
        const auto before = read_transfer_source_snapshot_bytes(input, inspect);
        ASSERT_EQ(before.status, TransferStatus::Ok);
        const auto& store      = before.snapshot.store;
        const auto private_key = make_exif_tag_key_view("mk_canon0", 0x0006U);
        const auto fields      = store.find_all(private_key);
        ASSERT_EQ(fields.size(), 1U);
        const auto checked = validate_entry(store, fields.front());
        ASSERT_EQ(checked.error_count, 1U);
        ASSERT_EQ(checked.issues.size(), 1U);
        EXPECT_EQ(checked.issues.front().code,
                  MetadataValidationIssueCode::InvalidWireType);
        const MetadataAssignment copyright[] = { { "IFD0:Copyright", "Owner" } };
        Bytes output;
        const auto added = create_missing_metadata(input, copyright, &output);
        ASSERT_TRUE(added.ok())
            << metadata_create_only_status_name(added.status);
        EXPECT_EQ(added.created, 1U);
        const auto after = read_transfer_source_snapshot_bytes(output, inspect);
        ASSERT_EQ(after.status, TransferStatus::Ok);
        const auto& updated = after.snapshot.store;
        EXPECT_EQ(text_value(updated, make_exif_tag_key_view("ifd0", 0x8298U)),
                  "Owner");
        ASSERT_EQ(updated.find_all(private_key).size(), 1U);
        const auto note = make_exif_tag_key_view("exififd", 0x927CU);
        ASSERT_EQ(store.find_all(note).size(), 1U);
        ASSERT_EQ(updated.find_all(note).size(), 1U);
        const auto& old_note = store.entry(store.find_all(note).front());
        const auto& new_note = updated.entry(updated.find_all(note).front());
        ASSERT_EQ(old_note.origin.maker_note_offset, 62U);
        EXPECT_EQ(old_note.origin.maker_note_offset,
                  new_note.origin.maker_note_offset);
        const auto a = store.arena().span(old_note.value.data.span);
        const auto b = updated.arena().span(new_note.value.data.span);
        ASSERT_EQ(a.size(), 26U);
        EXPECT_TRUE(std::equal(a.begin(), a.end(), b.begin(), b.end()));
        Bytes again;
        const auto replay = create_missing_metadata(output, copyright, &again);
        ASSERT_TRUE(replay.ok());
        EXPECT_EQ(replay.preserved, 1U);
        EXPECT_EQ(again, output);
        const MetadataAssignment other[] = { { "ExifIFD:ISO", "320" } };
        EXPECT_FALSE(create_missing_metadata(input, other, &again).ok());
        EXPECT_EQ(again, output);
    }

    TEST(MetadataCreateOnly, ChangesJpegTextWithoutInterpretingMakerFields)
    {
        const Bytes input = jpeg_with_incomplete_maker_text();
        ReadTransferSourceSnapshotOptions inspect;
        inspect.decode_makernote = true;
        ASSERT_EQ(read_transfer_source_snapshot_bytes(input, inspect)
                      .read.exif.status,
                  ExifDecodeStatus::Malformed);
        ASSERT_EQ(read_transfer_source_snapshot_bytes(input).status,
                  TransferStatus::Ok);
        const MetadataAssignment comment[]
            = { { "JPEG:Comment", "Keep existing" } };
        Bytes output;
        const auto kept = create_missing_metadata(input, comment, &output);
        ASSERT_TRUE(kept.ok()) << metadata_create_only_status_name(kept.status);
        EXPECT_EQ(kept.preserved, 1U);
        EXPECT_EQ(output, input);

        using Mode                        = MetadataNamedEditMode;
        const MetadataAssignment artist[] = { { "IFD0:Artist", "" } };
        const auto failed = edit_named_metadata(input, Mode::Remove, artist,
                                                &output);
        EXPECT_EQ(failed.status, MetadataNamedEditStatus::InputReadFailed);
        EXPECT_EQ(output, input);
        const MetadataAssignment mixed[]
            = { { "IFD0:Artist", "Lee" }, { "JPEG:Comment", "Keep existing" } };
        EXPECT_EQ(create_missing_metadata(input, mixed, &output).status,
                  MetadataCreateOnlyStatus::InputReadFailed);
        EXPECT_EQ(output, input);

        const Bytes broken = jpeg_with_exif(little_endian_tiff_header());
        EXPECT_EQ(create_missing_metadata(broken, comment, &output).status,
                  MetadataCreateOnlyStatus::InputReadFailed);
        EXPECT_EQ(output, input);
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
        MetadataNamedOptions sync;
        sync.synchronize                   = true;
        const MetadataAssignment creator[] = { { "XMP-dc:Creator", "Lee" } };
        EXPECT_EQ(create_missing_metadata(input, creator, &output, sync).status,
                  MetadataCreateOnlyStatus::InputReadFailed);
        const MetadataAssignment drop[] = { { "XMP-dc:Creator", "" } };
        EXPECT_EQ(edit_named_metadata(input, Mode::Remove, drop, &output, sync)
                      .status,
                  MetadataNamedEditStatus::InputReadFailed);
        EXPECT_EQ(output, input);
        const MetadataAssignment rating { "XMP-xmp:Rating", "3" };
        ASSERT_TRUE(
            create_xmp_and_replay(input, input, rating,
                                  make_xmp_property_key_view(
                                      "http://ns.adobe.com/xap/1.0/", "Rating"),
                                  &output)
                .ok());
        const MetadataAssignment replace[] = { { "XMP-xmp:Rating", "4" } };
        ASSERT_TRUE(
            edit_named_metadata(output, Mode::Replace, replace, &output).ok());
        EXPECT_TRUE(jpeg_without_single_xmp_matches(output, input));
        const MetadataAssignment remove[] = { { "XMP-xmp:Rating", "" } };
        ASSERT_TRUE(
            edit_named_metadata(output, Mode::Remove, remove, &output).ok());
        EXPECT_EQ(output, input);
#endif
    }

    TEST(MetadataCreateOnly, PopulatesOnlyProvenVacantJpegPackets)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        constexpr std::string_view blank
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
              "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/>"
              "</x:xmpmeta>";
        constexpr std::string_view wrapped
            = "<?xpacket begin='\xEF\xBB\xBF' id='W5M0MpCehiHzreSzNTczkc9d'?>"
              "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
              "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
              "<r:Description r:about=''/></r:RDF></x:xmpmeta>"
              "  \n  <?xpacket end='w'?>";
        const auto original = container_test::make_jpeg_fixture().bytes;
        const MetadataAssignment rating { "XMP-xmp:Rating", "3" };
        const auto key
            = make_xmp_property_key_view("http://ns.adobe.com/xap/1.0/",
                                         "Rating");
        Bytes output;
        for (const auto packet : { blank, wrapped }) {
            const auto source = jpeg_with_xmp(packet);
            const auto result = create_xmp_and_replay(source, original, rating,
                                                      key, &output);
            ASSERT_TRUE(result.ok())
                << metadata_create_only_status_name(result.status);
            const MetadataAssignment remove[] = { { "XMP-xmp:Rating", "" } };
            ASSERT_TRUE(edit_named_metadata(output,
                                            MetadataNamedEditMode::Remove,
                                            remove, &output)
                            .ok());
            EXPECT_EQ(output, original);
        }

        const auto signature = std::as_bytes(
            std::span("http://ns.adobe.com/xap/1.0/"));
        const auto two     = jpeg_with_app1(signature,
                                            std::as_bytes(std::span(blank)),
                                            jpeg_with_xmp(wrapped));
        const auto comment = jpeg_with_xmp(
            "<!-- keep -->"
            "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/>");
        const auto bare = jpeg_with_app1({}, std::as_bytes(std::span(wrapped)));
        const auto fields = std::span(&rating, 1U);
        for (const auto* source : { &two, &comment, &bare }) {
            EXPECT_FALSE(
                create_missing_metadata(*source, fields, &output).ok());
            EXPECT_EQ(output, original);
        }
    }

    TEST(MetadataCreateOnly,
         SameImageJpegNamedEditsKeepUnselectedStandardPacketClaims)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        // Single-component frame, 640 by 300. A mismatch with the
        // existing panorama claims must not lead to a metadata rewrite.
        auto fixture     = container_test::make_jpeg_fixture();
        const auto frame = std::as_bytes(
            std::span("\xff\xc0\x00\x0b\x08\x01\x2c\x02\x80\x01\x01\x11\x00",
                      13U));
        fixture.bytes.insert(fixture.bytes.begin()
                                 + static_cast<std::ptrdiff_t>(
                                     fixture.scan_offset),
                             frame.begin(), frame.end());
        // Keep the triggers separate. No one claim should be needed to
        // prevent another from being renamed or converted to a list.
        constexpr std::array<std::string_view, 3U> claims {
            "<r:Description xmlns:e='http://ns.adobe.com/exif/1.0/'"
            " e:FocalLengthIn35mmFormat='35'><e:PixelXDimension>4096"
            "</e:PixelXDimension></r:Description>",
            "<r:Description xmlns:e='http://ns.adobe.com/exif/1.0/'"
            " e:ISOSpeedRatings='200'/>",
            "<r:Description xmlns:p='http://ns.google.com/photos/1.0/panorama/'"
            " xmlns:c='http://ns.google.com/photos/1.0/camera/'"
            " p:FullPanoWidthPixels='12000' p:CroppedAreaImageWidthPixels='11000'>"
            "<c:MicroVideoOffset>999999</c:MicroVideoOffset></r:Description>",
        };
        for (const auto claim : claims) {
            SCOPED_TRACE(claim);
            std::string packet
                = "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>";
            packet += claim;
            packet += "</r:RDF>";
            const auto input = jpeg_with_app1(
                std::as_bytes(std::span("http://ns.adobe.com/xap/1.0/")),
                std::as_bytes(std::span(packet)), fixture.bytes);
            const MetadataAssignment label { "XMP-xmp:Label", "original" };
            Bytes edited;
            const MetadataCreateOnlyResult created
                = create_missing_metadata(input, std::span(&label, 1U),
                                          &edited);
            ASSERT_TRUE(created.ok())
                << metadata_create_only_status_name(created.status);
            EXPECT_EQ(created.created, 1U);
            EXPECT_TRUE(contains_bytes(edited, claim));
            auto read = read_transfer_source_snapshot_bytes(edited);
            ASSERT_EQ(read.status, TransferStatus::Ok);
            EXPECT_EQ(text_value(read.snapshot.store,
                                 make_xmp_property_key_view(
                                     "http://ns.adobe.com/xap/1.0/", "Label")),
                      "original");

            Bytes replay;
            const MetadataCreateOnlyResult repeated
                = create_missing_metadata(edited, std::span(&label, 1U),
                                          &replay);
            ASSERT_TRUE(repeated.ok())
                << metadata_create_only_status_name(repeated.status);
            EXPECT_EQ(repeated.created, 0U);
            EXPECT_EQ(replay, edited);

            const MetadataAssignment replace { "XMP-xmp:Label", "replacement" };
            const MetadataNamedEditResult replaced
                = edit_named_metadata(edited, MetadataNamedEditMode::Replace,
                                      std::span(&replace, 1U), &edited);
            ASSERT_TRUE(replaced.ok())
                << metadata_named_edit_status_name(replaced.status);
            read = read_transfer_source_snapshot_bytes(edited);
            ASSERT_EQ(read.status, TransferStatus::Ok);
            EXPECT_EQ(text_value(read.snapshot.store,
                                 make_xmp_property_key_view(
                                     "http://ns.adobe.com/xap/1.0/", "Label")),
                      "replacement");
            EXPECT_TRUE(contains_bytes(edited, claim));

            const MetadataAssignment remove { "XMP-xmp:Label", "" };
            const MetadataNamedEditResult removed
                = edit_named_metadata(edited, MetadataNamedEditMode::Remove,
                                      std::span(&remove, 1U), &edited);
            ASSERT_TRUE(removed.ok())
                << metadata_named_edit_status_name(removed.status);
            EXPECT_EQ(edited, input);
        }
    }

    TEST(MetadataCreateOnly,
         RefusesAmbiguousAndOversizedStandardJpegPacketEdits)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const MetadataAssignment rating { "XMP-xmp:Rating", "4" };
        const Bytes sentinel { std::byte { 0xA5U }, std::byte { 0x5AU } };
        const std::string begin
            = "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'"
              " xmlns:t='http://ns.adobe.com/tiff/1.0/'"
              " xmlns:x='http://ns.adobe.com/xap/1.0/'"
              " xmlns:n='http://ns.adobe.com/xmp/note/'>";
        const std::array<std::string, 4U> refused_packets {
            "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?>" + begin
                + "<r:Description t:Compression='1'/></r:RDF><?xpacket end='r'?>",
            begin
                + "<r:Description><x:Label>same</x:Label><x:Label>same</x:Label>"
                  "</r:Description></r:RDF>",
            begin
                + "<r:Description t:Compression='1'"
                  " n:HasExtendedXMP='0123456789ABCDEF0123456789ABCDEF'/></r:RDF>",
            begin
                + "<r:Description r:about='urn:one' t:Compression='1'/>"
                  "<r:Description r:about='urn:two' x:CreatorTool='two'/></r:RDF>",
        };
        for (const auto& packet : refused_packets) {
            SCOPED_TRACE(packet);
            Bytes output       = sentinel;
            const auto refused = create_missing_metadata(jpeg_with_xmp(packet),
                                                         std::span(&rating, 1U),
                                                         &output);
            EXPECT_FALSE(refused.ok());
            EXPECT_EQ(output, sentinel);
        }

        // A full standard APP1 packet must not silently gain an extension.
        std::string full = begin
                           + "<r:Description t:Compression='1' x:Label='old'/>";
        constexpr std::string_view suffix = "</r:RDF>";
        full.resize(65502U - suffix.size(), ' ');
        full += suffix;
        const auto input = jpeg_with_xmp(full);
        const auto read  = read_transfer_source_snapshot_bytes(input);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        ASSERT_EQ(read.read.xmp.status, XmpDecodeStatus::Ok);
        const MetadataAssignment replace { "XMP-xmp:Label", "a longer label" };
        Bytes output = sentinel;
        const auto result
            = edit_named_metadata(input, MetadataNamedEditMode::Replace,
                                  std::span(&replace, 1U), &output);
        EXPECT_FALSE(result.ok());
        EXPECT_EQ(result.transfer_status, TransferStatus::LimitExceeded);
        EXPECT_EQ(output, sentinel);
    }

    TEST(MetadataCreateOnly, RefusesToDiscardDescriptionIds)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const MetadataAssignment add[]     = { { "XMP-xmp:Label", "Keep" } };
        const MetadataAssignment rating[]  = { { "XMP-xmp:Rating", "4" } };
        const MetadataAssignment comment[] = { { "JPEG:Comment", "Proof" } };
        for (const std::string_view id :
             { "ID='urn:old:tag'", "r:ID='first'", "r:nodeID='next'",
               "custom:ID='allowed'" }) {
            SCOPED_TRACE(id);
            std::string packet
                = "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'"
                  " xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmlns:custom='urn:studio'>"
                  "<r:Description xmp:Rating='3'/><r:Description ";
            packet.append(id);
            packet += " xmp:CreatorTool='Camera   '/></r:RDF>";
            const Bytes input = jpeg_with_xmp(packet);
            Bytes output;
            const auto replay = create_missing_metadata(input, rating, &output);
            ASSERT_TRUE(replay.ok());
            EXPECT_EQ(replay.preserved, 1U);
            EXPECT_EQ(output, input);
            const auto created = create_missing_metadata(input, add, &output);
            if (id.starts_with("custom:")) {
                EXPECT_TRUE(created.ok());
                continue;
            }
            EXPECT_EQ(created.status, MetadataCreateOnlyStatus::UnsafeCarrier);
            EXPECT_EQ(output, input);
            const auto replaced
                = edit_named_metadata(input, MetadataNamedEditMode::Replace,
                                      rating, &output);
            EXPECT_EQ(replaced.status, MetadataNamedEditStatus::UnsafeCarrier);
            EXPECT_EQ(output, input);
            ASSERT_TRUE(create_missing_metadata(input, comment, &output).ok());
            const auto bytes = std::as_bytes(std::span(packet));
            EXPECT_NE(std::search(output.begin(), output.end(), bytes.begin(),
                                  bytes.end()),
                      output.end());
        }
    }

    TEST(MetadataCreateOnly, AddsLocalizedXmpBesideDecodedInvalidExif)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const Bytes input = jpeg_with_zero_denominator_rational();
        const auto source = read_transfer_source_snapshot_bytes(input);
        ASSERT_EQ(source.status, TransferStatus::Ok);
        ASSERT_EQ(source.read.exif.status, ExifDecodeStatus::Ok);
        const auto ids = source.snapshot.store.find_all(
            make_exif_tag_key_view("exififd", 0x829DU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& rational = source.snapshot.store.entry(ids.front());
        ASSERT_EQ(rational.value.kind, MetaValueKind::Scalar);
        ASSERT_EQ(rational.value.elem_type, MetaElementType::URational);
        EXPECT_EQ(rational.value.data.ur.denom, 0U);
        EXPECT_EQ(rational.origin.wire_type.code, 5U);
        EXPECT_FALSE(any(rational.flags,
                         EntryFlags::Unreadable | EntryFlags::Truncated));

        const MetadataAssignment localized = { "XMP-xmpRights:UsageTerms-fr",
                                               "Droits pour la photo" };
        const MetaKeyView rights
            = make_xmp_property_key_view("http://ns.adobe.com/xap/1.0/rights/",
                                         "UsageTerms[@xml:lang=fr]");
        Bytes with_localized;
        ASSERT_TRUE(create_xmp_and_replay(input, input, localized, rights,
                                          &with_localized)
                        .ok());

        const MetadataAssignment title = { "XMP-dc:Title", "Second XMP field" };
        Bytes with_both;
        ASSERT_TRUE(
            create_xmp_and_replay(
                with_localized, input, title,
                make_xmp_property_key_view("http://purl.org/dc/elements/1.1/",
                                           "title[@xml:lang=x-default]"),
                &with_both)
                .ok());
        const auto read = read_transfer_source_snapshot_bytes(with_both);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(text_value(read.snapshot.store, rights),
                  "Droits pour la photo");

        const std::array<MetadataAssignment, 2U> mixed = { {
            { "IFD0:Make", "Must not be authored" },
            { "XMP-dc:Description", "Mixed request" },
        } };
        const Bytes sentinel { std::byte { 0xA5U }, std::byte { 0x5AU } };
        Bytes refused = sentinel;
        EXPECT_FALSE(create_missing_metadata(input, mixed, &refused).ok());
        EXPECT_EQ(refused, sentinel);
    }

    TEST(MetadataCreateOnly, AddsXmpBesideDecodedPrintImAndReplaysExactly)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const Bytes input = jpeg_with_printim();
        const auto source = read_transfer_source_snapshot_bytes(input);
        ASSERT_EQ(source.status, TransferStatus::Ok);
        ASSERT_EQ(source.read.exif.status, ExifDecodeStatus::Ok);
        ASSERT_EQ(text_value(source.snapshot.store, printim_key("version")),
                  "0300");
        const auto values = source.snapshot.store.find_all(
            printim_key("0x0001"));
        ASSERT_EQ(values.size(), 1U);
        const auto& value = source.snapshot.store.entry(values.front()).value;
        ASSERT_EQ(value.kind, MetaValueKind::Scalar);
        ASSERT_EQ(value.elem_type, MetaElementType::U32);
        EXPECT_EQ(value.data.u64, 0x01020300U);

        const MetadataAssignment localized = { "XMP-xmpRights:UsageTerms-ja",
                                               "Hikari" };
        Bytes output;
        ASSERT_TRUE(
            create_xmp_and_replay(input, input, localized,
                                  make_xmp_property_key_view(
                                      "http://ns.adobe.com/xap/1.0/rights/",
                                      "UsageTerms[@xml:lang=ja]"),
                                  &output)
                .ok());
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

    TEST(MetadataCreateOnly, KeepsVendorApp11BytesWhenAddingExifAndXmp)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const auto input   = jpeg_with_jumbf("vendor");
        const auto segment = std::span<const std::byte>(input).subspan(
            2U,
            input.size() - container_test::make_jpeg_fixture().bytes.size());
        const MetadataAssignment fields[] = { { "XMP-dc:Title", "Photo" },
                                              { "IFD0:Artist", "Author" } };
        for (size_t count : { 1U, 2U }) {
            Bytes output;
            const auto made
                = create_missing_metadata(input, std::span(fields).first(count),
                                          &output);
            ASSERT_TRUE(made.ok())
                << metadata_create_only_status_name(made.status);
            EXPECT_EQ(made.created, count);
            const auto match = std::search(output.begin(), output.end(),
                                           segment.begin(), segment.end());
            ASSERT_NE(match, output.end());
            EXPECT_EQ(std::search(match + 1, output.end(), segment.begin(),
                                  segment.end()),
                      output.end());
        }
    }

    TEST(MetadataCreateOnly, RefusesC2paCarrierWithoutChangingOutput)
    {
        const Bytes input = jpeg_with_jumbf("c2pa");
        const std::array<MetadataAssignment, 1U> fields = { {
            { "IFD0:Artist", "Do not rewrite a C2PA file" },
        } };
        Bytes output       = { std::byte { 0x33U }, std::byte { 0x44U } };
        const Bytes before = output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, fields, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::UnsafeCarrier);
        EXPECT_EQ(output, before);
        const MetadataAssignment xmp[] = { { "XMP-dc:Title", "Blocked" } };
        EXPECT_EQ(create_missing_metadata(input, xmp, &output).status,
                  MetadataCreateOnlyStatus::UnsafeCarrier);
        EXPECT_EQ(output, before);
    }

}  // namespace
}  // namespace openmeta
