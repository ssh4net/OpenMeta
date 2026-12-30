// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_capabilities.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static std::vector<std::byte> rgb_document()
    {
        // Two uncompressed RGB pixels, no color mode data, IRBs or layers.
        constexpr std::array<uint8_t, 46> fixture = {
            '8', 'B', 'P', 'S', 0, 1, 0, 0, 0,  0,  0,  0,  0,  3,  0, 0,
            0,   1,   0,   0,   0, 2, 0, 8, 0,  3,  0,  0,  0,  0,  0, 0,
            0,   0,   0,   0,   0, 0, 0, 0, 10, 20, 30, 40, 50, 60,
        };
        const std::span<const std::byte> bytes = std::as_bytes(
            std::span(fixture));
        return { bytes.begin(), bytes.end() };
    }

    static void append_u32be(std::vector<std::byte>* output, uint32_t value)
    {
        output->push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
        output->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
        output->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
        output->push_back(static_cast<std::byte>(value & 0xFFU));
    }

    static void append_psd_resource(std::vector<std::byte>* resources,
                                    uint16_t id,
                                    std::span<const std::byte> payload)
    {
        for (const char c : std::array<char, 4U> { '8', 'B', 'I', 'M' }) {
            resources->push_back(static_cast<std::byte>(c));
        }
        resources->push_back(static_cast<std::byte>((id >> 8U) & 0xFFU));
        resources->push_back(static_cast<std::byte>(id & 0xFFU));
        resources->push_back(std::byte { 0U });
        resources->push_back(std::byte { 0U });
        append_u32be(resources, static_cast<uint32_t>(payload.size()));
        resources->insert(resources->end(), payload.begin(), payload.end());
        if ((payload.size() & 1U) != 0U) {
            resources->push_back(std::byte { 0U });
        }
    }

    static std::vector<std::byte> rgb_document_with_resource(uint16_t id)
    {
        constexpr std::array<std::byte, 3U> payload = {
            std::byte { 'p' },
            std::byte { 'r' },
            std::byte { 'v' },
        };
        std::vector<std::byte> resources;
        append_psd_resource(&resources, id, payload);
        std::vector<std::byte> document = rgb_document();
        document.insert(document.begin() + 34, resources.begin(),
                        resources.end());
        const uint32_t size = static_cast<uint32_t>(resources.size());
        document[30U]       = static_cast<std::byte>((size >> 24U) & 0xFFU);
        document[31U]       = static_cast<std::byte>((size >> 16U) & 0xFFU);
        document[32U]       = static_cast<std::byte>((size >> 8U) & 0xFFU);
        document[33U]       = static_cast<std::byte>(size & 0xFFU);
        return document;
    }

    static void add_capture(TransferSourceSnapshot* source)
    {
        MetaStore& store    = source->store;
        const BlockId block = store.add_block(BlockInfo {});
        Entry e;
        e.origin.block            = block;
        e.origin.wire_type.family = WireFamily::Other;
        e.origin.wire_type.code   = 9U;
        for (uint32_t part = 0; part < 2U; ++part) {
            e.key   = make_exr_attribute_key(store.arena(), part, "isoSpeed");
            e.value = make_f32_bits(
                std::bit_cast<uint32_t>(part == 0U ? 640.0F : 100.0F));
            ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        }
        store.finalize();
    }

    TEST(PsdTransfer, ProjectsOnlyTheSelectedCaptureToPhotographicTargets)
    {
        TransferSourceSnapshot source;
        add_capture(&source);
        for (TransferTargetFormat target :
             { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff,
               TransferTargetFormat::Png, TransferTargetFormat::Webp,
               TransferTargetFormat::Jp2, TransferTargetFormat::Jxl,
               TransferTargetFormat::Heif, TransferTargetFormat::Avif,
               TransferTargetFormat::Psd }) {
            SCOPED_TRACE(static_cast<unsigned>(target));
            PrepareTransferRequest request;
            request.target_format  = target;
            request.profile.safety = TransferSafetyMode::RenderedImage;
            PreparedTransferBundle bundle;
            const PrepareTransferResult result
                = prepare_metadata_for_target(source.store, request, &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            ASSERT_EQ(bundle.blocks.size(), 2U);
            EXPECT_EQ(bundle.blocks[0].kind, TransferBlockKind::Exif);
            EXPECT_EQ(bundle.blocks[1].kind, TransferBlockKind::Xmp);
            const auto& packet = bundle.generated_xmp_sidecar;
            ASSERT_FALSE(packet.empty());
            const std::string_view xml(reinterpret_cast<const char*>(
                                           packet.data()),
                                       packet.size());
            EXPECT_NE(xml.find("640"), std::string_view::npos) << xml;
        }
    }

    TEST(PsdTransfer, SnapshotReadbackAndExplicitRemoval)
    {
        TransferSourceSnapshot source;
        add_capture(&source);
        const std::vector<std::byte> input = rgb_document();
        ExecutePreparedTransferSnapshotOptions options;
        options.prepare.target_format = TransferTargetFormat::Psd;
        options.prepare.target_image_spec.has_dimensions = true;
        options.prepare.target_image_spec.width          = 2U;
        options.prepare.target_image_spec.height         = 1U;
        options.execute.edit_apply                       = true;
        const ExecutePreparedTransferFileResult edited
            = execute_prepared_transfer_snapshot(source, input, options);
        const ExecutePreparedTransferResult& result = edited.execute;
        ASSERT_EQ(result.edit_apply.status, TransferStatus::Ok)
            << result.edit_plan_message << result.edit_apply.message;
        ASSERT_GT(result.edited_output.size(), input.size());
        EXPECT_EQ(result.edit_output_size, result.edited_output.size());
        EXPECT_EQ(input, rgb_document());
        const ReadTransferSourceSnapshotBytesResult read
            = read_transfer_source_snapshot_bytes(result.edited_output);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        const MetaStore& store              = read.snapshot.store;
        const std::span<const EntryId> tags = store.find_all(
            make_exif_tag_key_view("exififd", 0x8827U));
        ASSERT_EQ(tags.size(), 1U);
        EXPECT_EQ(store.entry(tags[0]).value.data.u64, 640U);

        PreparedTransferBundle removal;
        removal.target_format = TransferTargetFormat::Psd;
        PreparedTransferBlock exif;
        exif.kind  = TransferBlockKind::Exif;
        exif.route = "psd:remove-exif";
        removal.blocks.push_back(exif);
        removal.remove_existing_icc  = true;
        removal.remove_existing_iptc = true;
        ExecutePreparedTransferOptions strip;
        strip.strip_existing_xmp = true;
        strip.edit_requested     = true;
        strip.edit_apply         = true;
        const ExecutePreparedTransferResult cleared
            = execute_prepared_transfer(&removal, result.edited_output, strip);
        ASSERT_EQ(cleared.edit_apply.status, TransferStatus::Ok)
            << cleared.edit_plan_message;
        EXPECT_EQ(cleared.edited_output, input);

        PreparedTransferExecutionPlan plan;
        EXPECT_EQ(compile_prepared_transfer_execution(removal, {}, &plan).status,
                  TransferStatus::Unsupported);
        EXPECT_EQ(metadata_capability(TransferTargetFormat::Psd,
                                      MetadataCapabilityFamily::PhotoshopIrb)
                      .target_edit,
                  MetadataCapabilitySupport::Bounded);
    }

    TEST(PsdTransfer, RefusesContradictionsBeforeCallingTheWriter)
    {
        TransferSourceSnapshot source;
        add_capture(&source);
        const std::vector<std::byte> target = rgb_document();
        ExecutePreparedTransferSnapshotOptions options;
        options.prepare.target_format = TransferTargetFormat::Psd;
        options.prepare.target_image_spec.has_dimensions = true;
        options.prepare.target_image_spec.width          = 7U;
        options.prepare.target_image_spec.height         = 1U;
        std::array<std::byte, 4096> bytes {};
        bytes.fill(std::byte { 0xAB });
        const auto original = bytes;
        SpanTransferByteWriter sink(bytes);
        options.execute.edit_apply         = true;
        options.execute.edit_output_writer = &sink;
        const ExecutePreparedTransferFileResult rejected
            = execute_prepared_transfer_snapshot(source, target, options);
        EXPECT_EQ(rejected.execute.edit_plan_status,
                  TransferStatus::InvalidArgument);
        EXPECT_EQ(sink.bytes_written(), 0U);

        PreparedTransferBundle bundle;
        bundle.target_format           = TransferTargetFormat::Psd;
        options.execute.edit_requested = true;
        PreparedTransferBlock block;
        block.kind    = TransferBlockKind::Xmp;
        block.route   = "psd:xmp";
        block.payload = { std::byte { 'x' } };
        bundle.blocks = { block, block };
        EXPECT_EQ(execute_prepared_transfer(&bundle, target, options.execute)
                      .edit_plan_status,
                  TransferStatus::InvalidArgument);
        bundle.blocks.resize(1U);
        options.execute.strip_existing_xmp = true;
        EXPECT_EQ(execute_prepared_transfer(&bundle, target, options.execute)
                      .edit_plan_status,
                  TransferStatus::InvalidArgument);
        options.execute.strip_existing_xmp = false;
        bundle.blocks[0].kind              = TransferBlockKind::Exif;
        EXPECT_EQ(execute_prepared_transfer(&bundle, target, options.execute)
                      .edit_plan_status,
                  TransferStatus::Unsupported);
        bundle.blocks[0].route = "psd:exif";
        EXPECT_EQ(execute_prepared_transfer(&bundle, target, options.execute)
                      .edit_plan_status,
                  TransferStatus::Malformed);
        EXPECT_EQ(sink.bytes_written(), 0U);
        EXPECT_EQ(bytes, original);

        SpanTransferByteWriter small(std::span<std::byte>(bytes).first(4U));
        options.execute.edit_output_writer      = &small;
        options.prepare.target_image_spec.width = 2U;
        const ExecutePreparedTransferFileResult no_space
            = execute_prepared_transfer_snapshot(source, target, options);
        EXPECT_EQ(no_space.execute.edit_apply.status,
                  TransferStatus::LimitExceeded);
        EXPECT_EQ(small.bytes_written(), 0U);
        EXPECT_EQ(bytes, original);
    }

    TEST(PsdTransfer, PrivacyRefusesDestinationOnlySelectedResources)
    {
        const std::array<uint16_t, 3U> resource_ids = { 0x0422U, 0x0424U,
                                                        0x0404U };
        const std::array<std::string_view, 3U> resource_names = {
            "EXIF",
            "XMP",
            "IPTC",
        };
        for (size_t index = 0U; index < resource_ids.size(); ++index) {
            SCOPED_TRACE(resource_names[index]);
            MetaStore source;
            source.finalize();
            PrepareTransferRequest request;
            request.target_format      = TransferTargetFormat::Psd;
            request.include_exif_app1  = true;
            request.include_xmp_app1   = true;
            request.include_iptc_app13 = true;
            request.omit_gps           = index == 0U;
            request.omit_personal      = index != 0U;
            PreparedTransferBundle bundle;
            const PrepareTransferResult prepared
                = prepare_metadata_for_target(source, request, &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;

            const std::vector<std::byte> target = rgb_document_with_resource(
                resource_ids[index]);
            ExecutePreparedTransferOptions options;
            options.edit_requested = true;
            options.edit_apply     = true;
            const ExecutePreparedTransferResult edited
                = execute_prepared_transfer(&bundle, target, options);
            EXPECT_EQ(edited.edit_apply.status, TransferStatus::Unsupported)
                << edited.edit_plan_message;
            EXPECT_NE(edited.edit_plan_message.find(resource_names[index]),
                      std::string::npos);
            EXPECT_TRUE(edited.edited_output.empty());
        }
    }

    TEST(PsdTransfer, HonorsProviderDeletionAndIgnoresUnrelatedResources)
    {
        MetaStore store;
        Entry e;
        e.origin.block = store.add_block(BlockInfo {});
        e.key          = make_photoshop_irb_key(0x040CU);
        e.value        = make_u16(1U);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exif_tag_key(store.arena(), "ifd0", 0x013BU);
        e.value = make_text(store.arena(), "Native artist",
                            TextEncoding::Ascii);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_xmp_property_key(store.arena(),
                                        "http://purl.org/dc/elements/1.1/",
                                        "creator[1]");
        e.flags = EntryFlags::Deleted | EntryFlags::Dirty;
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        store.finalize();

        PrepareTransferRequest request;
        request.target_format                    = TransferTargetFormat::Psd;
        request.target_image_spec.has_dimensions = true;
        request.target_image_spec.width          = 2U;
        request.target_image_spec.height         = 1U;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(store, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.warnings, 0U) << result.message;
        ASSERT_EQ(bundle.blocks.size(), 2U);
        const auto& packet = bundle.generated_xmp_sidecar;
        ASSERT_FALSE(packet.empty());
        const std::string_view xml(reinterpret_cast<const char*>(packet.data()),
                                   packet.size());
        EXPECT_NE(xml.find("Native artist"), std::string_view::npos);
        EXPECT_EQ(xml.find("dc:creator"), std::string_view::npos) << xml;
    }

    TEST(PsdTransfer, DoesNotRestoreExplicitlyDeletedGpsFromExr)
    {
        MetaStore store;
        Entry e;
        e.origin.block            = store.add_block(BlockInfo {});
        e.origin.wire_type.family = WireFamily::Other;
        e.origin.wire_type.code   = 9U;
        e.key   = make_exr_attribute_key(store.arena(), 0U, "latitude");
        e.value = make_f32_bits(std::bit_cast<uint32_t>(34.25F));
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exr_attribute_key(store.arena(), 0U, "longitude");
        e.value = make_f32_bits(std::bit_cast<uint32_t>(-118.5F));
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exr_attribute_key(store.arena(), 0U, "isoSpeed");
        e.value = make_f32_bits(std::bit_cast<uint32_t>(640.0F));
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exif_tag_key(store.arena(), "gpsifd", 0x0002U);
        e.flags = EntryFlags::Dirty | EntryFlags::Deleted;
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        store.finalize();

        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Psd;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(store, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        const auto& packet = bundle.generated_xmp_sidecar;
        ASSERT_FALSE(packet.empty());
        const std::string_view xml(reinterpret_cast<const char*>(packet.data()),
                                   packet.size());
        EXPECT_NE(xml.find("640"), std::string_view::npos);
        EXPECT_EQ(xml.find("GPSLatitude"), std::string_view::npos);
        EXPECT_EQ(xml.find("GPSLongitude"), std::string_view::npos);
        ASSERT_FALSE(bundle.blocks.empty());
        const auto& exif = bundle.blocks.front();
        ASSERT_EQ(exif.kind, TransferBlockKind::Exif);
        const auto read = read_transfer_source_snapshot_bytes(exif.payload);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_TRUE(read.snapshot.store
                        .find_all(make_exif_tag_key_view("gpsifd", 0x0002U))
                        .empty());
        EXPECT_TRUE(read.snapshot.store
                        .find_all(make_exif_tag_key_view("gpsifd", 0x0004U))
                        .empty());
    }

    TEST(PsdTransfer, DropsSourceOffsetsRelatedImagesAndDocumentFormat)
    {
        MetaStore store;
        Entry e;
        e.origin.block = store.add_block(BlockInfo {});
        e.key          = make_exif_tag_key(store.arena(), "ifd0", 0x8769U);
        e.value        = make_u32(5436U);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exif_tag_key(store.arena(), "interopifd", 0x1001U);
        e.value = make_u32(3648U);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_xmp_property_key(store.arena(),
                                        "http://purl.org/dc/elements/1.1/",
                                        "format");
        e.value = make_text(store.arena(), "application/vnd.adobe.photoshop",
                            TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_xmp_property_key(store.arena(),
                                        "http://ns.adobe.com/tiff/1.0/",
                                        "GPSTag");
        e.value = make_text(store.arena(), "6016", TextEncoding::Utf8);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        e.key   = make_exif_tag_key(store.arena(), "ifd0", 0x013BU);
        e.value = make_text(store.arena(), "Transfer author",
                            TextEncoding::Ascii);
        ASSERT_NE(store.add_entry(e), kInvalidEntryId);
        store.finalize();
        for (TransferTargetFormat format :
             { TransferTargetFormat::Psd, TransferTargetFormat::Jxl }) {
            PrepareTransferRequest request;
            request.target_format = format;
            if (format == TransferTargetFormat::Jxl) {
                request.profile.safety = TransferSafetyMode::RenderedImage;
            }
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(store, request, &bundle).status,
                TransferStatus::Ok);
            const auto& packet = bundle.generated_xmp_sidecar;
            ASSERT_FALSE(packet.empty());
            const std::string_view xml(reinterpret_cast<const char*>(
                                           packet.data()),
                                       packet.size());
            EXPECT_NE(xml.find("Transfer author"), std::string_view::npos);
            EXPECT_EQ(xml.find("RelatedImage"), std::string_view::npos);
            EXPECT_EQ(xml.find("ExifTag"), std::string_view::npos);
            EXPECT_EQ(xml.find("GPSTag"), std::string_view::npos);
            EXPECT_EQ(xml.find("application/vnd.adobe.photoshop"),
                      std::string_view::npos);
        }
    }

}  // namespace
}  // namespace openmeta
