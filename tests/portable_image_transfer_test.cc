// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <string_view>

namespace openmeta {
namespace {

    static std::string_view
    packet_view(std::span<const std::byte> packet) noexcept
    {
        return { reinterpret_cast<const char*>(packet.data()), packet.size() };
    }

    TEST(PortableImageTransfer, DerivesSidecarRasterAndRefusesWrongClaims)
    {
        TransferSourceSnapshot source;
        Entry field;
        field.origin.block = source.store.add_block(BlockInfo {});
        field.key   = make_exif_tag_key(source.store.arena(), "ifd0", 0x010EU);
        field.value = make_text(source.store.arena(), "Trail",
                                TextEncoding::Ascii);
        ASSERT_NE(source.store.add_entry(field), kInvalidEntryId);
        field.key   = make_exif_tag_key(source.store.arena(), "ifd0", 0x0100U);
        field.value = make_u32(4800U);
        ASSERT_NE(source.store.add_entry(field), kInvalidEntryId);
        field.key   = make_exif_tag_key(source.store.arena(), "ifd0", 0x0103U);
        field.value = make_u16(7U);
        ASSERT_NE(source.store.add_entry(field), kInvalidEntryId);
        source.store.finalize();

        const std::string_view pgm = "P5\n# 8-bit raster\n2 1\n255\n\x20\xff";
        const auto bytes           = std::as_bytes(std::span(pgm));
        ExecutePreparedTransferSnapshotOptions options;
        options.prepare.target_format = TransferTargetFormat::Netpbm;
        options.xmp_writeback_mode    = XmpWritebackMode::SidecarOnly;
        options.execute.edit_apply    = true;
        const auto output = execute_prepared_transfer_snapshot(source, bytes,
                                                               options);
        ASSERT_EQ(output.execute.edit_apply.status, TransferStatus::Ok)
            << output.execute.edit_plan_message;
        ASSERT_EQ(output.xmp_sidecar_status, TransferStatus::Ok);
        EXPECT_TRUE(output.execute.edited_output.empty());
        const auto xml = packet_view(output.xmp_sidecar_output);
        EXPECT_NE(xml.find("<tiff:ImageWidth>2</tiff:ImageWidth>"),
                  std::string_view::npos)
            << xml;
        EXPECT_NE(xml.find("Trail"), std::string_view::npos);
        EXPECT_EQ(xml.find("4800"), std::string_view::npos);
        EXPECT_EQ(xml.find("Compression"), std::string_view::npos);
        EXPECT_TRUE(output.prepared.bundle.blocks.empty());

        options.prepare.target_image_spec.has_dimensions = true;
        options.prepare.target_image_spec.width          = 3U;
        options.prepare.target_image_spec.height         = 1U;
        const auto refused = execute_prepared_transfer_snapshot(source, bytes,
                                                                options);
        EXPECT_EQ(refused.execute.edit_plan_status,
                  TransferStatus::InvalidArgument);
        EXPECT_TRUE(refused.xmp_sidecar_output.empty());
    }

    TEST(PortableImageTransfer, FiltersPrivacyAliasesWithoutLosingOtherFields)
    {
        MetaStore store;
        Entry e;
        e.origin.block = store.add_block(BlockInfo {});
        e.key          = make_exif_tag_key(store.arena(), "ifd0", 0x013BU);
        e.value        = make_text(store.arena(), "Private artist",
                                   TextEncoding::Ascii);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_iptc_dataset_key(2U, 80U);
        e.value = make_text(store.arena(), "Private byline",
                            TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_iptc_dataset_key(2U, 25U);
        e.value = make_text(store.arena(), "Keep keyword", TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_xmp_property_key(store.arena(),
                                        "http://ns.adobe.com/exif/1.0/",
                                        "GPSLatitude");
        e.value = make_text(store.arena(), "34,15N", TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_xmp_property_key(store.arena(),
                                        "http://purl.org/dc/elements/1.1/",
                                        "creator[1]");
        e.value = make_text(store.arena(), "Private XMP creator",
                            TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.origin.wire_type = { WireFamily::Other, 9U };
        e.key   = make_exr_attribute_key(store.arena(), 0U, "latitude");
        e.value = make_f32_bits(std::bit_cast<uint32_t>(34.25F));
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exr_attribute_key(store.arena(), 0U, "longitude");
        e.value = make_f32_bits(std::bit_cast<uint32_t>(-118.5F));
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.origin.wire_type.code = 20U;
        e.key   = make_exr_attribute_key(store.arena(), 0U, "owner");
        e.value = make_text(store.arena(), "Private EXR owner",
                            TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        const std::string_view skipped
            = "Private opaque TIFF XMP, IIM or Photoshop block";
        e.origin.wire_type  = { WireFamily::Tiff, 7U };
        e.origin.wire_count = static_cast<uint32_t>(skipped.size());
        for (uint16_t tag :
             { uint16_t { 700U }, uint16_t { 33723U }, uint16_t { 34377U } }) {
            e.key   = make_exif_tag_key(store.arena(), "ifd0", tag);
            e.value = make_bytes(store.arena(),
                                 std::as_bytes(std::span(skipped)));
            ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        }
        store.finalize();

        for (TransferTargetFormat format :
             { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff,
               TransferTargetFormat::Psd, TransferTargetFormat::Png,
               TransferTargetFormat::Webp, TransferTargetFormat::Jp2,
               TransferTargetFormat::Jxl, TransferTargetFormat::Heif,
               TransferTargetFormat::Avif, TransferTargetFormat::Bmp,
               TransferTargetFormat::Netpbm }) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            PrepareTransferRequest request;
            request.target_format  = format;
            request.profile.safety = TransferSafetyMode::RenderedImage;
            request.omit_gps       = true;
            request.omit_personal  = true;
            PreparedTransferBundle bundle;
            const auto prepared = prepare_metadata_for_target(store, request,
                                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
            const auto xml = packet_view(bundle.generated_xmp_sidecar);
            EXPECT_NE(xml.find("Keep keyword"), std::string_view::npos);
            EXPECT_EQ(xml.find("Private"), std::string_view::npos);
            EXPECT_EQ(xml.find("GPS"), std::string_view::npos);
            for (const auto& block : bundle.blocks) {
                EXPECT_EQ(packet_view(block.payload).find("Private"),
                          std::string_view::npos);
            }
        }
    }

}  // namespace
}  // namespace openmeta
