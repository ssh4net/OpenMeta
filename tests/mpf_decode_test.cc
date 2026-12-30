// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/simple_meta.h"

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


    static void append_u16le(std::vector<std::byte>* out, uint16_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) });
    }


    static void append_u32le(std::vector<std::byte>* out, uint32_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 16) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 24) & 0xFF) });
    }


    static MetaKeyView exif_key(std::string_view ifd, uint16_t tag)
    {
        MetaKeyView key;
        key.kind              = MetaKeyKind::ExifTag;
        key.data.exif_tag.ifd = ifd;
        key.data.exif_tag.tag = tag;
        return key;
    }


    static std::vector<std::byte> make_mpf_tiff()
    {
        // Minimal MPF TIFF stream:
        // - MPFVersion (0xB000) ASCII "0100" (no terminator)
        // - NumberOfImages (0xB001) LONG 3
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        append_u16le(&tiff, 2);

        append_u16le(&tiff, 0xB000);
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 4);
        append_bytes(&tiff, "0100");

        append_u16le(&tiff, 0xB001);
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, 3);

        append_u32le(&tiff, 0);
        return tiff;
    }

}  // namespace

TEST(MpfDecode, SimpleMetaDecodesMpfBlocks)
{
    const std::vector<std::byte> mpf_tiff = make_mpf_tiff();

    std::vector<std::byte> jpg;
    jpg.push_back(std::byte { 0xFF });
    jpg.push_back(std::byte { 0xD8 });  // SOI

    std::vector<std::byte> seg_payload;
    append_bytes(&seg_payload, "MPF");
    seg_payload.push_back(std::byte { 0 });
    seg_payload.insert(seg_payload.end(), mpf_tiff.begin(), mpf_tiff.end());

    jpg.push_back(std::byte { 0xFF });
    jpg.push_back(std::byte { 0xE2 });  // APP2
    const uint16_t seg_len = static_cast<uint16_t>(seg_payload.size() + 2U);
    append_u16be(&jpg, seg_len);
    jpg.insert(jpg.end(), seg_payload.begin(), seg_payload.end());

    jpg.push_back(std::byte { 0xFF });
    jpg.push_back(std::byte { 0xD9 });  // EOI

    MetaStore store;
    std::array<ContainerBlockRef, 32> blocks {};
    std::array<ExifIfdRef, 32> ifds {};
    std::array<std::byte, 4096> payload {};
    std::array<uint32_t, 512> indices {};

    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;

    (void)simple_meta_read(jpg, store, blocks, ifds, payload, indices,
                           exif_options, payload_options);

    store.finalize();

    const std::span<const EntryId> ids = store.find_all(
        exif_key("mpf0", 0xB001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 3U);
}

namespace {

    // Build the expected MP index directly from each finished image layout.
    // The offsets are relative to the TIFF header after the MPF signature.
    static std::vector<std::byte> mpf_jpeg(bool little, bool app1_first,
                                           bool late_mpf,
                                           std::span<const std::byte> app1,
                                           bool broken = false)
    {
        std::vector<std::byte> image;
        append_u16be(&image, 0xFFD8U);
        const auto write_app1 = [&] {
            if (app1.empty())
                return;
            append_u16be(&image, 0xFFE1U);
            append_u16be(&image, static_cast<uint16_t>(app1.size() + 2U));
            image.insert(image.end(), app1.begin(), app1.end());
        };
        if (app1_first)
            write_app1();
        if (late_mpf) {
            append_u16be(&image, 0xFFDBU);
            append_u16be(&image, 2U);
        }
        append_u16be(&image, 0xFFE2U);
        constexpr uint16_t entries = 50U;
        append_u16be(&image, 6U + entries + 48U);
        append_bytes(&image, std::string_view("MPF\0", 4U));
        const size_t base = image.size();
        const auto put16  = little ? append_u16le : append_u16be;
        const auto put32  = [&](uint32_t value) {
            if (little)
                append_u32le(&image, value);
            else {
                append_u16be(&image, static_cast<uint16_t>(value >> 16U));
                append_u16be(&image, static_cast<uint16_t>(value));
            }
        };
        append_bytes(&image, little ? "II" : "MM");
        put16(&image, 42U);
        put32(8U);
        put16(&image, 3U);
        const auto field = [&](uint16_t tag, uint16_t type, uint32_t count) {
            put16(&image, tag);
            put16(&image, type);
            put32(count);
        };
        field(0xB000U, 7U, 4U);
        append_bytes(&image, "0100");
        field(0xB001U, 4U, 1U);
        put32(3U);
        field(0xB002U, 7U, 48U);
        put32(broken ? 8U : entries);
        put32(0U);
        const size_t table = image.size();
        image.resize(table + 48U);
        if (!app1_first)
            write_app1();
        append_u16be(&image, 0xFFDAU);
        append_u16be(&image, 2U);
        append_bytes(&image, "frame");
        append_u16be(&image, 0xFFD9U);
        const size_t primary = image.size();
        const auto add_image = [&](std::string_view sample) {
            image.push_back(std::byte { 0x00 });
            const size_t start = image.size();
            append_u16be(&image, 0xFFD8U);
            append_u16be(&image, 0xFFFEU);
            append_u16be(&image, static_cast<uint16_t>(sample.size() + 2U));
            append_bytes(&image, sample);
            append_u16be(&image, 0xFFD9U);
            return start;
        };
        const size_t preview = add_image("small");
        const size_t gain    = add_image("gainmap");
        const size_t end     = image.size();
        const auto entry     = [&](uint32_t attributes, size_t length,
                               size_t offset) {
            put32(attributes);
            put32(static_cast<uint32_t>(length));
            put32(static_cast<uint32_t>(offset));
            put16(&image, 0U);
            put16(&image, 0U);
        };
        entry(0x20030000U, primary, 0U);
        entry(0x00010001U, gain - 1U - preview, preview - base);
        entry(0U, end - gain, gain - base);
        std::copy_n(image.data() + end, 48U, image.data() + table);
        image.resize(end);
        return image;
    }

    TEST(MpfDecode, AddingOnlyXmpPreservesEveryIndexedImage)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#endif
        const MetadataAssignment fields[] = { { "XMP-dc:Title", "MP image" } };
        for (const bool little : { false, true }) {
            SCOPED_TRACE(little);
            for (const bool late : { false, true }) {
                SCOPED_TRACE(late);
                const auto input = mpf_jpeg(little, false, late, {});
                std::vector<std::byte> edited;
                const auto result = create_missing_metadata(input, fields,
                                                            &edited);
                ASSERT_TRUE(result.ok())
                    << metadata_create_only_status_name(result.status);
                ASSERT_EQ(result.created, 1U);

                // The first non-APP marker determines whether XMP precedes
                // the MP index. Rebuild the entire file using only the new
                // APP1 payload and the original fixture's image data.
                ASSERT_GT(edited.size(), input.size() + 4U);
                const size_t size = edited.size() - input.size();
                std::array<ContainerBlockRef, 4U> blocks {};
                const auto scan = scan_jpeg(edited, blocks);
                ASSERT_EQ(scan.status, ScanStatus::Ok);
                const auto found = std::find_if(
                    blocks.begin(), blocks.end(), [](const auto& block) {
                        return block.kind == ContainerBlockKind::Xmp;
                    });
                ASSERT_NE(found, blocks.end());
                ASSERT_EQ(found->outer_size, size);
                ASSERT_LE(found->outer_offset, edited.size() - size);
                const auto packet = std::span(edited).subspan(
                    static_cast<size_t>(found->outer_offset) + 4U, size - 4U);
                EXPECT_EQ(edited, mpf_jpeg(little, late, late, packet));
                std::vector<std::byte> replay;
                ASSERT_TRUE(
                    create_missing_metadata(edited, fields, &replay).ok());
                EXPECT_EQ(replay, edited);
            }
            const auto broken = mpf_jpeg(little, false, false, {}, true);
            std::vector<std::byte> out = { std::byte { 0x83 } };
            EXPECT_FALSE(create_missing_metadata(broken, fields, &out).ok());
            EXPECT_EQ(out, std::vector<std::byte> { std::byte { 0x83 } });
        }
    }

    TEST(MpfDecode, JpegEditsRebaseEveryIndexedImageAndRetainTrailer)
    {
        MetaStore source;
        Entry author;
        author.key   = make_exif_tag_key(source.arena(), "ifd0", 0x013BU);
        author.value = make_text(source.arena(), "Replacement artist",
                                 TextEncoding::Ascii);
        ASSERT_NE(source.add_entry(author), kInvalidEntryId);
        source.finalize();
        PrepareTransferRequest request;
        request.include_xmp_app1 = false;
        PreparedTransferBundle replacement;
        ASSERT_EQ(
            prepare_metadata_for_target(source, request, &replacement).status,
            TransferStatus::Ok);
        ASSERT_EQ(replacement.blocks.size(), 1U);
        PreparedTransferBundle removal;
        removal.remove_existing_exif = true;
        std::vector<std::byte> old;
        append_bytes(&old, std::string_view("Exif\0\0II", 8U));
        append_u16le(&old, 42U);
        append_u32le(&old, 8U);
        append_u16le(&old, 0U);
        append_u32le(&old, 0U);
        PreparedTransferBundle same_size = replacement;
        same_size.blocks.front().payload = old;
        for (const bool little : { false, true }) {
            for (const unsigned layout : { 0U, 1U, 2U, 3U }) {
                const bool exif_first = layout == 1U || layout == 2U;
                const bool late_mpf   = layout >= 2U;
                const auto input = mpf_jpeg(little, exif_first, late_mpf, old);
                for (const auto* bundle :
                     { &replacement, &removal, &same_size }) {
                    SCOPED_TRACE(little);
                    SCOPED_TRACE(layout);
                    SCOPED_TRACE(bundle->remove_existing_exif);
                    const auto expected = mpf_jpeg(
                        little, exif_first || late_mpf, late_mpf,
                        bundle != &removal
                            ? std::span(bundle->blocks.front().payload)
                            : std::span<std::byte> {});
                    const auto plan = plan_prepared_bundle_jpeg_edit(input,
                                                                     *bundle);
                    ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
                    ASSERT_EQ(plan.output_size, expected.size());
                    std::vector<std::byte> output;
                    ASSERT_EQ(apply_prepared_bundle_jpeg_edit(input, *bundle,
                                                              plan, &output)
                                  .status,
                              TransferStatus::Ok);
                    EXPECT_EQ(output, expected);
                    PreparedTransferPackagePlan package;
                    ASSERT_EQ(build_prepared_bundle_jpeg_package(input, *bundle,
                                                                 plan, &package)
                                  .status,
                              TransferStatus::Ok);
                    std::vector<std::byte> replay(expected.size());
                    SpanTransferByteWriter writer(replay);
                    ASSERT_EQ(write_prepared_transfer_package(input, *bundle,
                                                              package, writer)
                                  .status,
                              TransferStatus::Ok);
                    EXPECT_EQ(replay, expected);
                }
            }
            const auto invalid = mpf_jpeg(little, false, false, old, true);
            EXPECT_EQ(plan_prepared_bundle_jpeg_edit(invalid, removal).status,
                      TransferStatus::Malformed);
            const auto original = mpf_jpeg(little, false, false, old);
            auto missing_image  = original;
            missing_image.pop_back();
            EXPECT_EQ(
                plan_prepared_bundle_jpeg_edit(missing_image, removal).status,
                TransferStatus::Malformed);
            const auto stamp = plan_prepared_bundle_jpeg_edit(original,
                                                              removal);
            ASSERT_EQ(stamp.status, TransferStatus::Ok);
            std::vector<std::byte> output = { std::byte { 0x83 } };
            EXPECT_NE(apply_prepared_bundle_jpeg_edit(invalid, removal, stamp,
                                                      &output)
                          .status,
                      TransferStatus::Ok);
            EXPECT_EQ(output, std::vector<std::byte> { std::byte { 0x83 } });

            // A stripped copy may retain an unusable index. There are no
            // secondary bytes to relocate. The stale table must stay opaque.
            const auto without_trailer = [](std::vector<std::byte> bytes) {
                const std::array eoi = { std::byte { 0xff },
                                         std::byte { 0xd9 } };
                const auto it        = std::search(bytes.begin(), bytes.end(),
                                                   eoi.begin(), eoi.end());
                if (it != bytes.end())
                    bytes.erase(it + 2, bytes.end());
                return bytes;
            };
            const auto stripped = without_trailer(invalid);
            const auto plan = plan_prepared_bundle_jpeg_edit(stripped, removal);
            ASSERT_EQ(plan.status, TransferStatus::Ok);
            ASSERT_EQ(apply_prepared_bundle_jpeg_edit(stripped, removal, plan,
                                                      &output)
                          .status,
                      TransferStatus::Ok);
            constexpr size_t after_index = 2U + 4U + 4U + 50U + 48U;
            const size_t after_exif      = after_index + 4U + old.size();
            ASSERT_GE(stripped.size(), after_exif);
            ASSERT_GE(output.size(), after_index);
            EXPECT_TRUE(
                std::ranges::equal(std::span(output).first(after_index),
                                   std::span(stripped).first(after_index)));
            EXPECT_TRUE(
                std::ranges::equal(std::span(output).subspan(after_index),
                                   std::span(stripped).subspan(after_exif)));
        }
    }
}  // namespace
}  // namespace openmeta
