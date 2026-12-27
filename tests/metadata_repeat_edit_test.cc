// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"

#include "openmeta/exif_tiff_decode.h"
#include "openmeta/exif_tiff_serialize.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_transfer.h"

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

    struct Writer final : TransferByteWriter {
        Bytes bytes;
        TransferStatus write(std::span<const std::byte> data) noexcept override
        {
            bytes.insert(bytes.end(), data.begin(), data.end());
            return TransferStatus::Ok;
        }
    };

    static void prepare_camera(TransferTargetFormat format,
                               std::string_view lens, uint32_t version,
                               PreparedTransferBundle* out)
    {
        const std::array<MetadataAuthoringEntry, 4> fields { {
            { make_exif_tag_key_view("ifd0", 0x0131U),
              make_value_view_text("Editor", TextEncoding::Ascii) },
            { make_exif_tag_key_view("exififd", 0x829DU),
              make_value_view_urational(28U, 10U) },
            { make_exif_tag_key_view("exififd", 0xA434U),
              make_value_view_text(lens, TextEncoding::Ascii) },
            { make_xmp_property_key_view("urn:studio:render", "Samples"),
              make_value_view_text("256", TextEncoding::Utf8) },
        } };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        PrepareTransferRequest request;
        request.target_format = format;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.xmp_preferred_prefixes = { { "urn:studio:render", "studio" } };
        if (format == TransferTargetFormat::Dng)
            request.dng_target_mode = DngTargetMode::ExistingTarget;
        request.exif_requirements.version = version;
        const auto r = prepare_metadata_for_target(store, request, out);
        ASSERT_EQ(r.status, TransferStatus::Ok) << r.message;
        ASSERT_GE(out->blocks.size(), 2U);
        const auto& xmp = out->generated_xmp_sidecar;
        const std::string_view packet(reinterpret_cast<const char*>(xmp.data()),
                                      xmp.size());
        EXPECT_NE(packet.find("<studio:Samples>256</studio:Samples>"),
                  std::string_view::npos);
    }

    static void expect_repeat(const Bytes& input,
                              const PreparedTransferBundle& bundle)
    {
        const auto plan = plan_prepared_bundle_tiff_edit(input, bundle);
        ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
        ASSERT_EQ(plan.input_size, input.size());
        ASSERT_EQ(plan.output_size, input.size());
        EXPECT_TRUE(plan.tag_updates || plan.has_exif_ifd);
        Bytes output       = input;
        const auto aliased = apply_prepared_bundle_tiff_edit(output, bundle,
                                                             plan, &output);
        ASSERT_EQ(aliased.status, TransferStatus::Ok) << aliased.message;
        EXPECT_EQ(aliased.emitted, 0U);
        EXPECT_EQ(output, input);
        Writer stream;
        const auto written = write_prepared_bundle_tiff_edit(input, bundle,
                                                             plan, stream);
        ASSERT_EQ(written.status, TransferStatus::Ok) << written.message;
        EXPECT_EQ(written.emitted, 0U);
        EXPECT_EQ(stream.bytes, input);
        PreparedTransferPackagePlan package;
        ASSERT_EQ(build_prepared_bundle_tiff_package(input, bundle, plan,
                                                     &package)
                      .status,
                  TransferStatus::Ok);
        ASSERT_EQ(package.chunks.size(), 1U);
        EXPECT_EQ(package.chunks.front().kind,
                  TransferPackageChunkKind::SourceRange);
        EXPECT_EQ(package.chunks.front().source_offset, 0U);
        EXPECT_EQ(package.chunks.front().size, input.size());
    }

    static void expect_change(const Bytes& input,
                              const PreparedTransferBundle& bundle,
                              Bytes* output)
    {
        const auto plan = plan_prepared_bundle_tiff_edit(input, bundle);
        ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
        ASSERT_GT(plan.output_size, input.size());
        const auto applied = apply_prepared_bundle_tiff_edit(input, bundle,
                                                             plan, output);
        ASSERT_EQ(applied.status, TransferStatus::Ok) << applied.message;
        EXPECT_EQ(output->size(), plan.output_size);
        EXPECT_GT(applied.emitted, 0U);
        Writer stream;
        ASSERT_EQ(
            write_prepared_bundle_tiff_edit(input, bundle, plan, stream).status,
            TransferStatus::Ok);
        EXPECT_EQ(stream.bytes, *output);
        expect_repeat(*output, bundle);
    }

    static MetadataAuthoringEntry
    tiff_data(uint16_t tag, std::string_view bytes, uint16_t wire_type)
    {
        const auto raw = std::as_bytes(std::span(bytes.data(), bytes.size()));
        const MetaValueView value
            = wire_type == 1U
                  ? make_value_view_array(MetaElementType::U8, raw,
                                          static_cast<uint32_t>(raw.size()))
                  : make_value_view_bytes(raw);
        return { make_exif_tag_key_view("ifd0", tag),
                 value,
                 { WireFamily::Tiff, wire_type },
                 static_cast<uint32_t>(raw.size()) };
    }

    static MetadataAuthoringEntry tiff_shorts(uint16_t tag,
                                              std::span<const uint16_t> values)
    {
        return { make_exif_tag_key_view("ifd0", tag),
                 make_value_view_array(MetaElementType::U16,
                                       std::as_bytes(values),
                                       static_cast<uint32_t>(values.size())),
                 { WireFamily::Tiff, 3U },
                 static_cast<uint32_t>(values.size()) };
    }

    static bool same_tiff_value(const MetaStore& expected,
                                const MetaStore& actual, uint16_t tag)
    {
        const auto key   = make_exif_tag_key_view("ifd0", tag);
        const auto left  = expected.find_all(key);
        const auto right = actual.find_all(key);
        if (left.size() != 1U || right.size() != 1U) {
            return false;
        }
        const auto& old = expected.entry(left.front()).value;
        const auto& now = actual.entry(right.front()).value;
        if ((old.kind != MetaValueKind::Array
             && old.kind != MetaValueKind::Bytes)
            || old.kind != now.kind || old.elem_type != now.elem_type
            || old.count != now.count) {
            return false;
        }
        const auto a = expected.arena().span(old.data.span);
        const auto b = actual.arena().span(now.data.span);
        return !a.empty() && a.size() == b.size()
               && std::equal(a.begin(), a.end(), b.begin());
    }

    TEST(MetadataRepeatEdit,
         PlainTiffKeepsTargetColorTagsAndRejectsDonorPrivateAndDngFields)
    {
        const std::array<uint16_t, 6U> target_color { 1U, 2U, 3U, 4U, 5U, 6U };
        auto donor_color = target_color;
        donor_color[0U]  = 9U;
        const std::array<uint16_t, 8U> target_geo {
            1U, 1U, 0U, 1U, 1024U, 0U, 1U, 1U,
        };
        auto donor_geo                  = target_geo;
        donor_geo.back()                = 2U;
        const std::array target_entries = {
            tiff_shorts(0x0140U, target_color),
            tiff_data(0x015BU, "OLD!", 7U),
            tiff_data(0x935CU, "TARG", 7U),
            tiff_shorts(0x87AFU, target_geo),
        };
        MetaStore target_store;
        ASSERT_TRUE(create_metadata_store(target_entries, &target_store).ok());
        // Serialize the existing file independently of the donor filter.
        const auto measured = serialize_exif_tiff(target_store, {});
        ASSERT_EQ(measured.status, ExifTiffSerializeStatus::OutputTruncated);
        Bytes target(static_cast<size_t>(measured.needed));
        ASSERT_EQ(serialize_exif_tiff(target_store, target).status,
                  ExifTiffSerializeStatus::Ok);
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Tiff;

        const std::array donor_entries = {
            MetadataAuthoringEntry {
                make_exif_tag_key_view("ifd0", 0x013BU),
                make_value_view_text("Donor", TextEncoding::Ascii) },
            tiff_shorts(0x0140U, donor_color),
            tiff_data(0x015BU, "NEW!", 7U),
            tiff_data(0x935CU, "DONR", 7U),
            tiff_shorts(0x87AFU, donor_geo),
            tiff_data(0xC7B0U, "\xEF\xBE\xAD\xDE", 7U),
            tiff_data(0xC612U, std::string_view("\x01\x04\0\0", 4U), 1U),
            MetadataAuthoringEntry { make_exif_tag_key_view("ifd0", 0xC61DU),
                                     make_value_view_u32(4095U),
                                     { WireFamily::Tiff, 4U },
                                     1U },
        };
        MetaStore donor_store;
        ASSERT_TRUE(create_metadata_store(donor_entries, &donor_store).ok());
        PreparedTransferBundle donor_bundle;
        ASSERT_EQ(prepare_metadata_for_target(donor_store, request,
                                              &donor_bundle)
                      .status,
                  TransferStatus::Ok);
        Bytes output;
        ASSERT_NO_FATAL_FAILURE(expect_change(target, donor_bundle, &output));

        MetaStore before, after;
        ASSERT_EQ(decode_exif_tiff(target, before, {}, {}).status,
                  ExifDecodeStatus::Ok);
        ASSERT_EQ(decode_exif_tiff(output, after, {}, {}).status,
                  ExifDecodeStatus::Ok);
        before.finalize();
        after.finalize();
        constexpr std::array<uint16_t, 4> preserved { 0x0140U, 0x015BU, 0x935CU,
                                                      0x87AFU };
        for (const uint16_t tag : preserved) {
            EXPECT_TRUE(same_tiff_value(before, after, tag)) << std::hex << tag;
        }
        EXPECT_EQ(after.find_all(make_exif_tag_key_view("ifd0", 0xC7B0U)).size(),
                  0U);
        EXPECT_EQ(after.find_all(make_exif_tag_key_view("ifd0", 0xC612U)).size(),
                  0U);
        EXPECT_EQ(after.find_all(make_exif_tag_key_view("ifd0", 0xC61DU)).size(),
                  0U);
        EXPECT_EQ(after.find_all(make_exif_tag_key_view("ifd0", 0x013BU)).size(),
                  1U);
    }

    TEST(MetadataRepeatEdit, CameraEditsPreservePixelsAcrossTiffLayouts)
    {
        using namespace container_test;
        for (bool dng : { false, true }) {
            const auto format = dng ? TransferTargetFormat::Dng
                                    : TransferTargetFormat::Tiff;
            PreparedTransferBundle first;
            ASSERT_NO_FATAL_FAILURE(
                prepare_camera(format, "Studio 50", dng ? 0U : 300U, &first));
            for (bool big : { false, true }) {
                for (bool be : { false, true }) {
                    SCOPED_TRACE(::testing::Message()
                                 << "DNG " << dng << " BigTIFF " << big
                                 << " BE " << be);
                    const auto input = make_tiff_fixture({ big, be, dng });
                    Bytes seeded;
                    ASSERT_NO_FATAL_FAILURE(
                        expect_change(input, first, &seeded));
                    // All data after the TIFF header, including the original strip,
                    // must stay at the same offsets.
                    const auto header = big ? 16U : 8U;
                    EXPECT_TRUE(std::equal(input.begin() + header, input.end(),
                                           seeded.begin() + header));
                    PreparedTransferBundle new_lens;
                    ASSERT_NO_FATAL_FAILURE(prepare_camera(format, "Studio 85",
                                                           dng ? 0U : 300U,
                                                           &new_lens));
                    Bytes updated;
                    ASSERT_NO_FATAL_FAILURE(
                        expect_change(seeded, new_lens, &updated));
                    EXPECT_TRUE(std::equal(input.begin() + header, input.end(),
                                           updated.begin() + header));
                    PreparedTransferBundle deletion;
                    deletion.target_format      = format;
                    deletion.dng_target_mode    = first.dng_target_mode;
                    deletion.tiff_exif_removals = { 0xA434U };
                    deletion.tiff_ifd0_removals = { 0x0131U };
                    Bytes removed;
                    ASSERT_NO_FATAL_FAILURE(
                        expect_change(updated, deletion, &removed));
                    MetaStore check;
                    ASSERT_EQ(decode_exif_tiff(removed, check, {}, {}).status,
                              ExifDecodeStatus::Ok);
                    check.finalize();
                    EXPECT_TRUE(check
                                    .find_all(make_exif_tag_key_view("exififd",
                                                                     0xA434U))
                                    .empty());
                    EXPECT_TRUE(
                        check.find_all(make_exif_tag_key_view("ifd0", 0x0131U))
                            .empty());
                    EXPECT_EQ(check
                                  .find_all(make_exif_tag_key_view("exififd",
                                                                   0x829DU))
                                  .size(),
                              1U);
                    EXPECT_TRUE(std::equal(input.begin() + header, input.end(),
                                           removed.begin() + header));
                }
            }
        }
    }

    TEST(MetadataRepeatEdit, NativeVersionsAndStaleNoOpPlansAreChecked)
    {
        PreparedTransferBundle original, changed;
        ASSERT_NO_FATAL_FAILURE(prepare_camera(TransferTargetFormat::Tiff,
                                               "Prime 50", 300U, &original));
        ASSERT_NO_FATAL_FAILURE(prepare_camera(TransferTargetFormat::Tiff,
                                               "Prime 50", 310U, &changed));
        const auto target = container_test::make_tiff_fixture({});
        Bytes seeded;
        ASSERT_NO_FATAL_FAILURE(expect_change(target, original, &seeded));
        const auto repeat = plan_prepared_bundle_tiff_edit(seeded, original);
        ASSERT_EQ(repeat.status, TransferStatus::Ok);
        Bytes retained   = { std::byte { 0x77 } };
        const auto stale = apply_prepared_bundle_tiff_edit(seeded, changed,
                                                           repeat, &retained);
        EXPECT_EQ(stale.code, EmitTransferCode::PlanMismatch);
        EXPECT_EQ(retained, Bytes { std::byte { 0x77 } });
        PreparedTransferPackagePlan package;
        package.contract_version = 90U;
        EXPECT_EQ(build_prepared_bundle_tiff_package(seeded, changed, repeat,
                                                     &package)
                      .code,
                  EmitTransferCode::PlanMismatch);
        EXPECT_EQ(package.contract_version, 90U);
        Writer writer;
        EXPECT_EQ(write_prepared_bundle_tiff_edit(seeded, changed, repeat,
                                                  writer)
                      .code,
                  EmitTransferCode::PlanMismatch);
        EXPECT_TRUE(writer.bytes.empty());
        Bytes newer;
        ASSERT_NO_FATAL_FAILURE(expect_change(seeded, changed, &newer));
        const auto exif = [](PreparedTransferBundle bundle) {
            std::erase_if(bundle.blocks, [](const auto& b) {
                return b.kind != TransferBlockKind::Exif;
            });
            return bundle;
        };
        // The native version itself must change even without a new XMP block.
        Bytes restored;
        ASSERT_NO_FATAL_FAILURE(
            expect_change(newer, exif(original), &restored));
        ASSERT_NO_FATAL_FAILURE(expect_change(restored, exif(changed), &newer));
    }

    TEST(MetadataRepeatEdit, ChangedXmpAndRemovalCannotBeMistakenForEqualBytes)
    {
        PreparedTransferBundle replacement;
        replacement.target_format         = TransferTargetFormat::Tiff;
        auto& block                       = replacement.blocks.emplace_back();
        block.kind                        = TransferBlockKind::Xmp;
        block.route                       = "tiff:tag-700-xmp";
        constexpr std::string_view packet = "<root>old</root>";
        const auto bytes                  = std::as_bytes(std::span(packet));
        block.payload.assign(bytes.begin(), bytes.end());
        Bytes first;
        ASSERT_NO_FATAL_FAILURE(
            expect_change(container_test::make_tiff_fixture({}), replacement,
                          &first));
        block.payload[6U] = std::byte { 'O' };
        Bytes changed;
        ASSERT_NO_FATAL_FAILURE(expect_change(first, replacement, &changed));
        ASSERT_NE(std::search(changed.begin(), changed.end(),
                              block.payload.begin(), block.payload.end()),
                  changed.end());
        PreparedTransferBundle removal;
        removal.target_format = TransferTargetFormat::Tiff;
        PlanTiffEditOptions options;
        options.strip_existing_xmp = true;
        auto plan = plan_prepared_bundle_tiff_edit(changed, removal, options);
        ASSERT_EQ(plan.status, TransferStatus::Ok);
        ASSERT_GT(plan.output_size, changed.size());
        Bytes stripped;
        ASSERT_EQ(apply_prepared_bundle_tiff_edit(changed, removal, plan,
                                                  &stripped)
                      .status,
                  TransferStatus::Ok);
        EXPECT_EQ(std::search(stripped.begin(), stripped.end(),
                              block.payload.begin(), block.payload.end()),
                  stripped.end());
        plan = plan_prepared_bundle_tiff_edit(stripped, removal, options);
        ASSERT_EQ(plan.status, TransferStatus::Ok);
        EXPECT_EQ(plan.output_size, stripped.size());
    }

    TEST(MetadataRepeatEdit,
         PrefixErrorsAreTransactionalBeforeEmptyOrFilteredOutput)
    {
        MetaStore store;
        store.finalize();
        PrepareTransferRequest request;
        PreparedTransferBundle out;
        request.xmp_preferred_prefixes = { { "urn:vendor:1", "capture" },
                                           { "urn:vendor:2", "capture" } };
        out.blocks.emplace_back();
        auto r = prepare_metadata_for_target(store, request, &out);
        EXPECT_EQ(r.status, TransferStatus::InvalidArgument);
        EXPECT_EQ(r.code, PrepareTransferCode::XmpPackFailed);
        EXPECT_NE(r.message.find("prefix"), std::string::npos);
        EXPECT_TRUE(out.blocks.empty());
        const auto snapshot = build_transfer_source_snapshot(store);
        request.xmp_sync_descriptive_to_native = true;
        request.xmp_preferred_prefixes.resize(kMaxXmpNamespacePrefixes + 1U);
        const auto invalid
            = prepare_metadata_for_target_snapshot(snapshot, request, &out);
        EXPECT_EQ(invalid.status, TransferStatus::InvalidArgument);
        EXPECT_EQ(invalid.code, PrepareTransferCode::XmpPackFailed);
        EXPECT_NE(invalid.message.find("count"), std::string::npos);
        EXPECT_TRUE(out.blocks.empty());
        PrepareTransferFileOptions file;
        file.prepare = request;
        const auto rejected
            = prepare_metadata_for_target_file("missing-for-preflight.jpg",
                                               file);
        EXPECT_EQ(rejected.file_status, TransferFileStatus::InvalidArgument);
        EXPECT_EQ(rejected.prepare.code, PrepareTransferCode::XmpPackFailed);
        EXPECT_TRUE(rejected.bundle.blocks.empty());

        ExecutePreparedTransferFileOptions execute;
        execute.prepare = file;
        const auto failed
            = execute_prepared_transfer_file("missing-for-preflight.jpg",
                                             execute);
        EXPECT_EQ(failed.prepared.prepare.code,
                  PrepareTransferCode::XmpPackFailed);
        EXPECT_EQ(failed.prepared.prepare.status,
                  TransferStatus::InvalidArgument);
        EXPECT_TRUE(failed.execute.edited_output.empty());
        EXPECT_TRUE(failed.xmp_sidecar_output.empty());

        request.xmp_sync_descriptive_to_native = false;
        request.xmp_preferred_prefixes.resize(1U);
        request.xmp_portable = false;
        r = prepare_metadata_for_target(store, request, &out);
        EXPECT_EQ(r.status, TransferStatus::InvalidArgument);
        EXPECT_TRUE(out.generated_xmp_sidecar.empty());
    }
}  // namespace
}  // namespace openmeta
