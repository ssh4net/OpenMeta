// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"

#include "openmeta/container_scan.h"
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

    TEST(MetadataRepeatEdit, TiffReplacementAndSelectiveEditsHaveDifferentScope)
    {
        constexpr std::string_view note = "old camera information";
        const auto opaque = std::as_bytes(std::span(note.data(), note.size()));
        const std::array<MetadataAuthoringEntry, 4> entries { {
            { make_exif_tag_key_view("ifd0", 0x010FU),
              make_value_view_text("Old camera", TextEncoding::Ascii) },
            { make_exif_tag_key_view("exififd", 0x829DU),
              make_value_view_urational(35U, 10U) },
            { make_exif_tag_key_view("exififd", 0x927CU),
              make_value_view_bytes(opaque),
              { WireFamily::Tiff, 7U },
              static_cast<uint32_t>(note.size()) },
            { make_exif_tag_key_view("gpsifd", 1U),
              make_value_view_text("N", TextEncoding::Ascii) },
        } };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(entries, &source).ok());
        ExifTiffSerializeOptions options;
        options.makernote_policy = ExifTiffMakerNotePolicy::PreserveOpaque;
        const auto size          = serialize_exif_tiff(source, {}, options);
        ASSERT_EQ(size.status, ExifTiffSerializeStatus::OutputTruncated);
        Bytes target(static_cast<size_t>(size.needed));
        ASSERT_EQ(serialize_exif_tiff(source, target, options).status,
                  ExifTiffSerializeStatus::Ok);
        ASSERT_NE(std::search(target.begin(), target.end(), opaque.begin(),
                              opaque.end()),
                  target.end());
        const std::array<MetadataAuthoringEntry, 1> replacement { {
            { make_exif_tag_key_view("ifd0", 0x010FU),
              make_value_view_text("New camera", TextEncoding::Ascii) },
        } };
        MetaStore donor;
        ASSERT_TRUE(create_metadata_store(replacement, &donor).ok());
        for (const bool selective : { false, true }) {
            PrepareTransferRequest request;
            request.target_format    = TransferTargetFormat::Tiff;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(donor, request, &bundle).status,
                TransferStatus::Ok);
            bundle.tiff_merge_existing_exif = selective;
            bundle.tiff_merge_existing_gps  = selective;
            Bytes output;
            ASSERT_NO_FATAL_FAILURE(expect_change(target, bundle, &output));
            MetaStore decoded;
            ASSERT_EQ(decode_exif_tiff(output, decoded, {}, {}).status,
                      ExifDecodeStatus::Ok);
            decoded.finalize();
            const auto has = [&](std::string_view ifd, uint16_t tag) {
                return !decoded.find_all(make_exif_tag_key_view(ifd, tag))
                            .empty();
            };
            EXPECT_TRUE(has("ifd0", 0x010FU));
            EXPECT_EQ(has("ifd0", 0x8769U), selective);
            EXPECT_EQ(has("ifd0", 0x8825U), selective);
            EXPECT_EQ(has("gpsifd", 1U), selective);
            EXPECT_EQ(has("exififd", 0x829DU), selective);
            EXPECT_EQ(has("exififd", 0x927CU), selective);
            EXPECT_EQ(std::search(output.begin(), output.end(), opaque.begin(),
                                  opaque.end())
                          != output.end(),
                      selective);
        }
    }

    TEST(MetadataRepeatEdit, VersionRequirementSupersedesRemovedVersionOnly)
    {
        const std::array fields = { MetadataAuthoringEntry {
            make_exif_tag_key_view("exififd", 0xA434U),
            make_value_view_text("Keep lens", TextEncoding::Ascii) } };
        MetaStore target;
        ASSERT_TRUE(create_metadata_store(fields, &target).ok());
        const auto size = serialize_exif_tiff(target, {});
        ASSERT_EQ(size.status, ExifTiffSerializeStatus::OutputTruncated);
        Bytes input(static_cast<size_t>(size.needed));
        ASSERT_EQ(serialize_exif_tiff(target, input).status,
                  ExifTiffSerializeStatus::Ok);
        for (const bool deleted : { false, true }) {
            MetaStore source;
            if (deleted) {
                Entry tombstone;
                tombstone.flags = EntryFlags::Deleted | EntryFlags::Dirty;
                tombstone.key   = make_exif_tag_key(source.arena(), "exififd",
                                                    0x9000U);
                ASSERT_NE(source.add_entry(tombstone), kInvalidEntryId);
            }
            source.finalize();
            PrepareTransferRequest request;
            request.target_format             = TransferTargetFormat::Tiff;
            request.exif_requirements.version = 310U;
            PreparedTransferBundle bundle;
            const auto prepared = prepare_metadata_for_target(source, request,
                                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
            EXPECT_TRUE(bundle.tiff_exif_removals.empty());
            Bytes output;
            ASSERT_NO_FATAL_FAILURE(expect_change(input, bundle, &output));
            MetaStore reread;
            ASSERT_EQ(decode_exif_tiff(output, reread, {}, {}).status,
                      ExifDecodeStatus::Ok);
            reread.finalize();
            for (const auto tag : { 0x9000U, 0xA434U })
                EXPECT_EQ(reread
                              .find_all(make_exif_tag_key_view(
                                  "exififd", static_cast<uint16_t>(tag)))
                              .size(),
                          1U);
        }
    }

    TEST(MetadataRepeatEdit, PrivacyRefusesSelfReferentialExifDirectory)
    {
        // IFD0 at 8 points to an ExifIFD at 26. A nested 0x8769 there
        // points back to the same ExifIFD beside CameraOwnerName.
        constexpr uint8_t raw[] = {
            'I',  'I',  42, 0, 8,  0, 0,   0,   1,   0, 0x69, 0x87, 4,    0,
            1,    0,    0,  0, 26, 0, 0,   0,   0,   0, 0,    0,    2,    0,
            0x69, 0x87, 4,  0, 1,  0, 0,   0,   26,  0, 0,    0,    0x30, 0xA4,
            2,    0,    4,  0, 0,  0, 'A', 'n', 'n', 0, 0,    0,    0,    0,
        };
        const auto input = std::as_bytes(std::span(raw));
        PreparedTransferBundle bundle;
        bundle.target_format        = TransferTargetFormat::Tiff;
        bundle.redact_tiff_personal = true;
        const auto plan = plan_prepared_bundle_tiff_edit(input, bundle);
        EXPECT_NE(plan.status, TransferStatus::Ok);
        EXPECT_NE(plan.message.find("nested TIFF ExifIFD"), std::string::npos)
            << plan.message;
        Bytes untouched(5U, std::byte { 0x55 });
        const auto before = untouched;
        EXPECT_NE(apply_prepared_bundle_tiff_edit(input, bundle, plan,
                                                  &untouched)
                      .status,
                  TransferStatus::Ok);
        EXPECT_EQ(untouched, before);
    }

    TEST(MetadataRepeatEdit, TiffPrivacyEditsCanRedactTheDestinationAlone)
    {
        constexpr std::string_view note = "opaque-maker-record";
        const auto opaque = std::as_bytes(std::span(note.data(), note.size()));
        const auto text   = [](std::string_view ifd, uint16_t tag,
                             std::string_view value) {
            return MetadataAuthoringEntry {
                make_exif_tag_key_view(ifd, tag),
                make_value_view_text(value, TextEncoding::Ascii)
            };
        };
        const std::array fields {
            text("ifd0", 0x010FU, "Keep camera"),
            text("ifd0", 0x013BU, "old-artist"),
            text("ifd0", 0xC62FU, "old-serial"),
            tiff_data(0xC612U, std::string_view("\x01\x04\0\0", 4U), 1U),
            tiff_data(0xC634U, "opaque-private-record", 1U),
            text("exififd", 0x9003U, "2026:12:24 11:22:33"),
            text("exififd", 0xA430U, "old-owner"),
            text("exififd", 0xA431U, "old-body"),
            text("exififd", 0xA435U, "old-lens"),
            MetadataAuthoringEntry { make_exif_tag_key_view("exififd", 0x927CU),
                                     make_value_view_bytes(opaque),
                                     { WireFamily::Tiff, 7U },
                                     static_cast<uint32_t>(note.size()) },
            text("gpsifd", 1U, "N"),
            text("gpsifd", 0x12U, "old-datum"),
        };
        MetaStore original;
        ASSERT_TRUE(create_metadata_store(fields, &original).ok());
        ExifTiffSerializeOptions options;
        options.makernote_policy = ExifTiffMakerNotePolicy::PreserveOpaque;
        const auto size          = serialize_exif_tiff(original, {}, options);
        ASSERT_EQ(size.status, ExifTiffSerializeStatus::OutputTruncated);
        Bytes target(static_cast<size_t>(size.needed));
        ASSERT_EQ(serialize_exif_tiff(original, target, options).status,
                  ExifTiffSerializeStatus::Ok);
        const auto contains = [](const Bytes& bytes, std::string_view text) {
            return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                    bytes.size())
                       .find(text)
                   != std::string_view::npos;
        };
        ASSERT_TRUE(contains(target, note));
        ASSERT_TRUE(contains(target, "opaque-private-record"));
        MetaStore empty;
        for (const auto format :
             { TransferTargetFormat::Tiff, TransferTargetFormat::Dng }) {
            for (unsigned mask : { 1U, 2U, 3U }) {
                SCOPED_TRACE(mask);
                PrepareTransferRequest request;
                request.target_format    = format;
                request.dng_target_mode  = DngTargetMode::ExistingTarget;
                request.omit_gps         = (mask & 1U) != 0U;
                request.omit_personal    = (mask & 2U) != 0U;
                request.include_xmp_app1 = false;
                PreparedTransferBundle bundle;
                const auto prep = prepare_metadata_for_target(empty, request,
                                                              &bundle);
                ASSERT_EQ(prep.status, TransferStatus::Ok) << prep.message;
                EXPECT_EQ(bundle.redact_tiff_gps, request.omit_gps);
                EXPECT_EQ(bundle.redact_tiff_personal, request.omit_personal);
                Bytes out;
                ASSERT_NO_FATAL_FAILURE(expect_change(target, bundle, &out));
                EXPECT_FALSE(contains(out, note));
                EXPECT_FALSE(contains(out, "opaque-private-record"));
                EXPECT_EQ(contains(out, "old-datum"), !request.omit_gps);
                for (const auto value : { "old-artist", "old-serial",
                                          "old-owner", "old-body", "old-lens" })
                    EXPECT_EQ(contains(out, value), !request.omit_personal)
                        << value;
                MetaStore decoded;
                ASSERT_EQ(decode_exif_tiff(out, decoded, {}, {}).status,
                          ExifDecodeStatus::Ok);
                decoded.finalize();
                const auto has = [&](std::string_view ifd, uint16_t tag) {
                    return !decoded.find_all(make_exif_tag_key_view(ifd, tag))
                                .empty();
                };
                EXPECT_TRUE(has("ifd0", 0x010FU));
                EXPECT_TRUE(has("ifd0", 0xC612U));
                EXPECT_TRUE(has("exififd", 0x9003U));
                EXPECT_FALSE(has("ifd0", 0xC634U));
                EXPECT_FALSE(has("exififd", 0x927CU));
                EXPECT_EQ(has("ifd0", 0x8825U), !request.omit_gps);
                EXPECT_EQ(has("gpsifd", 1U), !request.omit_gps);
                EXPECT_EQ(has("ifd0", 0xC62FU), !request.omit_personal);
                EXPECT_EQ(has("exififd", 0xA430U), !request.omit_personal);
                if (mask == 3U) {
                    PreparedTransferBundle remove;
                    remove.target_format      = format;
                    remove.dng_target_mode    = request.dng_target_mode;
                    remove.tiff_exif_removals = { 0x9003U };
                    Bytes erased;
                    ASSERT_NO_FATAL_FAILURE(
                        expect_change(out, remove, &erased));
                    MetaStore reread;
                    ASSERT_EQ(decode_exif_tiff(erased, reread, {}, {}).status,
                              ExifDecodeStatus::Ok);
                    reread.finalize();
                    EXPECT_TRUE(
                        reread.find_all(make_exif_tag_key_view("ifd0", 0x8769U))
                            .empty());
                    request.include_exif_app1 = false;
                    PreparedTransferBundle disabled;
                    ASSERT_EQ(prepare_metadata_for_target(empty, request,
                                                          &disabled)
                                  .status,
                              TransferStatus::Ok);
                    EXPECT_FALSE(disabled.redact_tiff_gps
                                 || disabled.redact_tiff_personal);
                }
            }
        }
    }

    TEST(MetadataRepeatEdit, TiffIptcUpdatesRetirePhotoshopCopiesOnly)
    {
        using namespace std::string_view_literals;
        constexpr auto old     = "\x1C\x02\x19\0\x03Old"sv;
        constexpr auto current = "\x1C\x02\x19\0\x03New"sv;
        constexpr auto iim     = "8BIM\x04\x04\0\0\0\0\0\x08"sv;
        constexpr auto other   = "8BIM\x04\x05\x02"
                                 "ab\xA1\0\0\0\x03XYZ\xD1"sv;
        for (const bool mixed : { false, true }) {
            std::string resources(iim);
            resources += old;
            if (mixed) {
                resources += other;
                resources += iim;
                resources += old;
                resources.append(2U, '\0');
            }
            const std::array entries {
                tiff_data(0x8649U, resources,
                          mixed ? uint16_t { 1U } : uint16_t { 7U }),
                tiff_data(0x83BBU, old, 7U),
            };
            MetaStore store;
            ASSERT_TRUE(create_metadata_store(entries, &store).ok());
            const auto size = serialize_exif_tiff(store, {});
            ASSERT_EQ(size.status, ExifTiffSerializeStatus::OutputTruncated);
            Bytes input(static_cast<size_t>(size.needed));
            ASSERT_EQ(serialize_exif_tiff(store, input).status,
                      ExifTiffSerializeStatus::Ok);
            const auto bytes = [](std::string_view data) {
                return std::as_bytes(std::span(data.data(), data.size()));
            };
            const auto irb = bytes(resources);
            const auto at = std::search(input.begin(), input.end(), irb.begin(),
                                        irb.end());
            ASSERT_NE(at, input.end());
            for (const bool remove : { false, true }) {
                PreparedTransferBundle bundle;
                bundle.target_format        = TransferTargetFormat::Tiff;
                bundle.remove_existing_iptc = remove;
                if (!remove) {
                    PreparedTransferBlock block;
                    block.kind         = TransferBlockKind::IptcIim;
                    block.route        = "tiff:tag-33723-iptc";
                    const auto payload = bytes(current);
                    block.payload.assign(payload.begin(), payload.end());
                    bundle.blocks.push_back(std::move(block));
                }
                Bytes output;
                ASSERT_NO_FATAL_FAILURE(expect_change(input, bundle, &output));
                const auto obsolete = bytes(old);
                EXPECT_EQ(std::search(output.begin(), output.end(),
                                      obsolete.begin(), obsolete.end()),
                          output.end());
                MetaStore decoded;
                ASSERT_EQ(decode_exif_tiff(output, decoded, {}, {}).status,
                          ExifDecodeStatus::Ok);
                decoded.finalize();
                const auto expect_tag = [&](uint16_t tag,
                                            std::string_view expected) {
                    const auto found = decoded.find_all(
                        make_exif_tag_key_view("ifd0", tag));
                    ASSERT_EQ(found.size(), expected.empty() ? 0U : 1U);
                    if (!expected.empty()) {
                        const auto& val = decoded.entry(found.front()).value;
                        ASSERT_TRUE(val.kind == MetaValueKind::Bytes
                                    || val.kind == MetaValueKind::Array);
                        const auto value = decoded.arena().span(val.data.span);
                        EXPECT_TRUE(std::ranges::equal(value, bytes(expected)));
                    }
                };
                expect_tag(0x8649U, mixed ? other : ""sv);
                expect_tag(0x83BBU, remove ? ""sv : current);
                Bytes truncated = input;
                truncated[static_cast<size_t>(at - input.begin()) + 8U]
                    = std::byte { 0x7FU };
                EXPECT_NE(
                    plan_prepared_bundle_tiff_edit(truncated, bundle).status,
                    TransferStatus::Ok);
            }
        }
    }

    TEST(MetadataRepeatEdit, TiffSkipsDamagedStructuredFieldsBeforeConversion)
    {
        using namespace container_test;
        // Construct the prepacked block directly. Normal preparation already
        // checks these fields when it receives typed metadata.
        for (const bool be : { false, true }) {
            const TiffFixtureVariant layout { false, be, false };
            for (const bool include_valid : { true, false }) {
                PreparedTransferBundle bundle;
                bundle.target_format = TransferTargetFormat::Tiff;
                auto& block          = bundle.blocks.emplace_back();
                block.kind           = TransferBlockKind::Exif;
                block.route          = "tiff:ifd-exif-app1";
                Bytes& raw           = block.payload;
                const char prefix[]  = "Exif\0";
                append_bytes(&raw, std::as_bytes(std::span(prefix)));
                append_tiff_uint(&raw, 2U, be ? 0x4D4DU : 0x4949U, be);
                append_tiff_uint(&raw, 2U, 42U, be);
                append_tiff_uint(&raw, 4U, 8U, be);
                append_tiff_uint(&raw, 2U, 1U, be);
                const auto number = [&](uint16_t tag, uint16_t type,
                                        uint32_t value, size_t width) {
                    const auto encoded = encode_tiff_uint(value, width, be);
                    append_tiff_entry(&raw, layout, tag, type, 1U,
                                      std::span(encoded).first(width), 0U);
                };
                number(0x8769U, 4U, 26U, 4U);
                append_tiff_uint(&raw, 4U, 0U, be);
                append_tiff_uint(&raw, 2U, include_valid ? 5U : 4U, be);
                if (include_valid)
                    number(0x8822U, 3U, 3U, 2U);
                const std::array<uint16_t, 4U> tags { 0x8828U, 0xA20CU, 0xA302U,
                                                      0xA40BU };
                for (const auto tag : tags)
                    number(tag, 7U, 0U, 1U);
                append_tiff_uint(&raw, 4U, 0U, be);
                for (const bool big : { false, true }) {
                    const auto target = make_tiff_fixture({ big, !be, false });
                    const auto plan   = plan_prepared_bundle_tiff_edit(target,
                                                                       bundle);
                    ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
                    EXPECT_NE(plan.message.find("4 malformed structured"),
                              std::string::npos);
                    if (!include_valid) {
                        EXPECT_EQ(plan.output_size, target.size());
                        continue;
                    }
                    Bytes output;
                    ASSERT_NO_FATAL_FAILURE(
                        expect_change(target, bundle, &output));
                    MetaStore store;
                    ASSERT_EQ(decode_exif_tiff(output, store, {}, {}).status,
                              ExifDecodeStatus::Ok);
                    store.finalize();
                    const auto exposure = store.find_all(
                        make_exif_tag_key_view("exififd", 0x8822U));
                    ASSERT_EQ(exposure.size(), 1U);
                    EXPECT_EQ(store.entry(exposure.front()).value.data.u64, 3U);
                    for (const auto tag : tags)
                        EXPECT_TRUE(
                            store
                                .find_all(make_exif_tag_key_view("exififd", tag))
                                .empty());
                }
            }
        }
    }

    TEST(MetadataRepeatEdit, NativeExifAllowsLargeTextAndDropsEmbeddedImages)
    {
        std::string preview(860000U, 'p');
        preview.replace(0, 3, "\xFF\xD8\xFF");
        const std::string description(70000U, 'd');
        const std::array fields {
            tiff_data(0x002EU, preview, 7U),
            tiff_data(0x0127U, preview, 7U),
            tiff_data(0x501BU, preview, 1U),
            MetadataAuthoringEntry {
                make_exif_tag_key_view("ifd0", 0x010EU),
                make_value_view_text(description, TextEncoding::Ascii) },
            MetadataAuthoringEntry { make_exif_tag_key_view("exififd", 0x9003U),
                                     make_value_view_text("2026:12:25 12:34:56",
                                                          TextEncoding::Ascii) },
        };
        MetaStore donor;
        ASSERT_TRUE(create_metadata_store(fields, &donor).ok());
        for (const auto format :
             { TransferTargetFormat::Tiff, TransferTargetFormat::Dng,
               TransferTargetFormat::Png, TransferTargetFormat::Webp,
               TransferTargetFormat::Jp2, TransferTargetFormat::Jxl,
               TransferTargetFormat::Heif, TransferTargetFormat::Avif,
               TransferTargetFormat::Psd }) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            PrepareTransferRequest request;
            request.target_format    = format;
            request.dng_target_mode  = DngTargetMode::ExistingTarget;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto r = prepare_metadata_for_target(donor, request, &bundle);
            ASSERT_EQ(r.status, TransferStatus::Ok) << r.message;
            ASSERT_EQ(bundle.blocks.size(), 1U);
            ASSERT_EQ(bundle.blocks.front().kind, TransferBlockKind::Exif);
            const auto size = bundle.blocks.front().payload.size();
            EXPECT_GT(size, description.size());
            EXPECT_LT(size, description.size() + 256U);
            if (format != TransferTargetFormat::Tiff
                && format != TransferTargetFormat::Dng)
                continue;
            const bool dng    = format == TransferTargetFormat::Dng;
            const auto target = container_test::make_tiff_fixture(
                { false, true, dng });
            Bytes output;
            ASSERT_NO_FATAL_FAILURE(expect_change(target, bundle, &output));
            MetaStore after;
            ASSERT_EQ(decode_exif_tiff(output, after, {}, {}).status,
                      ExifDecodeStatus::Ok);
            after.finalize();
            const auto ids = after.find_all(
                make_exif_tag_key_view("ifd0", 0x010EU));
            ASSERT_EQ(ids.size(), 1U);
            const auto actual = after.arena().span(
                after.entry(ids.front()).value.data.span);
            ASSERT_EQ(actual.size(), description.size());
            EXPECT_TRUE(
                std::all_of(actual.begin(), actual.end(), [](std::byte b) {
                    return b == std::byte { 'd' };
                }));
            EXPECT_EQ(after.find_all(make_exif_tag_key_view("exififd", 0x9003U))
                          .size(),
                      1U);
        }
    }

    TEST(MetadataRepeatEdit,
         BackingDngNeverAcquiresDonorInteropOrChangesPlainTiffType)
    {
        const std::array fields {
            MetadataAuthoringEntry { make_exif_tag_key_view("exififd", 0x829DU),
                                     make_value_view_urational(28U, 10U) },
            MetadataAuthoringEntry {
                make_exif_tag_key_view("interopifd", 1U),
                make_value_view_text("R98", TextEncoding::Ascii) },
            MetadataAuthoringEntry {
                make_exif_tag_key_view("interopifd", 0x1001U),
                make_value_view_u32(3000U) },
            MetadataAuthoringEntry {
                make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                           "InteroperabilityIndex"),
                make_value_view_text("R98", TextEncoding::Utf8) },
        };
        MetaStore donor;
        ASSERT_TRUE(create_metadata_store(fields, &donor).ok());
        PrepareTransferRequest request;
        request.target_format   = TransferTargetFormat::Dng;
        request.dng_target_mode = DngTargetMode::ExistingTarget;
        PreparedTransferBundle bundle;
        ASSERT_EQ(prepare_metadata_for_target(donor, request, &bundle).status,
                  TransferStatus::Ok);
        const auto& xmp = bundle.generated_xmp_sidecar;
        ASSERT_FALSE(xmp.empty());
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(xmp.data()),
                                   xmp.size())
                      .find("R98"),
                  std::string_view::npos);
        request.dng_target_mode  = DngTargetMode::MinimalFreshScaffold;
        request.include_xmp_app1 = false;
        PreparedTransferBundle scaffold;
        ASSERT_EQ(prepare_metadata_for_target(donor, request, &scaffold).status,
                  TransferStatus::Ok);
        // A prepacked EXIF block can carry both a synthetic DNGVersion and
        // the JPEG interoperability directory into a separate edit.
        auto prepacked            = scaffold;
        prepacked.dng_target_mode = DngTargetMode::ExistingTarget;
        for (const bool dng : { true, false }) {
            const auto target = container_test::make_tiff_fixture(
                { false, true, dng });
            for (const auto* prepared : { &bundle, &prepacked, &scaffold }) {
                Bytes output;
                ASSERT_NO_FATAL_FAILURE(
                    expect_change(target, *prepared, &output));
                MetaStore decoded;
                ASSERT_EQ(decode_exif_tiff(output, decoded, {}, {}).status,
                          ExifDecodeStatus::Ok);
                decoded.finalize();
                const auto has = [&](std::string_view ifd, uint16_t tag) {
                    return !decoded.find_all(make_exif_tag_key_view(ifd, tag))
                                .empty();
                };
                EXPECT_TRUE(has("exififd", 0x829DU));
                EXPECT_EQ(has("ifd0", 0xC612U), dng || prepared == &scaffold);
                EXPECT_EQ(has("exififd", 0xA005U), prepared == &scaffold);
                EXPECT_EQ(has("interopifd", 1U), prepared == &scaffold);
            }
        }
    }

    TEST(MetadataRepeatEdit, DngXmpUsesOnlyVerifiedCameraIdentity)
    {
        const auto make_source = [](std::string_view make,
                                    std::string_view lens, Bytes* bytes,
                                    MetaStore* decoded) {
            const std::array fields {
                tiff_data(0xC612U, std::string_view("\x01\x04\0\0", 4U), 1U),
                MetadataAuthoringEntry {
                    make_exif_tag_key_view("ifd0", 0x010FU),
                    make_value_view_text(make, TextEncoding::Ascii) },
                MetadataAuthoringEntry {
                    make_exif_tag_key_view("ifd0", 0x0110U),
                    make_value_view_text("Matching Model",
                                         TextEncoding::Ascii) },
                MetadataAuthoringEntry {
                    make_exif_tag_key_view("exififd", 0xA434U),
                    make_value_view_text(lens, TextEncoding::Ascii) },
                MetadataAuthoringEntry {
                    make_exif_tag_key_view("exififd", 0xA435U),
                    make_value_view_text("UniqueSerial", TextEncoding::Ascii) },
                MetadataAuthoringEntry {
                    make_exif_tag_key_view("interopifd", 1U),
                    make_value_view_text("R03", TextEncoding::Ascii) },
                MetadataAuthoringEntry {
                    make_exif_tag_key_view("exififd", 0x9003U),
                    make_value_view_text("2026:12:25 12:34:56",
                                         TextEncoding::Ascii) },
            };
            MetaStore authored;
            ASSERT_TRUE(create_metadata_store(fields, &authored).ok());
            const auto size = serialize_exif_tiff(authored, {});
            ASSERT_EQ(size.status, ExifTiffSerializeStatus::OutputTruncated);
            bytes->resize(static_cast<size_t>(size.needed));
            ASSERT_EQ(serialize_exif_tiff(authored, *bytes).status,
                      ExifTiffSerializeStatus::Ok);
            ASSERT_EQ(decode_exif_tiff(*bytes, *decoded, {}, {}).status,
                      ExifDecodeStatus::Ok);
            decoded->finalize();
        };
        Bytes target, other;
        MetaStore camera, foreign;
        ASSERT_NO_FATAL_FAILURE(
            make_source("Studio", "Wide", &target, &camera));
        ASSERT_NO_FATAL_FAILURE(
            make_source("Different", "Tele", &other, &foreign));
        for (const bool same : { false, true }) {
            ExecutePreparedTransferSnapshotOptions options;
            options.prepare.target_format   = TransferTargetFormat::Dng;
            options.prepare.dng_target_mode = DngTargetMode::ExistingTarget;
            options.prepare.omit_personal   = true;
            options.execute.edit_requested  = true;
            options.execute.edit_apply      = true;
            const auto result = execute_prepared_transfer_snapshot(
                build_transfer_source_snapshot(same ? camera : foreign), target,
                options);
            ASSERT_EQ(result.execute.edit_apply.status, TransferStatus::Ok)
                << result.execute.edit_apply.message;
            const auto& bytes = result.prepared.bundle.generated_xmp_sidecar;
            ASSERT_FALSE(bytes.empty());
            const std::string_view packet(reinterpret_cast<const char*>(
                                              bytes.data()),
                                          bytes.size());
            EXPECT_NE(packet.find("Matching Model"), std::string_view::npos);
            EXPECT_EQ(packet.find(">Studio<") != std::string_view::npos, same);
            EXPECT_EQ(packet.find(">Wide<") != std::string_view::npos, same);
            EXPECT_EQ(packet.find("Different"), std::string_view::npos);
            EXPECT_EQ(packet.find(">Tele<"), std::string_view::npos);
            EXPECT_EQ(packet.find("UniqueSerial"), std::string_view::npos);
            MetaStore read;
            ASSERT_EQ(decode_exif_tiff(result.execute.edited_output, read, {},
                                       {})
                          .status,
                      ExifDecodeStatus::Ok);
            read.finalize();
            EXPECT_EQ(
                read.find_all(make_exif_tag_key_view("interopifd", 1U)).size(),
                1U);
        }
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

    TEST(MetadataRepeatEdit, CredentialsSurviveOnlyAnUnchangedTiff)
    {
        using namespace container_test;
        const auto read = [](const Bytes& data, size_t pos, size_t size,
                             bool be) {
            uint64_t value = 0;
            for (size_t i = 0; i < size; ++i) {
                const auto idx = pos + (be ? i : size - i - 1U);
                value = value * 256U + static_cast<uint8_t>(data.at(idx));
            }
            return static_cast<size_t>(value);
        };
        const auto manifests = [](const Bytes& data) {
            std::array<ContainerBlockRef, 12> refs {};
            const auto scan = scan_auto(data, refs);
            EXPECT_EQ(scan.status, ScanStatus::Ok);
            return std::count_if(refs.begin(), refs.end(), [](const auto& ref) {
                return ref.kind == ContainerBlockKind::Jumbf;
            });
        };
        for (const bool dng : { false, true }) {
            const auto format = dng ? TransferTargetFormat::Dng
                                    : TransferTargetFormat::Tiff;
            PreparedTransferBundle first;
            PreparedTransferBundle second;
            ASSERT_NO_FATAL_FAILURE(
                prepare_camera(format, "First", 0U, &first));
            ASSERT_NO_FATAL_FAILURE(
                prepare_camera(format, "Later", 0U, &second));
            for (const bool big : { false, true }) {
                for (const bool be : { false, true }) {
                    const TiffFixtureVariant layout { big, be, dng };
                    Bytes plain;
                    ASSERT_NO_FATAL_FAILURE(
                        expect_change(make_tiff_fixture(layout), first, &plain));
                    const size_t ptr = big ? 8U : 4U;
                    const size_t cw  = big ? 8U : 2U;
                    const size_t ew  = big ? 20U : 12U;
                    const auto root  = read(plain, ptr, ptr, be);
                    const auto count = read(plain, root, cw, be);
                    const auto end   = root + cw + count * ew;
                    ASSERT_EQ(read(plain, end, ptr, be), 0U);
                    for (const bool page : { false, true }) {
                        auto input        = plain;
                        const auto pos    = input.size();
                        const auto offset = encode_tiff_uint(pos, ptr, be);
                        std::copy_n(offset.begin(), ptr,
                                    input.begin() + (page ? end : ptr));
                        append_tiff_uint(&input, cw, page ? 1U : count + 1U,
                                         be);
                        if (!page)
                            input.insert(input.end(), plain.begin() + root + cw,
                                         plain.begin() + end);
                        append_tiff_entry(&input, layout, 0xCD41U, 7U, 16U, {},
                                          input.size() + ew + ptr);
                        append_tiff_uint(&input, ptr, 0U, be);
                        append_tiff_uint(&input, 4U, 16U, true);
                        append_tiff_uint(&input, 4U, 0x6A756D62U, true);
                        append_tiff_uint(&input, 8U, 0U, true);
                        ASSERT_EQ(manifests(input), 1);
                        ASSERT_NO_FATAL_FAILURE(expect_repeat(input, first));
                        Bytes edited;
                        ASSERT_NO_FATAL_FAILURE(
                            expect_change(input, second, &edited));
                        EXPECT_EQ(manifests(edited), 0);
                        const auto updated = read(edited, ptr, ptr, be);
                        const auto link    = updated + cw
                                          + read(edited, updated, cw, be) * ew;
                        EXPECT_EQ(read(edited, link, ptr, be), 0U);
                    }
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
