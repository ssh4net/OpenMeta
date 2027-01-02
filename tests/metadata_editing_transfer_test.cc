// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/exif_tiff_decode.h"
#include "openmeta/meta_edit.h"
#include "openmeta/metadata_creation.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_named.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    struct TransferTargetCase final {
        TransferTargetFormat format;
        const char* name;
    };

    static MetaStore make_edited_store()
    {
        const std::array fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                        "Before"),
            make_metadata_creation_text(MetadataCreationFieldKind::Creator,
                                        "Alice"),
            make_metadata_creation_text(MetadataCreationFieldKind::Creator,
                                        "Bob"),
            make_metadata_creation_text(MetadataCreationFieldKind::Keyword,
                                        "night"),
            make_metadata_creation_text(MetadataCreationFieldKind::CameraMake,
                                        "Vendor Before"),
        };
        MetadataCreationRequest creation_request;
        creation_request.fields = fields;
        MetaStore source;
        EXPECT_EQ(create_metadata(creation_request, &source).status,
                  MetadataCreationStatus::Ok);

        const std::array operations = {
            make_metadata_edit_set(
                make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                            "After")),
            make_metadata_edit_set(
                make_metadata_creation_text(MetadataCreationFieldKind::Creator,
                                            "Carol"),
                1U),
            make_metadata_edit_add(
                make_metadata_creation_text(MetadataCreationFieldKind::Keyword,
                                            "city")),
            make_metadata_edit_remove(MetadataCreationFieldKind::Creator, 0U),
            make_metadata_edit_set(make_metadata_creation_text(
                MetadataCreationFieldKind::CameraMake, "Vendor After")),
        };
        MetadataEditingRequest editing_request;
        editing_request.operations = operations;
        MetaStore edited;
        EXPECT_EQ(edit_metadata(source, editing_request, &edited).status,
                  MetadataEditingStatus::Ok);
        return edited;
    }

    static bool bundle_contains_text(const PreparedTransferBundle& bundle,
                                     std::string_view text) noexcept
    {
        for (const PreparedTransferBlock& block : bundle.blocks) {
            const std::string_view payload(reinterpret_cast<const char*>(
                                               block.payload.data()),
                                           block.payload.size());
            if (payload.find(text) != std::string_view::npos) {
                return true;
            }
        }
        return false;
    }

    static bool
    bundle_contains_removed_text(const PreparedTransferBundle& bundle) noexcept
    {
        return bundle_contains_text(bundle, "Before")
               || bundle_contains_text(bundle, "Alice");
    }

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const auto bytes = arena.span(span);
        return bytes.empty()
                   ? std::string_view{}
                   : std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                      bytes.size());
    }

    static EntryId add_transfer_test_exif_entry(
        MetaStore* store, BlockId block, std::string_view ifd, uint16_t tag,
        MetaValue value, uint16_t wire_type, uint32_t wire_count,
        uint32_t order, EntryFlags flags = EntryFlags::None)
    {
        if (!store) {
            return kInvalidEntryId;
        }
        Entry entry;
        entry.key = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value = value;
        entry.origin.block = block;
        entry.origin.order_in_block = order;
        entry.origin.wire_type = { WireFamily::Tiff, wire_type };
        entry.origin.wire_count = wire_count;
        entry.flags = flags;
        return store->add_entry(entry);
    }

    static bool store_has_exif_u16(const MetaStore& store, std::string_view ifd,
                                   uint16_t tag, uint16_t expected) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag
                || any(entry.flags, EntryFlags::Deleted)
                || arena_string(store.arena(), entry.key.data.exif_tag.ifd)
                       != ifd
                || entry.value.kind != MetaValueKind::Scalar
                || entry.value.elem_type != MetaElementType::U16
                || entry.value.count != 1U) {
                continue;
            }
            if (entry.value.data.u64 == expected) {
                return true;
            }
        }
        return false;
    }

    static bool store_has_exif_u16_array(
        const MetaStore& store, std::string_view ifd, uint16_t tag,
        std::span<const uint16_t> expected) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag
                || any(entry.flags, EntryFlags::Deleted)
                || arena_string(store.arena(), entry.key.data.exif_tag.ifd)
                       != ifd
                || entry.value.kind != MetaValueKind::Array
                || entry.value.elem_type != MetaElementType::U16
                || entry.value.count != expected.size()) {
                continue;
            }
            const std::span<const std::byte> bytes = store.arena().span(
                entry.value.data.span);
            if (bytes.size() != expected.size() * sizeof(uint16_t)) {
                continue;
            }
            bool matches = true;
            for (size_t i = 0U; i < expected.size(); ++i) {
                uint16_t value = 0U;
                std::memcpy(&value, bytes.data() + i * sizeof(uint16_t),
                            sizeof(uint16_t));
                matches = matches && value == expected[i];
            }
            if (matches) {
                return true;
            }
        }
        return false;
    }

    static bool store_has_exif_text(const MetaStore& store, std::string_view ifd,
                                    uint16_t tag,
                                    std::string_view expected) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag
                || any(entry.flags, EntryFlags::Deleted)
                || arena_string(store.arena(), entry.key.data.exif_tag.ifd)
                       != ifd
                || entry.value.kind != MetaValueKind::Text) {
                continue;
            }
            if (arena_string(store.arena(), entry.value.data.span) == expected) {
                return true;
            }
        }
        return false;
    }

    static bool store_has_active_exif_tag(const MetaStore& store,
                                          std::string_view ifd,
                                          uint16_t tag) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind == MetaKeyKind::ExifTag
                && entry.key.data.exif_tag.tag == tag
                && !any(entry.flags, EntryFlags::Deleted)
                && arena_string(store.arena(), entry.key.data.exif_tag.ifd)
                       == ifd) {
                return true;
            }
        }
        return false;
    }

    static bool decode_prepared_jxl_exif(const PreparedTransferBundle& bundle,
                                         MetaStore* out) noexcept
    {
        if (!out) {
            return false;
        }
        for (const PreparedTransferBlock& block : bundle.blocks) {
            if (block.kind != TransferBlockKind::Exif
                || block.route != "jxl:box-exif" || block.payload.size() < 10U) {
                continue;
            }
            const std::span<const std::byte> payload(block.payload);
            if (decode_exif_tiff(payload.subspan(10U), *out, {}, {}).status
                != ExifDecodeStatus::Ok) {
                return false;
            }
            out->finalize();
            return true;
        }
        return false;
    }

    static MetaStore make_rw2_rendered_transfer_source(bool standard_iso,
                                                       bool remove_iso,
                                                       bool include_preview,
                                                       bool deleted_raw = false)
    {
        MetaStore source;
        const BlockId raw_ifd0 = source.add_block(BlockInfo {});
        const BlockId other_ifd0 = source.add_block(BlockInfo {});
        const BlockId capture_ifd = source.add_block(BlockInfo {});
        const std::array<std::byte, 4> raw_version = {
            std::byte { 0x30 }, std::byte { 0x33 }, std::byte { 0x31 },
            std::byte { 0x30 },
        };
        const std::array<std::byte, 8> raw_preview = {
            std::byte { 0xFF }, std::byte { 0xD8 }, std::byte { 0xFF },
            std::byte { 0xE1 }, std::byte { 0x00 }, std::byte { 0x06 },
            std::byte { 0x45 }, std::byte { 0x78 },
        };
        uint32_t raw_order = 0U;
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x0001U,
                      make_bytes(source.arena(), raw_version), 7U, 4U,
                      raw_order++),
                  kInvalidEntryId);
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x0002U, make_u16(4608U),
                      3U, 1U, raw_order++),
                  kInvalidEntryId);
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x0003U, make_u16(3456U),
                      3U, 1U, raw_order++),
                  kInvalidEntryId);
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x0008U, make_u16(1U),
                      3U, 1U, raw_order++),
                  kInvalidEntryId);
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x000AU, make_u16(12U),
                      3U, 1U, raw_order++),
                  kInvalidEntryId);
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x0017U, make_u16(160U),
                      3U, 1U, raw_order++),
                  kInvalidEntryId);
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x002DU, make_u16(4U),
                      3U, 1U, raw_order++),
                  kInvalidEntryId);
        if (include_preview) {
            EXPECT_NE(add_transfer_test_exif_entry(
                          &source, raw_ifd0, "ifd0", 0x002EU,
                          make_bytes(source.arena(), raw_preview), 7U,
                          static_cast<uint32_t>(raw_preview.size()), raw_order++),
                      kInvalidEntryId);
        }
        if (deleted_raw) {
            EXPECT_NE(add_transfer_test_exif_entry(&source, raw_ifd0, "ifd0",
                                                   0x0010U, make_u16(3U), 3U,
                                                   1U, raw_order++,
                                                   EntryFlags::Dirty
                                                       | EntryFlags::Deleted),
                      kInvalidEntryId);
            // EXR projection retains explicit EXIF deletions to suppress
            // fallback from other providers during transfer.
            Entry exr;
            exr.key   = make_exr_attribute_key(source.arena(), 0U, "isoSpeed");
            exr.value = make_u32(160U);
            EXPECT_NE(source.add_entry(exr), kInvalidEntryId);
        }
        const std::string_view make = "Panasonic";
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x010FU,
                      make_text(source.arena(), make, TextEncoding::Ascii), 2U,
                      static_cast<uint32_t>(make.size() + 1U), raw_order++),
                  kInvalidEntryId);
        const std::string_view model = "DMC-GF5";
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, raw_ifd0, "ifd0", 0x0110U,
                      make_text(source.arena(), model, TextEncoding::Ascii), 2U,
                      static_cast<uint32_t>(model.size() + 1U), raw_order++),
                  kInvalidEntryId);
        const std::string_view other_description = "secondary IFD0";
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, other_ifd0, "ifd0", 0x010EU,
                      make_text(source.arena(), other_description,
                                TextEncoding::Ascii),
                      2U, static_cast<uint32_t>(other_description.size() + 1U),
                      0U),
                  kInvalidEntryId);
        const std::string_view artist = "Photographer";
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, other_ifd0, "ifd0", 0x013BU,
                      make_text(source.arena(), artist, TextEncoding::Ascii),
                      2U, static_cast<uint32_t>(artist.size() + 1U), 1U),
                  kInvalidEntryId);
        const std::string_view capture_time = "2014:12:02 22:45:07";
        EXPECT_NE(add_transfer_test_exif_entry(
                      &source, capture_ifd, "exififd", 0x9003U,
                      make_text(source.arena(), capture_time,
                                TextEncoding::Ascii),
                      2U, static_cast<uint32_t>(capture_time.size() + 1U), 0U),
                  kInvalidEntryId);
        if (standard_iso) {
            EXPECT_NE(add_transfer_test_exif_entry(
                          &source, capture_ifd, "exififd", 0x8827U,
                          make_u16(400U), 3U, 1U, 1U),
                      kInvalidEntryId);
        } else if (remove_iso) {
            EXPECT_NE(add_transfer_test_exif_entry(
                          &source, capture_ifd, "exififd", 0x8827U,
                          make_u16(160U), 3U, 1U, 1U,
                          EntryFlags::Dirty | EntryFlags::Deleted),
                      kInvalidEntryId);
        }
        source.finalize();
        return source;
    }

    TEST(MetadataEditingTransfer, RawFilterDoesNotCountDeletedRw2Entries)
    {
        const auto source = make_rw2_rendered_transfer_source(true, false, true,
                                                              true);
        PrepareTransferRequest request;
        request.profile.safety = TransferSafetyMode::RenderedImage;
        const auto audit
            = transfer_safety_audit_from_store(source, request.profile.safety);
        ASSERT_EQ(audit.filtered_raw_color_calibration, 8U);
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        uint32_t filtered = 0U;
        for (const auto& decision : bundle.policy_decisions) {
            if (decision.subject == TransferPolicySubject::RawColorCalibration)
                filtered += decision.matched_entries;
        }
        EXPECT_EQ(filtered, audit.filtered_raw_color_calibration);
    }

    TEST(MetadataEditingTransfer,
         EditedStoreReachesEveryTargetPreparationAndExecutionBackend)
    {
        const MetaStore edited   = make_edited_store();
        const std::array targets = {
            TransferTargetCase { TransferTargetFormat::Jpeg, "jpeg" },
            TransferTargetCase { TransferTargetFormat::Tiff, "tiff" },
            TransferTargetCase { TransferTargetFormat::Dng, "dng" },
            TransferTargetCase { TransferTargetFormat::Jxl, "jxl" },
            TransferTargetCase { TransferTargetFormat::Webp, "webp" },
            TransferTargetCase { TransferTargetFormat::Png, "png" },
            TransferTargetCase { TransferTargetFormat::Jp2, "jp2" },
            TransferTargetCase { TransferTargetFormat::Heif, "heif" },
            TransferTargetCase { TransferTargetFormat::Avif, "avif" },
            TransferTargetCase { TransferTargetFormat::Cr3, "cr3" },
            TransferTargetCase { TransferTargetFormat::Exr, "exr" },
        };

        for (const TransferTargetCase& target : targets) {
            SCOPED_TRACE(target.name);
            PrepareTransferRequest request;
            request.target_format      = target.format;
            request.include_exif_app1  = false;
            request.include_icc_app2   = false;
            request.include_iptc_app13 = false;
            request.xmp_project_exif   = false;
            request.xmp_project_iptc   = false;

            PreparedTransferBundle bundle;
            const PrepareTransferResult prepared
                = prepare_metadata_for_target(edited, request, &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok);
            ASSERT_FALSE(bundle.blocks.empty());
            EXPECT_TRUE(bundle_contains_text(bundle, "After"));
            EXPECT_FALSE(bundle_contains_removed_text(bundle));
            if (target.format != TransferTargetFormat::Exr) {
                EXPECT_TRUE(bundle_contains_text(bundle, "Carol"));
                EXPECT_TRUE(bundle_contains_text(bundle, "city"));
            }

            // TIFF/DNG and EXR intentionally use typed writer or adapter
            // backends instead of a generic byte stream.
            const ExecutePreparedTransferResult executed
                = execute_prepared_transfer(&bundle);
            EXPECT_EQ(executed.compile.status, TransferStatus::Ok);
            EXPECT_EQ(executed.emit.status, TransferStatus::Ok);
            EXPECT_GT(executed.compiled_ops, 0U);
        }
    }

    TEST(MetadataEditingTransfer,
         RenderedTransferNormalizesPaddedCameraIdentityInBothCarriers)
    {
        MetaStore source;
        Entry entry;
        entry.origin.block     = source.add_block(BlockInfo {});
        entry.origin.wire_type = { WireFamily::Tiff, 2U };
        const std::array<uint16_t, 3> tags = { 0x010FU, 0x0110U, 0x8298U };
        const std::array raw = {
            std::string_view("Vendor\0make-padding", 19U),
            std::string_view("Camera\0model-padding", 20U),
            std::string_view("Rights\0other-owner", 18U),
        };
        for (size_t i = 0U; i < tags.size(); ++i) {
            entry.key = make_exif_tag_key(source.arena(), "ifd0", tags[i]);
            entry.value = make_bytes(source.arena(),
                                     std::as_bytes(std::span(raw[i])));
            entry.origin.order_in_block = static_cast<uint32_t>(i);
            entry.origin.wire_count     = static_cast<uint32_t>(raw[i].size());
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        }
        source.finalize();

        PrepareTransferRequest request;
        request.profile.safety = TransferSafetyMode::RenderedImage;
        PreparedTransferBundle rendered;
        const PrepareTransferResult prepared
            = prepare_metadata_for_target(source, request, &rendered);
        ASSERT_EQ(prepared.status, TransferStatus::Ok);
        ASSERT_EQ(prepared.code, PrepareTransferCode::None);
        EXPECT_TRUE(bundle_contains_text(rendered, "<tiff:Make>Vendor</tiff:Make>"));
        EXPECT_TRUE(bundle_contains_text(rendered, "<tiff:Model>Camera</tiff:Model>"));
        EXPECT_FALSE(bundle_contains_text(rendered, "make-padding"));
        EXPECT_FALSE(bundle_contains_text(rendered, "model-padding"));
        EXPECT_TRUE(bundle_contains_text(rendered, "other-owner"));

        MetaStore emitted;
        const PreparedTransferBlock* portable_exif = nullptr;
        for (const PreparedTransferBlock& block : rendered.blocks) {
            if (block.kind == TransferBlockKind::Exif) {
                ASSERT_EQ(portable_exif, nullptr);
                portable_exif = &block;
                ASSERT_GE(block.payload.size(), 14U);
                const std::span<const std::byte> exif(block.payload);
                ASSERT_EQ(decode_exif_tiff(exif.subspan(6U), emitted, {}, {})
                              .status,
                          ExifDecodeStatus::Ok);
            }
        }
        uint32_t identity_fields = 0U;
        for (const Entry& field : emitted.entries()) {
            ASSERT_EQ(field.key.kind, MetaKeyKind::ExifTag);
            const uint16_t tag = field.key.data.exif_tag.tag;
            if (tag == 0x010FU || tag == 0x0110U) {
                ++identity_fields;
                EXPECT_EQ(field.origin.wire_type.code, 2U);
                EXPECT_EQ(field.origin.wire_count, 7U);
                ASSERT_EQ(field.value.kind, MetaValueKind::Text);
                EXPECT_EQ(arena_string(emitted.arena(), field.value.data.span),
                          tag == 0x010FU ? "Vendor" : "Camera");
            }
        }
        EXPECT_EQ(identity_fields, 2U);
        ASSERT_NE(portable_exif, nullptr);

        request.xmp_portable = false;
        PreparedTransferBundle lossless;
        ASSERT_EQ(prepare_metadata_for_target(source, request, &lossless).status,
                  TransferStatus::Ok);
        ASSERT_FALSE(lossless.generated_xmp_sidecar.empty());
        uint32_t lossless_exif_count = 0U;
        for (const PreparedTransferBlock& block : lossless.blocks) {
            if (block.kind == TransferBlockKind::Exif) {
                ++lossless_exif_count;
                EXPECT_EQ(block.payload, portable_exif->payload);
            }
        }
        EXPECT_EQ(lossless_exif_count, 1U);

        request.profile.safety = TransferSafetyMode::CompatibleFile;
        PreparedTransferBundle compatible;
        ASSERT_EQ(prepare_metadata_for_target(source, request, &compatible).status,
                  TransferStatus::Ok);
        EXPECT_EQ(lossless.generated_xmp_sidecar,
                  compatible.generated_xmp_sidecar);
        EXPECT_TRUE(bundle_contains_text(compatible, "make-padding"));
        EXPECT_TRUE(bundle_contains_text(compatible, "model-padding"));
    }

    TEST(MetadataEditingTransfer,
         RenderedRw2TransferUsesTargetFactsAndKeepsCaptureExif)
    {
        MetaStore source = make_rw2_rendered_transfer_source(false, false, true);
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Jxl;
        request.profile.safety = TransferSafetyMode::RenderedImage;
        request.target_image_spec.has_samples_per_pixel = true;
        request.target_image_spec.samples_per_pixel = 3U;
        request.target_image_spec.bits_per_sample_count = 3U;
        request.target_image_spec.bits_per_sample = { 16U, 16U, 16U };

        PreparedTransferBundle rendered;
        const PrepareTransferResult rendered_result
            = prepare_metadata_for_target(source, request, &rendered);
        ASSERT_EQ(rendered_result.status, TransferStatus::Ok);
        ASSERT_EQ(rendered_result.code, PrepareTransferCode::None);
        EXPECT_TRUE(bundle_contains_text(
            rendered, "<tiff:SamplesPerPixel>3</tiff:SamplesPerPixel>"));
        EXPECT_FALSE(bundle_contains_text(
            rendered, "<tiff:SamplesPerPixel>1</tiff:SamplesPerPixel>"));
        EXPECT_FALSE(bundle_contains_text(rendered, "BitsPerSample>12"));
        EXPECT_FALSE(bundle_contains_text(rendered, "PanasonicRawVersion"));
        EXPECT_FALSE(bundle_contains_text(rendered, "SensorWidth"));
        EXPECT_FALSE(bundle_contains_text(rendered, "RawFormat"));
        EXPECT_FALSE(bundle_contains_text(rendered, "JpgFromRaw"));
        EXPECT_TRUE(bundle_contains_text(rendered, "secondary IFD0"));
        EXPECT_TRUE(bundle_contains_text(rendered, "Photographer"));

        MetaStore emitted;
        ASSERT_TRUE(decode_prepared_jxl_exif(rendered, &emitted));
        const std::array<uint16_t, 3> expected_bits = { 16U, 16U, 16U };
        EXPECT_TRUE(store_has_exif_u16(emitted, "ifd0", 0x0115U, 3U));
        EXPECT_TRUE(store_has_exif_u16_array(emitted, "ifd0", 0x0102U,
                                             expected_bits));
        EXPECT_TRUE(store_has_exif_u16(emitted, "exififd", 0x8827U, 160U));
        EXPECT_TRUE(store_has_exif_text(emitted, "ifd0", 0x010FU,
                                        "Panasonic"));
        EXPECT_TRUE(store_has_exif_text(emitted, "ifd0", 0x0110U, "DMC-GF5"));
        EXPECT_TRUE(store_has_exif_text(emitted, "ifd0", 0x010EU,
                                        "secondary IFD0"));
        EXPECT_TRUE(store_has_exif_text(emitted, "ifd0", 0x013BU,
                                        "Photographer"));
        EXPECT_TRUE(store_has_exif_text(emitted, "exififd", 0x9003U,
                                        "2014:12:02 22:45:07"));

        MetaStore standard_iso_source
            = make_rw2_rendered_transfer_source(true, false, false);
        PreparedTransferBundle standard_iso_bundle;
        ASSERT_EQ(prepare_metadata_for_target(standard_iso_source, request,
                                              &standard_iso_bundle)
                      .status,
                  TransferStatus::Ok);
        MetaStore standard_iso_output;
        ASSERT_TRUE(decode_prepared_jxl_exif(standard_iso_bundle,
                                             &standard_iso_output));
        EXPECT_TRUE(store_has_exif_u16(standard_iso_output, "exififd",
                                       0x8827U, 400U));
        EXPECT_FALSE(store_has_exif_u16(standard_iso_output, "exififd",
                                        0x8827U, 160U));

        MetaStore removed_iso_source
            = make_rw2_rendered_transfer_source(false, true, true);
        PreparedTransferBundle removed_iso_bundle;
        ASSERT_EQ(prepare_metadata_for_target(removed_iso_source, request,
                                              &removed_iso_bundle)
                      .status,
                  TransferStatus::Ok);
        MetaStore removed_iso_output;
        ASSERT_TRUE(decode_prepared_jxl_exif(removed_iso_bundle,
                                             &removed_iso_output));
        EXPECT_FALSE(store_has_active_exif_tag(removed_iso_output, "exififd",
                                               0x8827U));

        request.profile.safety = TransferSafetyMode::CompatibleFile;
        PreparedTransferBundle compatible;
        ASSERT_EQ(prepare_metadata_for_target(source, request, &compatible).status,
                  TransferStatus::Ok);
        MetaStore compatible_output;
        ASSERT_TRUE(decode_prepared_jxl_exif(compatible, &compatible_output));
        EXPECT_TRUE(store_has_exif_u16(compatible_output, "ifd0", 0x000AU, 12U));
        EXPECT_TRUE(store_has_exif_u16(compatible_output, "ifd0", 0x0008U, 1U));
        EXPECT_TRUE(store_has_exif_u16(compatible_output, "ifd0", 0x0002U, 4608U));
        EXPECT_TRUE(store_has_exif_u16(compatible_output, "ifd0", 0x002DU, 4U));
        // The compatible profile may transfer camera settings. The embedded
        // JPEG belongs to the source image.
        EXPECT_FALSE(
            store_has_active_exif_tag(compatible_output, "ifd0", 0x002EU));
        EXPECT_TRUE(store_has_exif_text(compatible_output, "ifd0", 0x010EU,
                                        "secondary IFD0"));
    }

    static void expect_jpeg_edit_bytes(const std::vector<std::byte>& input,
                                       const PreparedTransferBundle& bundle,
                                       const std::vector<std::byte>& expected)
    {
        const JpegEditPlan plan = plan_prepared_bundle_jpeg_edit(input, bundle);
        ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
        std::vector<std::byte> output;
        ASSERT_EQ(apply_prepared_bundle_jpeg_edit(input, bundle, plan, &output)
                      .status,
                  TransferStatus::Ok);
        EXPECT_EQ(output, expected);
        PreparedTransferPackagePlan package;
        ASSERT_EQ(build_prepared_bundle_jpeg_package(input, bundle, plan,
                                                     &package)
                      .status,
                  TransferStatus::Ok);
        std::vector<std::byte> replay(plan.output_size);
        SpanTransferByteWriter writer(replay);
        ASSERT_EQ(write_prepared_transfer_package(input, bundle, package, writer)
                      .status,
                  TransferStatus::Ok);
        EXPECT_EQ(replay, expected);
    }

    static std::vector<std::byte> carrier_target(TransferTargetFormat format)
    {
        if (format == TransferTargetFormat::Png)
            return container_test::make_png_fixture();
        if (format == TransferTargetFormat::Webp)
            return container_test::make_webp_fixture();
        return container_test::make_jpeg_fixture().bytes;
    }

    static MetaStore private_carriers(bool gps)
    {
        MetaStore store;
        Entry field;
        field.key   = gps ? make_exif_tag_key(store.arena(), "gpsifd", 0x0012U)
                          : make_exif_tag_key(store.arena(), "ifd0", 0x013BU);
        field.value = make_text(store.arena(), gps ? "WGS-84" : "Test Author",
                                TextEncoding::Ascii);
        EXPECT_NE(store.add_entry(field), kInvalidEntryId);
        field.key
            = gps ? make_xmp_property_key(store.arena(),
                                          "http://ns.adobe.com/exif/1.0/",
                                          "GPSMapDatum")
                  : make_xmp_property_key(store.arena(),
                                          "http://purl.org/dc/elements/1.1/",
                                          "creator[1]");
        EXPECT_NE(store.add_entry(field), kInvalidEntryId);
        store.finalize();
        return store;
    }

    static void expect_carrier_output(const std::vector<std::byte>& input,
                                      PreparedTransferBundle& bundle,
                                      const std::vector<std::byte>& expected)
    {
        ExecutePreparedTransferOptions options;
        options.edit_requested = true;
        options.edit_apply     = true;
        const auto result = execute_prepared_transfer(&bundle, input, options);
        ASSERT_EQ(result.edit_plan_status, TransferStatus::Ok)
            << result.edit_plan_message;
        ASSERT_EQ(result.edit_apply.status, TransferStatus::Ok)
            << result.edit_apply.message;
        EXPECT_EQ(result.edited_output, expected);

        PreparedTransferPackageBatch replay;
        ASSERT_EQ(build_executed_transfer_package_batch(input, bundle, result,
                                                        &replay)
                      .status,
                  TransferStatus::Ok);
        std::vector<std::byte> bytes(expected.size());
        SpanTransferByteWriter writer(bytes);
        ASSERT_EQ(write_prepared_transfer_package_batch(replay, writer).status,
                  TransferStatus::Ok);
        EXPECT_EQ(writer.bytes_written(), expected.size());
        EXPECT_EQ(bytes, expected);
    }

    TEST(MetadataEditingTransfer, DestinationFactsCannotReplaceCameraRecords)
    {
        using Format      = TransferTargetFormat;
        const auto source = private_carriers(false);
        MetaStore empty;
        empty.finalize();
        for (const auto format : { Format::Jpeg, Format::Png, Format::Webp }) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            const auto bare = carrier_target(format);
            PrepareTransferRequest request;
            request.target_format = format;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &bundle).status,
                TransferStatus::Ok);
            ExecutePreparedTransferOptions options;
            options.edit_requested = options.edit_apply = true;
            const auto inserted = execute_prepared_transfer(&bundle, bare,
                                                            options);
            ASSERT_EQ(inserted.edit_apply.status, TransferStatus::Ok);
            const auto& input = inserted.edited_output;
            ASSERT_GT(input.size(), bare.size());

            auto& spec          = request.target_image_spec;
            spec.has_dimensions = spec.has_orientation = true;
            spec.width = spec.height           = 2U;
            spec.orientation                   = 1U;
            request.jpeg_inferred_target_facts = format == Format::Jpeg;
            ASSERT_EQ(
                prepare_metadata_for_target(empty, request, &bundle).status,
                TransferStatus::Ok);
            EXPECT_TRUE(bundle.blocks.empty());
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
            expect_carrier_output(input, bundle, input);

            // A real XMP edit is allowed, but its target facts cannot
            // create an independent EXIF replacement.
            MetaStore label;
            Entry entry;
            entry.key   = make_xmp_property_key(label.arena(),
                                                "http://ns.adobe.com/xap/1.0/",
                                                "Label");
            entry.value = make_text(label.arena(), "Reviewed",
                                    TextEncoding::Utf8);
            ASSERT_NE(label.add_entry(entry), kInvalidEntryId);
            label.finalize();
            request.jpeg_inferred_target_facts = false;
            for (const auto mode :
                 { TransferLossPolicy::Ignore, TransferLossPolicy::Report }) {
                request.loss_policy = mode;
                ASSERT_EQ(
                    prepare_metadata_for_target(label, request, &bundle).status,
                    TransferStatus::Ok);
                ASSERT_EQ(bundle.blocks.size(), 1U);
                EXPECT_EQ(bundle.blocks[0].kind, TransferBlockKind::Xmp);
                const auto changed = execute_prepared_transfer(&bundle, input,
                                                               options);
                ASSERT_EQ(changed.edit_apply.status, TransferStatus::Ok);
                const std::string_view bytes(reinterpret_cast<const char*>(
                                                 changed.edited_output.data()),
                                             changed.edited_output.size());
                EXPECT_NE(bytes.find("Reviewed"), std::string_view::npos);
                EXPECT_NE(bytes.find("Test Author"), std::string_view::npos);
            }

            request.exif_requirements.version = 310U;
            ASSERT_EQ(
                prepare_metadata_for_target(empty, request, &bundle).status,
                TransferStatus::Ok);
            ASSERT_FALSE(bundle.blocks.empty());
            EXPECT_EQ(bundle.blocks.front().kind, TransferBlockKind::Exif);
            const auto versioned = execute_prepared_transfer(&bundle, input,
                                                             options);
            ASSERT_EQ(versioned.edit_plan_status, TransferStatus::Ok)
                << versioned.edit_plan_message;
            ASSERT_EQ(versioned.edit_apply.status, TransferStatus::Ok)
                << versioned.edit_apply.message;
            const auto decoded = read_transfer_source_snapshot_bytes(
                versioned.edited_output);
            ASSERT_EQ(decoded.status, TransferStatus::Ok);
            EXPECT_TRUE(store_has_exif_text(decoded.snapshot.store, "ifd0",
                                            0x013BU, "Test Author"));
            EXPECT_TRUE(store_has_active_exif_tag(decoded.snapshot.store,
                                                  "exififd", 0x9000U));
            expect_carrier_output(input, bundle, versioned.edited_output);
            // An edit must not pick up data from the previous destination.
            const auto fresh = execute_prepared_transfer(&bundle, bare,
                                                         options);
            ASSERT_EQ(fresh.edit_apply.status, TransferStatus::Ok);
            const auto checked = read_transfer_source_snapshot_bytes(
                fresh.edited_output);
            EXPECT_FALSE(store_has_active_exif_tag(checked.snapshot.store,
                                                   "ifd0", 0x013BU));

            MetaStore description;
            Entry dc;
            dc.key   = make_xmp_property_key(description.arena(),
                                             "http://purl.org/dc/elements/1.1/",
                                             "description[@xml:lang=x-default]");
            dc.value = make_text(description.arena(), "Caption",
                                 TextEncoding::Utf8);
            ASSERT_NE(description.add_entry(dc), kInvalidEntryId);
            description.finalize();
            request                                = {};
            request.target_format                  = format;
            request.xmp_sync_descriptive_to_native = true;
            ASSERT_EQ(prepare_metadata_for_target(description, request, &bundle)
                          .status,
                      TransferStatus::Ok);
            const auto synced = execute_prepared_transfer(&bundle, input,
                                                          options);
            ASSERT_EQ(synced.edit_plan_status, TransferStatus::Ok)
                << synced.edit_plan_message;
            ASSERT_EQ(synced.edit_apply.status, TransferStatus::Ok)
                << synced.edit_apply.message;
            const auto reread = read_transfer_source_snapshot_bytes(
                synced.edited_output);
            ASSERT_EQ(reread.status, TransferStatus::Ok);
            EXPECT_TRUE(store_has_exif_text(reread.snapshot.store, "ifd0",
                                            0x010EU, "Caption"));
            EXPECT_TRUE(store_has_exif_text(reread.snapshot.store, "ifd0",
                                            0x013BU, "Test Author"));
            expect_carrier_output(input, bundle, synced.edited_output);
        }
    }

    TEST(MetadataEditingTransfer,
         ChunkPrivacyRequiresASeparateDecisionPerCarrier)
    {
        using Format = TransferTargetFormat;
        MetaStore empty;
        empty.finalize();
        for (const auto format : { Format::Png, Format::Webp }) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            const auto bare = carrier_target(format);
            for (const bool gps : { false, true }) {
                SCOPED_TRACE(gps);
                const auto source = private_carriers(gps);
                PrepareTransferRequest request;
                request.target_format = format;
                PreparedTransferBundle original;
                ASSERT_EQ(prepare_metadata_for_target(source, request, &original)
                              .status,
                          TransferStatus::Ok);
                ExecutePreparedTransferOptions options;
                options.edit_requested = options.edit_apply = true;
                const auto inserted = execute_prepared_transfer(&original, bare,
                                                                options);
                ASSERT_EQ(inserted.edit_apply.status, TransferStatus::Ok);
                const auto& input = inserted.edited_output;
                ASSERT_GT(input.size(), bare.size());
                if (format == Format::Webp) {
                    EXPECT_EQ(input[20], std::byte { 0x2C });
                }

                auto& spec          = request.target_image_spec;
                spec.has_dimensions = true;
                spec.width = spec.height = 2U;
                request.omit_personal    = !gps;
                request.omit_gps         = gps;
                PreparedTransferBundle bundle;
                for (const bool copy_existing : { false, true }) {
                    request.xmp_include_existing = copy_existing;
                    ASSERT_EQ(prepare_metadata_for_target(source, request,
                                                          &bundle)
                                  .status,
                              TransferStatus::Ok);
                    EXPECT_TRUE(bundle.remove_existing_exif);
                    EXPECT_TRUE(bundle.remove_existing_xmp);
                    EXPECT_TRUE(bundle.blocks.empty());
                    expect_carrier_output(input, bundle, bare);
                }

                for (const bool exif : { true, false }) {
                    SCOPED_TRACE(exif);
                    request.remove_missing_exif = !exif;
                    request.remove_missing_xmp  = exif;
                    ASSERT_EQ(prepare_metadata_for_target(empty, request,
                                                          &bundle)
                                  .status,
                              TransferStatus::Ok);
                    std::array<std::byte, 2048> sentinel {};
                    sentinel.fill(std::byte { 0xA5 });
                    const auto before = sentinel;
                    SpanTransferByteWriter writer(sentinel);
                    auto writer_options               = options;
                    writer_options.edit_output_writer = &writer;
                    const auto refused
                        = execute_prepared_transfer(&bundle, input,
                                                    writer_options);
                    EXPECT_EQ(refused.edit_plan_status,
                              TransferStatus::Unsupported);
                    EXPECT_NE(refused.edit_plan_message.find(
                                  exif ? "destination EXIF" : "destination XMP"),
                              std::string::npos);
                    EXPECT_TRUE(refused.edited_output.empty());
                    EXPECT_EQ(writer.bytes_written(), 0U);
                    EXPECT_EQ(sentinel, before);

                    // Replay has to inspect the supplied destination again.
                    const auto allowed
                        = execute_prepared_transfer(&bundle, bare, options);
                    ASSERT_EQ(allowed.edit_plan_status, TransferStatus::Ok);
                    EXPECT_EQ(allowed.edited_output, bare);
                    PreparedTransferPackageBatch replay;
                    EXPECT_EQ(build_executed_transfer_package_batch(
                                  input, bundle, allowed, &replay)
                                  .status,
                              TransferStatus::Unsupported);
                    EXPECT_TRUE(replay.chunks.empty());
                }
                request.remove_missing_exif = request.remove_missing_xmp = true;
                ASSERT_EQ(
                    prepare_metadata_for_target(empty, request, &bundle).status,
                    TransferStatus::Ok);
                expect_carrier_output(input, bundle, bare);
                PreparedTransferPackagePlan fresh;
                EXPECT_EQ(
                    build_prepared_transfer_emit_package(bundle, &fresh).status,
                    TransferStatus::Unsupported);
                request.include_exif_app1 = request.include_xmp_app1 = false;
                EXPECT_EQ(
                    prepare_metadata_for_target(empty, request, &bundle).status,
                    TransferStatus::InvalidArgument);
                request.remove_missing_exif = request.remove_missing_xmp = false;
                ASSERT_EQ(
                    prepare_metadata_for_target(empty, request, &bundle).status,
                    TransferStatus::Ok);
                expect_carrier_output(input, bundle, input);

                // Removing the last native values through MetaEdit is an
                // explicit decision, even with no privacy filter.
                MetaEdit edit;
                edit.tombstone(0U);
                edit.tombstone(1U);
                const MetaStore deleted = commit(source, { &edit, 1U });
                ASSERT_FALSE(deleted.resource_limit_exceeded());
                request.include_exif_app1 = request.include_xmp_app1 = true;
                request.omit_gps = request.omit_personal = false;
                ASSERT_EQ(prepare_metadata_for_target(deleted, request, &bundle)
                              .status,
                          TransferStatus::Ok);
                EXPECT_TRUE(bundle.remove_existing_exif);
                EXPECT_TRUE(bundle.remove_existing_xmp);
                expect_carrier_output(input, bundle, bare);
                bundle.blocks       = original.blocks;
                const auto conflict = execute_prepared_transfer(&bundle, input,
                                                                options);
                EXPECT_NE(conflict.edit_plan_status, TransferStatus::Ok);
                EXPECT_TRUE(conflict.edited_output.empty());
            }
        }
    }

    static std::vector<std::byte> with_credentials(TransferTargetFormat format)
    {
        auto bytes = carrier_target(format);
        const std::array signature { std::byte { 'c' }, std::byte { '2' },
                                     std::byte { 'p' }, std::byte { 'a' },
                                     std::byte { '!' } };
        if (format == TransferTargetFormat::Png) {
            std::vector<std::byte> chunk;
            container_test::append_png_chunk(&chunk, fourcc('c', 'a', 'B', 'X'),
                                             signature);
            bytes.insert(bytes.begin() + 33, chunk.begin(), chunk.end());
        } else {
            container_test::append_webp_chunk(&bytes,
                                              fourcc('C', '2', 'P', 'A'),
                                              signature);
            const auto length = static_cast<uint32_t>(bytes.size() - 8U);
            for (uint32_t i = 0U; i < 4U; ++i)
                bytes[4U + i] = static_cast<std::byte>((length >> (8U * i))
                                                       & 0xFFU);
        }
        return bytes;
    }

    TEST(MetadataEditingTransfer, FilteringGpsCannotClearUnprojectedXmp)
    {
        // A panorama property bound to the original image has no portable
        // replacement. Removing GPS must not authorize dropping that packet.
        MetaStore source;
        Entry field;
        field.key   = make_exif_tag_key(source.arena(), "gpsifd", 0x0012U);
        field.value = make_text(source.arena(), "WGS-84", TextEncoding::Ascii);
        ASSERT_NE(source.add_entry(field), kInvalidEntryId);
        field.key
            = make_xmp_property_key(source.arena(),
                                    "http://ns.google.com/photos/1.0/panorama/",
                                    "ProjectionType");
        field.value = make_text(source.arena(), "equirectangular",
                                TextEncoding::Utf8);
        ASSERT_NE(source.add_entry(field), kInvalidEntryId);
        source.finalize();

        using Format        = TransferTargetFormat;
        const auto original = private_carriers(false);
        for (const auto format : { Format::Jpeg, Format::Png, Format::Webp }) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            PrepareTransferRequest request;
            request.target_format = format;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(original, request, &bundle).status,
                TransferStatus::Ok);
            ExecutePreparedTransferOptions options;
            options.edit_requested = options.edit_apply = true;
            const auto bare    = carrier_target(format);
            const auto initial = execute_prepared_transfer(&bundle, bare,
                                                           options);
            ASSERT_EQ(initial.edit_apply.status, TransferStatus::Ok);
            const auto& input = initial.edited_output;

            request.omit_gps = true;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &bundle).status,
                TransferStatus::Ok);
            EXPECT_TRUE(bundle.remove_existing_exif);
            EXPECT_FALSE(bundle.remove_existing_xmp);
            EXPECT_TRUE(bundle.blocks.empty());
            const auto refused = execute_prepared_transfer(&bundle, input,
                                                           options);
            EXPECT_EQ(refused.edit_plan_status, TransferStatus::Unsupported);
            EXPECT_NE(refused.edit_plan_message.find("destination XMP"),
                      std::string::npos);
            EXPECT_TRUE(refused.edited_output.empty());

            request.remove_missing_xmp = true;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &bundle).status,
                TransferStatus::Ok);
            EXPECT_TRUE(bundle.remove_existing_xmp);
            expect_carrier_output(input, bundle, bare);
        }
    }

    TEST(MetadataEditingTransfer, ChunkChangesDiscardOnlyInvalidatedCredentials)
    {
        using Format = TransferTargetFormat;
        for (const auto format : { Format::Png, Format::Webp }) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            const auto target = with_credentials(format);
            const auto bare   = carrier_target(format);
            ASSERT_GT(target.size(), bare.size());
            MetaStore empty;
            empty.finalize();
            PrepareTransferRequest request;
            request.target_format = format;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(empty, request, &bundle).status,
                TransferStatus::Ok);
            expect_carrier_output(target, bundle, target);
            bundle.remove_existing_exif = true;
            expect_carrier_output(target, bundle, target);
            const auto donor = private_carriers(false);
            ASSERT_EQ(
                prepare_metadata_for_target(donor, request, &bundle).status,
                TransferStatus::Ok);
            ExecutePreparedTransferOptions options;
            options.edit_requested = options.edit_apply = true;
            const auto expected = execute_prepared_transfer(&bundle, bare,
                                                            options);
            ASSERT_EQ(expected.edit_apply.status, TransferStatus::Ok);
            expect_carrier_output(target, bundle, expected.edited_output);

            // Stripping ICC is also a real edit on this WebP fixture.
            if (format == Format::Webp) {
                PreparedTransferBundle remove;
                remove.target_format       = format;
                remove.remove_existing_icc = true;
                const auto removed = execute_prepared_transfer(&remove, bare,
                                                               options);
                ASSERT_EQ(removed.edit_apply.status, TransferStatus::Ok);
                ASSERT_LT(removed.edited_output.size(), bare.size());
                expect_carrier_output(target, remove, removed.edited_output);
            }
        }
    }

    static void append_png_text(std::vector<std::byte>& chunks, uint32_t type,
                                std::string_view key)
    {
        std::vector<std::byte> payload;
        container_test::append_bytes(&payload,
                                     std::as_bytes(
                                         std::span(key.data(), key.size())));
        payload.push_back(std::byte { 0U });
        if (type == fourcc('i', 'T', 'X', 't'))
            payload.insert(payload.end(), 4U, std::byte { 0U });
        if (type == fourcc('z', 'T', 'X', 't')) {
            // Compression method 0 followed by zlib-compressed "hidden".
            constexpr std::array<uint8_t, 15> compressed {
                0U,    0x78U, 0x9CU, 0xCBU, 0xC8U, 0x4CU, 0x49U, 0x49U,
                0xCDU, 0x03U, 0x00U, 0x08U, 0x77U, 0x02U, 0x6DU
            };
            container_test::append_bytes(&payload,
                                         std::as_bytes(std::span(compressed)));
        } else {
            constexpr std::string_view value = "example";
            container_test::append_bytes(&payload,
                                         std::as_bytes(std::span(value)));
        }
        container_test::append_png_chunk(&chunks, type, payload);
    }

    TEST(MetadataEditingTransfer, PngPrivacySelectsKnownTextWithoutInflatingIt)
    {
        constexpr auto text = fourcc('t', 'E', 'X', 't');
        constexpr auto itxt = fourcc('i', 'T', 'X', 't');
        constexpr auto ztxt = fourcc('z', 'T', 'X', 't');
        std::vector<std::byte> personal;
        append_png_text(personal, text, "Author");
        append_png_text(personal, itxt, "Artist");
        append_png_text(personal, ztxt, "Copyright");
        append_png_text(personal, ztxt, "exif:BodySerialNumber");
        append_png_text(personal, itxt, "Raw profile type iptc");
        std::vector<std::byte> gps;
        append_png_text(gps, text, "exif:GPSLatitude");
        append_png_text(gps, itxt, "EXIF:GPSLongitude");
        std::vector<std::byte> opaque;
        append_png_text(opaque, ztxt, "Raw profile type exif");
        append_png_text(opaque, text, "Raw profile type APP1");
        append_png_text(opaque, itxt, "Raw profile type xmp");
        std::vector<std::byte> safe;
        append_png_text(safe, text, "Authoring");
        append_png_text(safe, itxt, "exif:LensModel");
        append_png_text(safe, ztxt, "Comment");
        auto input = with_credentials(TransferTargetFormat::Png);
        for (const auto* group : { &personal, &gps, &opaque, &safe })
            input.insert(input.end() - 12, group->begin(), group->end());
        MetaStore empty;
        empty.finalize();
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Png;
        PreparedTransferBundle bundle;
        for (unsigned mask = 0U; mask < 4U; ++mask) {
            SCOPED_TRACE(mask);
            request.omit_personal = (mask & 1U) != 0U;
            request.omit_gps      = (mask & 2U) != 0U;
            ASSERT_EQ(
                prepare_metadata_for_target(empty, request, &bundle).status,
                TransferStatus::Ok);
            if (mask == 0U) {
                expect_carrier_output(input, bundle, input);
                continue;
            }
            auto expected = container_test::make_png_fixture();
            if (!request.omit_personal)
                expected.insert(expected.end() - 12, personal.begin(),
                                personal.end());
            if (!request.omit_gps)
                expected.insert(expected.end() - 12, gps.begin(), gps.end());
            expected.insert(expected.end() - 12, safe.begin(), safe.end());
            expect_carrier_output(input, bundle, expected);
        }
    }

    TEST(MetadataEditingTransfer,
         FiltersNestedCoordinatesAndPersonalRecordsIndependently)
    {
        const MetadataAssignment fields[] = {
            { "IPTC:Contact", "private-desk" },
            { "IPTC:OriginatingProgram", "public-tool" },
            { "XMP-iptcExt:LocationCreated[1]/City", "public-city" },
            { "XMP-iptcExt:LocationCreated[1]/exif:GPSLatitude", "42,19,1N" },
            { "XMP-iptcExt:LocationCreated[1]/exif:GPSLongitude", "81,32,3W" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "341/4" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef", "0" },
            { "XMP-iptcExt:LocationShown[1]/xmp:Identifier",
              "urn:public-place" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/work" },
            { "XMP-plus:Licensor[1]/LicensorTelephone1", "+12025550123" },
            { "XMP-plus:Licensor[1]/LicensorStreetAddress", "private-street" },
            { "XMP-plus:Licensee[1]/LicenseeName", "private-licensee" },
            { "XMP-plus:CopyrightOwner[1]/CopyrightOwnerName", "private-owner" },
            { "XMP-plus:ImageCreator[1]/ImageCreatorName", "private-author" },
            { "XMP-plus:ImageSupplier[1]/ImageSupplierName",
              "private-supplier" },
            { "XMP-plus:CopyrightStatus",
              "http://ns.useplus.org/ldf/vocab/CS-PRO" },
        };
        MetaStore source;
        const auto made = create_named_metadata(fields, &source);
        ASSERT_TRUE(made.ok()) << made.failed_field;
        for (unsigned mask = 0U; mask < 4U; ++mask) {
            SCOPED_TRACE(mask);
            PrepareTransferRequest request;
            request.omit_personal = (mask & 1U) != 0U;
            request.omit_gps      = (mask & 2U) != 0U;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &bundle).status,
                TransferStatus::Ok);
            for (const auto* preserved :
                 { "public-tool", "public-city", "urn:public-place", "CS-PRO" })
                EXPECT_TRUE(bundle_contains_text(bundle, preserved))
                    << preserved;
            for (const auto* gps :
                 { "42,19,1N", "81,32,3W", "341/4", "GPSAltitudeRef" })
                EXPECT_EQ(bundle_contains_text(bundle, gps), !request.omit_gps)
                    << gps;
            for (const auto* identity :
                 { "private-desk", "+12025550123", "private-street",
                   "private-licensee", "private-owner", "private-author",
                   "private-supplier", "LicensorTelephoneType1" })
                EXPECT_EQ(bundle_contains_text(bundle, identity),
                          !request.omit_personal)
                    << identity;
        }
    }

    TEST(MetadataEditingTransfer, JpegFiltersRemoveEmptyCarriers)
    {
        // The comment is unrelated and must survive both output paths.
        const std::vector<std::byte> bare
            = { std::byte { 0xFF }, std::byte { 0xD8 }, std::byte { 0xFF },
                std::byte { 0xFE }, std::byte { 0x00 }, std::byte { 0x03 },
                std::byte { 'C' },  std::byte { 0xFF }, std::byte { 0xD9 } };
        for (const bool gps : { false, true }) {
            SCOPED_TRACE(gps);
            MetaStore source;
            Entry entry;
            entry.key
                = gps ? make_exif_tag_key(source.arena(), "gpsifd", 0x0012U)
                      : make_exif_tag_key(source.arena(), "ifd0", 0x013BU);
            entry.value = make_text(source.arena(), gps ? "WGS-84" : "Author",
                                    TextEncoding::Ascii);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            entry.key
                = gps ? make_xmp_property_key(source.arena(),
                                              "http://ns.adobe.com/exif/1.0/",
                                              "GPSMapDatum")
                      : make_xmp_property_key(source.arena(),
                                              "http://purl.org/dc/elements/1.1/",
                                              "creator[1]");
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            if (!gps) {
                entry.key = make_iptc_dataset_key(2U, 80U);
                ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            }
            source.finalize();
            PrepareTransferRequest request;
            PreparedTransferBundle original;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &original).status,
                TransferStatus::Ok);
            ASSERT_EQ(original.blocks.size(), gps ? 2U : 3U);
            std::vector<std::byte> input;
            const JpegEditPlan insert
                = plan_prepared_bundle_jpeg_edit(bare, original);
            ASSERT_EQ(apply_prepared_bundle_jpeg_edit(bare, original, insert,
                                                      &input)
                          .status,
                      TransferStatus::Ok);
            ASSERT_GT(input.size(), bare.size());
            request.omit_personal = !gps;
            request.omit_gps      = gps;
            for (const bool enabled : { false, true }) {
                SCOPED_TRACE(enabled);
                request.include_exif_app1        = request.include_xmp_app1
                    = request.include_iptc_app13 = enabled;
                PreparedTransferBundle filtered, restored;
                ASSERT_EQ(prepare_metadata_for_target(source, request, &filtered)
                              .status,
                          TransferStatus::Ok);
                const auto snapshot = build_transfer_source_snapshot(source);
                ASSERT_EQ(prepare_metadata_for_target_snapshot(snapshot,
                                                               request,
                                                               &restored)
                              .status,
                          TransferStatus::Ok);
                for (const auto* bundle : { &filtered, &restored }) {
                    EXPECT_EQ(bundle->remove_existing_exif, enabled);
                    EXPECT_EQ(bundle->remove_existing_xmp, enabled);
                    EXPECT_EQ(bundle->remove_existing_iptc, enabled && !gps);
                    EXPECT_FALSE(bundle->remove_existing_icc);
                    expect_jpeg_edit_bytes(input, *bundle,
                                           enabled ? bare : input);
                }
                // An absent carrier is different from a filtered one.
                // Neither retaining it nor discarding it is authorized.
                PreparedTransferBundle absent;
                ASSERT_EQ(prepare_metadata_for_target(MetaStore {}, request,
                                                      &absent)
                              .status,
                          TransferStatus::Ok);
                EXPECT_TRUE(absent.blocks.empty());
                expect_jpeg_edit_bytes(bare, absent, bare);
                if (!enabled) {
                    expect_jpeg_edit_bytes(input, absent, input);
                    continue;
                }
                // The Python CLI defaults to projecting new XMP only.
                auto project_only                 = request;
                project_only.xmp_include_existing = false;
                ASSERT_EQ(prepare_metadata_for_target(source, project_only,
                                                      &filtered)
                              .status,
                          TransferStatus::Ok);
                EXPECT_TRUE(filtered.remove_existing_xmp);
                expect_jpeg_edit_bytes(input, filtered, bare);

                const auto check_refusal = [&](std::string_view kind) {
                    const auto plan = plan_prepared_bundle_jpeg_edit(input,
                                                                     absent);
                    EXPECT_EQ(plan.status, TransferStatus::Unsupported);
                    EXPECT_NE(plan.message.find(kind), std::string::npos)
                        << plan.message;
                };
                check_refusal("EXIF");
                auto explicit_request                     = request;
                explicit_request.jpeg_remove_missing_exif = true;
                explicit_request.jpeg_remove_missing_xmp  = true;
                explicit_request.jpeg_remove_missing_iptc = !gps;
                PreparedTransferBundle explicit_bundle;
                ASSERT_EQ(prepare_metadata_for_target(MetaStore {},
                                                      explicit_request,
                                                      &explicit_bundle)
                              .status,
                          TransferStatus::Ok);
                expect_jpeg_edit_bytes(input, explicit_bundle, bare);
                explicit_request.include_exif_app1 = false;
                EXPECT_EQ(prepare_metadata_for_target(MetaStore {},
                                                      explicit_request,
                                                      &explicit_bundle)
                              .status,
                          TransferStatus::InvalidArgument);
                EXPECT_TRUE(explicit_bundle.blocks.empty());
                absent.remove_existing_exif = true;
                check_refusal("XMP");
                absent.remove_existing_xmp = true;
                if (!gps) {
                    check_refusal("IPTC");
                    absent.remove_existing_iptc = true;
                }
                expect_jpeg_edit_bytes(input, absent, bare);
                absent.remove_existing_xmp = false;
                PlanJpegEditOptions options;
                options.strip_existing_xmp = true;
                const auto stripped
                    = plan_prepared_bundle_jpeg_edit(input, absent, options);
                ASSERT_EQ(stripped.status, TransferStatus::Ok)
                    << stripped.message;
                std::vector<std::byte> output;
                ASSERT_EQ(apply_prepared_bundle_jpeg_edit(input, absent,
                                                          stripped, &output)
                              .status,
                          TransferStatus::Ok);
                EXPECT_EQ(output, bare);
                // Changing the intent after planning cannot bypass either
                // the direct writer or the package builder.
                absent.remove_existing_exif = false;
                output                      = input;
                EXPECT_EQ(apply_prepared_bundle_jpeg_edit(input, absent,
                                                          stripped, &output)
                              .status,
                          TransferStatus::Unsupported);
                EXPECT_EQ(output, input);
                PreparedTransferPackagePlan denied;
                EXPECT_EQ(build_prepared_bundle_jpeg_package(input, absent,
                                                             stripped, &denied)
                              .status,
                          TransferStatus::Unsupported);
            }
            request.emit_empty_xmp = true;
            request.jpeg_remove_missing_xmp = true;
            PreparedTransferBundle envelope;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &envelope).status,
                TransferStatus::Ok);
            EXPECT_FALSE(envelope.remove_existing_xmp);
            EXPECT_FALSE(envelope.generated_xmp_sidecar.empty());
        }
    }

    TEST(MetadataEditingTransfer, JpegDanglingExifPointerDoesNotKeepOldNames)
    {
        for (const bool deleted : { false, true }) {
            SCOPED_TRACE(deleted);
            MetaStore source;
            Entry entry;
            entry.key   = make_exif_tag_key(source.arena(), "ifd0", 0x8769U);
            entry.value = make_u32(26U);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            entry.key   = make_exif_tag_key(source.arena(), "exififd", 0xA437U);
            entry.value = make_text(source.arena(), "Photographer",
                                    TextEncoding::Ascii);
            if (deleted)
                entry.flags = EntryFlags::Deleted | EntryFlags::Dirty;
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            entry.flags = EntryFlags::None;
            entry.key   = make_xmp_property_key(source.arena(),
                                                "http://ns.adobe.com/xap/1.0/",
                                                "Label");
            entry.value = make_text(source.arena(), "Retain",
                                    TextEncoding::Utf8);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            source.finalize();
            PrepareTransferRequest request;
            request.omit_personal = !deleted;
            PreparedTransferBundle bundle;
            const auto prepared = prepare_metadata_for_target(source, request,
                                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
            EXPECT_TRUE(bundle.remove_existing_exif);
            EXPECT_FALSE(bundle.remove_existing_xmp);
            ASSERT_FALSE(bundle.blocks.empty());
            for (const auto& block : bundle.blocks)
                EXPECT_EQ(block.route, "jpeg:app1-xmp");
        }
    }

    TEST(MetadataEditingTransfer, JpegApp1RemovalIsEditOnlyAndRejectsConflicts)
    {
        const std::array input = { std::byte { 0xFF }, std::byte { 0xD8 },
                                   std::byte { 0xFF }, std::byte { 0xD9 } };
        for (const bool exif : { false, true }) {
            SCOPED_TRACE(exif);
            PreparedTransferBundle removal;
            removal.target_format        = TransferTargetFormat::Jpeg;
            removal.remove_existing_exif = exif;
            removal.remove_existing_xmp  = !exif;
            PreparedJpegEmitPlan compiled;
            EXPECT_EQ(compile_prepared_bundle_jpeg(removal, &compiled).status,
                      TransferStatus::Unsupported);
            PreparedTransferPackagePlan fresh;
            EXPECT_EQ(
                build_prepared_transfer_emit_package(removal, &fresh).status,
                TransferStatus::Unsupported);
            PreparedTransferAdapterView adapter;
            EXPECT_EQ(
                build_prepared_transfer_adapter_view(removal, &adapter).status,
                TransferStatus::Unsupported);
            const auto valid = plan_prepared_bundle_jpeg_edit(input, removal);
            ASSERT_EQ(valid.status, TransferStatus::Ok);
            for (const bool by_kind : { false, true }) {
                auto invalid = removal;
                PreparedTransferBlock block;
                block.kind  = by_kind ? (exif ? TransferBlockKind::Exif
                                              : TransferBlockKind::Xmp)
                                      : TransferBlockKind::Other;
                block.route = by_kind
                                  ? "unknown"
                                  : (exif ? "jpeg:app1-exif" : "jpeg:app1-xmp");
                invalid.blocks.push_back(block);
                EXPECT_EQ(plan_prepared_bundle_jpeg_edit(input, invalid).status,
                          TransferStatus::InvalidArgument);
                const std::vector sentinel = { std::byte { 0xA5 } };
                auto output                = sentinel;
                EXPECT_NE(apply_prepared_bundle_jpeg_edit(input, invalid, valid,
                                                          &output)
                              .status,
                          TransferStatus::Ok);
                EXPECT_EQ(output, sentinel);
            }
            removal.target_format = TransferTargetFormat::Tiff;
            EXPECT_EQ(
                build_prepared_transfer_adapter_view(removal, &adapter).status,
                TransferStatus::InvalidArgument);
        }
    }

    TEST(MetadataEditingTransfer, JpegLastExifDeletionRemovesOldCarrier)
    {
        const std::vector<std::byte> bare
            = { std::byte { 0xFF }, std::byte { 0xD8 }, std::byte { 0xFF },
                std::byte { 0xD9 } };
        PrepareTransferRequest request;
        request.include_xmp_app1 = false;
        MetaStore source;
        Entry entry;
        entry.key   = make_exif_tag_key(source.arena(), "ifd0", 0x013BU);
        entry.value = make_text(source.arena(), "Author", TextEncoding::Ascii);
        ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        source.finalize();
        PreparedTransferBundle original;
        ASSERT_EQ(prepare_metadata_for_target(source, request, &original).status,
                  TransferStatus::Ok);
        ASSERT_EQ(original.blocks.size(), 1U);
        const JpegEditPlan plan = plan_prepared_bundle_jpeg_edit(bare,
                                                                 original);
        std::vector<std::byte> input;
        ASSERT_EQ(apply_prepared_bundle_jpeg_edit(bare, original, plan, &input)
                      .status,
                  TransferStatus::Ok);
        for (const bool dirty : { false, true }) {
            MetaStore edited;
            entry.key   = make_exif_tag_key(edited.arena(), "ifd0", 0x013BU);
            entry.value = make_text(edited.arena(), "Author",
                                    TextEncoding::Ascii);
            entry.flags = EntryFlags::Deleted;
            if (dirty) {
                entry.flags |= EntryFlags::Dirty;
            }
            ASSERT_NE(edited.add_entry(entry), kInvalidEntryId);
            edited.finalize();
            PreparedTransferBundle removed;
            ASSERT_EQ(
                prepare_metadata_for_target(edited, request, &removed).status,
                TransferStatus::Ok);
            expect_jpeg_edit_bytes(input, removed, dirty ? bare : input);
        }
    }

}  // namespace
}  // namespace openmeta
