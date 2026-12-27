// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exif_tiff_decode.h"
#include "openmeta/exif_tiff_serialize.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/xmp_dump.h"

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

    static WireType tiff_wire(uint16_t code) noexcept
    {
        WireType type;
        type.family = WireFamily::Tiff;
        type.code   = code;
        return type;
    }

    static MetadataAuthoringEntry
    authoring_entry(const MetaKeyView& key, const MetaValueView& value,
                    WireType wire_type  = WireType {},
                    uint32_t wire_count = 0U) noexcept
    {
        MetadataAuthoringEntry entry;
        entry.key        = key;
        entry.value      = value;
        entry.wire_type  = wire_type;
        entry.wire_count = wire_count;
        return entry;
    }

    static std::string_view arena_text(const MetaStore& store,
                                       const MetaValue& value) noexcept
    {
        const std::span<const std::byte> bytes = store.arena().span(
            value.data.span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static bool has_issue(const MetadataValidationResult& result,
                          MetadataValidationIssueCode code) noexcept
    {
        for (const MetadataValidationIssue& issue : result.issues) {
            if (issue.code == code) {
                return true;
            }
        }
        return false;
    }

    static const PreparedTransferBlock*
    exif_block(const PreparedTransferBundle& bundle) noexcept
    {
        for (const PreparedTransferBlock& block : bundle.blocks) {
            if (block.kind == TransferBlockKind::Exif) {
                return &block;
            }
        }
        return nullptr;
    }

    static MetaStore make_datetime_store()
    {
        const std::array entries = {
            authoring_entry(make_exif_tag_key_view("ifd0", 0x010FU),
                            make_value_view_text("Example",
                                                 TextEncoding::Ascii)),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x0132U),
                            make_value_view_text("2026:09:01 12:34:56",
                                                 TextEncoding::Ascii)),
        };
        MetaStore store;
        const MetadataAuthoringResult result = create_metadata_store(entries,
                                                                     &store);
        EXPECT_EQ(result.status, MetadataAuthoringStatus::Ok);
        return store;
    }

    static MetadataValidationOptions
    target_options(MetadataTargetProfile profile)
    {
        MetadataValidationOptions options;
        options.context.has_dimensions         = true;
        options.context.width                  = 640U;
        options.context.height                 = 480U;
        options.context.has_samples_per_pixel  = true;
        options.context.samples_per_pixel      = 3U;
        options.target_profile.profile         = profile;
        options.target_profile.exif_version    = 300U;
        options.target_profile.has_color_space = true;
        options.target_profile.color_space     = 1U;
        return options;
    }

    static std::vector<MetadataAuthoringEntry>
    target_entries(MetadataTargetProfile profile)
    {
        static constexpr std::array version
            = { std::byte { '0' }, std::byte { '3' }, std::byte { '0' },
                std::byte { '0' } };
        static constexpr std::array components = {
            std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 0 }
        };
        static constexpr std::array<uint16_t, 3> bits        = { 8U, 8U, 8U };
        static constexpr std::array<uint16_t, 2> subsampling = { 2U, 2U };
        std::vector<MetadataAuthoringEntry> entries          = {
            authoring_entry(make_exif_tag_key_view("exififd", 0x9000U),
                                     make_value_view_bytes(version), tiff_wire(7U), 4U),
            authoring_entry(make_exif_tag_key_view("exififd", 0xA001U),
                                     make_value_view_u16(1U), tiff_wire(3U), 1U),
        };
        if (profile == MetadataTargetProfile::ExifJpeg) {
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("exififd", 0xA002U),
                                make_value_view_u32(640U), tiff_wire(4U), 1U));
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("exififd", 0xA003U),
                                make_value_view_u32(480U), tiff_wire(4U), 1U));
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("exififd", 0x9101U),
                                make_value_view_bytes(components),
                                tiff_wire(7U), 4U));
        } else {
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("ifd0", 0x0100U),
                                make_value_view_u32(640U), tiff_wire(4U), 1U));
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("ifd0", 0x0101U),
                                make_value_view_u32(480U), tiff_wire(4U), 1U));
            entries.push_back(authoring_entry(
                make_exif_tag_key_view("ifd0", 0x0102U),
                make_value_view_array(MetaElementType::U16,
                                      std::as_bytes(std::span(bits)), 3U),
                tiff_wire(3U), 3U));
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("ifd0", 0x0103U),
                                make_value_view_u16(1U), tiff_wire(3U), 1U));
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("ifd0", 0x0115U),
                                make_value_view_u16(3U), tiff_wire(3U), 1U));
            entries.push_back(authoring_entry(
                make_exif_tag_key_view("ifd0", 0x0106U),
                make_value_view_u16(
                    profile == MetadataTargetProfile::ExifTiffYCbCr ? 6U : 2U),
                tiff_wire(3U), 1U));
            if (profile == MetadataTargetProfile::ExifTiffRgbPlanar) {
                entries.push_back(
                    authoring_entry(make_exif_tag_key_view("ifd0", 0x011CU),
                                    make_value_view_u16(2U), tiff_wire(3U),
                                    1U));
            }
            if (profile == MetadataTargetProfile::ExifTiffYCbCr) {
                entries.push_back(authoring_entry(
                    make_exif_tag_key_view("ifd0", 0x0212U),
                    make_value_view_array(MetaElementType::U16,
                                          std::as_bytes(std::span(subsampling)),
                                          2U),
                    tiff_wire(3U), 2U));
            }
        }
        if (profile == MetadataTargetProfile::ExifJpeg
            || profile == MetadataTargetProfile::ExifTiffYCbCr) {
            entries.push_back(
                authoring_entry(make_exif_tag_key_view("ifd0", 0x0213U),
                                make_value_view_u16(1U), tiff_wire(3U), 1U));
        }
        return entries;
    }

    TEST(MetadataTargetIntegration, CreatesSerializesAndRevalidatesFourProfiles)
    {
        static constexpr std::array profiles = {
            MetadataTargetProfile::ExifJpeg,
            MetadataTargetProfile::ExifTiffRgbChunky,
            MetadataTargetProfile::ExifTiffRgbPlanar,
            MetadataTargetProfile::ExifTiffYCbCr,
        };
        for (MetadataTargetProfile profile : profiles) {
            SCOPED_TRACE(static_cast<unsigned>(profile));
            const auto entries = target_entries(profile);
            MetadataAuthoringOptions options;
            options.validation = target_options(profile);
            MetaStore store;
            ASSERT_TRUE(create_metadata_store(entries, &store, options).ok());
            ExifTiffSerializeOptions serialization;
            serialization.validation = options.validation;
            const auto measured = serialize_exif_tiff(store, {}, serialization);
            ASSERT_EQ(measured.status,
                      ExifTiffSerializeStatus::OutputTruncated);
            std::vector<std::byte> bytes(measured.needed);
            ASSERT_TRUE(serialize_exif_tiff(store, bytes, serialization).ok());
            MetaStore decoded;
            ASSERT_EQ(decode_exif_tiff(bytes, decoded, {}, {}).status,
                      ExifDecodeStatus::Ok);
            decoded.finalize();
            EXPECT_TRUE(validate_store(decoded, options.validation).ok());
        }
    }

    TEST(MetadataTargetIntegration,
         FailedConstructionAndSerializationPreserveOutputs)
    {
        const auto entries = target_entries(MetadataTargetProfile::ExifJpeg);
        MetadataAuthoringOptions options;
        options.validation = target_options(MetadataTargetProfile::ExifJpeg);
        MetaStore output   = make_datetime_store();
        const auto failed  = create_metadata_store(std::span(entries).first(
                                                      entries.size() - 1U),
                                                   &output, options);
        EXPECT_EQ(failed.status, MetadataAuthoringStatus::ValidationFailed);
        EXPECT_EQ(
            failed.validation_issue,
            MetadataValidationIssueCode::TargetProfileMissingRequiredField);
        EXPECT_EQ(output.entries().size(), 2U);
        EXPECT_EQ(arena_text(output, output.entry(0U).value), "Example");

        std::array<std::byte, 512> bytes;
        bytes.fill(std::byte { 0xA5 });
        const auto before = bytes;
        ExifTiffSerializeOptions serialization;
        serialization.validation = options.validation;
        const auto rejected = serialize_exif_tiff(output, bytes, serialization);
        EXPECT_EQ(rejected.status, ExifTiffSerializeStatus::InvalidMetadata);
        EXPECT_EQ(rejected.written, 0U);
        EXPECT_EQ(bytes, before);
        EXPECT_TRUE(serialize_exif_tiff(output, bytes).ok());
    }

    TEST(MetadataTargetIntegration, TypedEditValidatesWholeTransaction)
    {
        const auto entries = target_entries(MetadataTargetProfile::ExifJpeg);
        MetadataAuthoringOptions authoring;
        authoring.validation = target_options(MetadataTargetProfile::ExifJpeg);
        MetaStore base;
        ASSERT_TRUE(create_metadata_store(entries, &base, authoring).ok());
        MetadataTypedEditingOptions options;
        options.validation = authoring.validation;
        MetadataTypedEditingOperation removal;
        removal.kind      = MetadataEditingOperationKind::Remove;
        removal.entry.key = make_exif_tag_key_view("exififd", 0xA001U);
        MetadataTypedEditingOperation addition;
        addition.kind            = MetadataEditingOperationKind::Add;
        addition.entry           = authoring_entry(removal.entry.key,
                                                   make_value_view_u16(1U), tiff_wire(3U),
                                                   1U);
        MetaStore output         = make_datetime_store();
        const std::array invalid = { removal };
        EXPECT_EQ(edit_metadata_typed(base, invalid, &output, options).status,
                  MetadataTypedEditingStatus::ValidationFailed);
        EXPECT_EQ(output.entries().size(), 2U);
        const std::array repair = { removal, addition };
        ASSERT_TRUE(edit_metadata_typed(base, repair, &output, options).ok());
        EXPECT_TRUE(validate_store(output, options.validation).ok());
        EXPECT_EQ(base.find_all(removal.entry.key).size(), 1U);
    }

    TEST(MetadataTargetIntegration, PropagatesInteropAndStoragePolicies)
    {
        for (bool jpeg : { true, false }) {
            const auto profile = jpeg
                                     ? MetadataTargetProfile::ExifJpeg
                                     : MetadataTargetProfile::ExifTiffRgbChunky;
            auto entries       = target_entries(profile);
            MetadataAuthoringOptions options;
            options.validation = target_options(profile);
            if (jpeg) {
                options.validation.target_profile.interoperability
                    = MetadataTargetInteropIndex::R98;
                // Index authority does not imply an expected ColorSpace.
                options.validation.target_profile.has_color_space = false;
            } else {
                options.validation.target_profile.require_storage_tags = true;
            }
            MetaStore output = make_datetime_store();
            EXPECT_EQ(create_metadata_store(entries, &output, options).status,
                      MetadataAuthoringStatus::ValidationFailed);
            EXPECT_EQ(output.entries().size(), 2U);
            if (jpeg) {
                entries.push_back(authoring_entry(
                    make_exif_tag_key_view("interopifd", 0x0001U),
                    make_value_view_text("R98", TextEncoding::Ascii),
                    tiff_wire(2U), 4U));
            } else {
                entries.push_back(
                    authoring_entry(make_exif_tag_key_view("ifd0", 0x0116U),
                                    make_value_view_u32(480U), tiff_wire(4U),
                                    1U));
                entries.push_back(
                    authoring_entry(make_exif_tag_key_view("ifd0", 0x0111U),
                                    make_value_view_u32(65536U), tiff_wire(4U),
                                    1U));
                entries.push_back(
                    authoring_entry(make_exif_tag_key_view("ifd0", 0x0117U),
                                    make_value_view_u32(921600U), tiff_wire(4U),
                                    1U));
            }
            ASSERT_TRUE(create_metadata_store(entries, &output, options).ok());
            ExifTiffSerializeOptions serial;
            serial.validation   = options.validation;
            const auto measured = serialize_exif_tiff(output, {}, serial);
            ASSERT_EQ(measured.status,
                      ExifTiffSerializeStatus::OutputTruncated);
            std::vector<std::byte> bytes(measured.needed);
            ASSERT_TRUE(serialize_exif_tiff(output, bytes, serial).ok());
            MetaStore decoded;
            ASSERT_EQ(decode_exif_tiff(bytes, decoded, {}, {}).status,
                      ExifDecodeStatus::Ok);
            decoded.finalize();
            EXPECT_TRUE(validate_store(decoded, options.validation).ok());
        }
    }

    TEST(MetadataTargetIntegration, RejectsDisabledValidationAndInvalidContext)
    {
        const auto entries = target_entries(MetadataTargetProfile::ExifJpeg);
        MetadataAuthoringOptions options;
        options.validation = target_options(MetadataTargetProfile::ExifJpeg);
        options.validate   = false;
        MetaStore output   = make_datetime_store();
        EXPECT_EQ(create_metadata_store(entries, &output, options).status,
                  MetadataAuthoringStatus::InvalidOptions);
        ExifTiffSerializeOptions serialization;
        serialization.validation = options.validation;
        serialization.validate   = false;
        EXPECT_EQ(serialize_exif_tiff(output, {}, serialization).status,
                  ExifTiffSerializeStatus::InvalidOptions);
        options.validate                          = true;
        options.validation.context.has_dimensions = false;
        serialization.validate                    = true;
        serialization.validation                  = options.validation;
        EXPECT_EQ(create_metadata_store(entries, &output, options).status,
                  MetadataAuthoringStatus::InvalidOptions);
        EXPECT_EQ(serialize_exif_tiff(output, {}, serialization).status,
                  ExifTiffSerializeStatus::InvalidOptions);
        MetadataTypedEditingOptions editing;
        editing.validation = options.validation;
        EXPECT_EQ(edit_metadata_typed(output, {}, &output, editing).status,
                  MetadataTypedEditingStatus::InvalidOptions);
    }

    TEST(MetadataAuthoring, BuildsValidatedMixedStoreAndCopiesBorrowedData)
    {
        std::string make                             = "Example Camera";
        std::string gain                             = "1.25";
        const std::array<uint16_t, 2> cfa_repeat     = { 2U, 2U };
        const std::array<uint8_t, 4> cfa_pattern     = { 0U, 1U, 1U, 2U };
        const std::array<SRational, 2> private_curve = {
            SRational { -1, 2 },
            SRational { 3, 4 },
        };
        const std::array<std::byte, 4> dng_version = {
            std::byte { 1U },
            std::byte { 6U },
            std::byte { 0U },
            std::byte { 0U },
        };

        const std::array entries = {
            authoring_entry(make_exif_tag_key_view("ifd0", 0x0100U),
                            make_value_view_u32(4000U), tiff_wire(4U), 1U),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x0101U),
                            make_value_view_u32(3000U), tiff_wire(4U), 1U),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x010FU),
                            make_value_view_text(make, TextEncoding::Ascii),
                            tiff_wire(2U),
                            static_cast<uint32_t>(make.size() + 1U)),
            authoring_entry(make_exif_tag_key_view("exififd", 0x829AU),
                            make_value_view_urational(1U, 125U), tiff_wire(5U),
                            1U),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x828DU),
                            make_value_view_array(MetaElementType::U16,
                                                  std::as_bytes(
                                                      std::span<const uint16_t>(
                                                          cfa_repeat)),
                                                  2U),
                            tiff_wire(3U), 2U),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x828EU),
                            make_value_view_array(MetaElementType::U8,
                                                  std::as_bytes(
                                                      std::span<const uint8_t>(
                                                          cfa_pattern)),
                                                  4U),
                            tiff_wire(1U), 4U),
            authoring_entry(make_exif_tag_key_view("ifd0", 0xC612U),
                            make_value_view_bytes(dng_version), tiff_wire(1U),
                            4U),
            authoring_entry(make_exif_tag_key_view("ifd0", 0xF001U),
                            make_value_view_u16(7U)),
            authoring_entry(make_xmp_property_key_view(
                                "urn:example:capture:1.0/", "Gain[1]"),
                            make_value_view_text(gain, TextEncoding::Utf8)),
            authoring_entry(make_iptc_dataset_key_view(2U, 5U),
                            make_value_view_text("Frame", TextEncoding::Utf8)),
            authoring_entry(
                make_exif_tag_key_view("ifd0", 0xF002U),
                make_value_view_array(MetaElementType::SRational,
                                      std::as_bytes(std::span<const SRational>(
                                          private_curve)),
                                      2U),
                tiff_wire(10U), 2U),
        };

        MetadataAuthoringOptions options;
        options.validation.context.has_dimensions = true;
        options.validation.context.width          = 4000U;
        options.validation.context.height         = 3000U;
        MetaStore store;
        const MetadataAuthoringResult result
            = create_metadata_store(entries, &store, options);

        ASSERT_EQ(result.status, MetadataAuthoringStatus::Ok);
        EXPECT_EQ(result.entries_created, entries.size());
        EXPECT_TRUE(store.is_finalized());
        EXPECT_EQ(store.block_count(), 1U);
        ASSERT_EQ(store.entries().size(), entries.size());
        make[0] = 'X';
        gain[0] = '9';
        EXPECT_EQ(arena_text(store, store.entry(2U).value), "Example Camera");
        EXPECT_EQ(arena_text(store, store.entry(8U).value), "1.25");

        XmpPortableOptions xmp_options;
        xmp_options.include_exif         = false;
        xmp_options.include_iptc         = false;
        xmp_options.include_existing_xmp = true;
        xmp_options.existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        std::vector<std::byte> xmp(4096U);
        const XmpDumpResult xmp_result = dump_xmp_portable(store, xmp,
                                                           xmp_options);
        ASSERT_EQ(xmp_result.status, XmpDumpStatus::Ok);
        const std::string_view packet(reinterpret_cast<const char*>(xmp.data()),
                                      static_cast<size_t>(xmp_result.written));
        EXPECT_NE(packet.find("xmlns:omns1=\"urn:example:capture:1.0/\""),
                  std::string_view::npos);
        EXPECT_NE(packet.find("<omns1:Gain>"), std::string_view::npos);
        EXPECT_NE(packet.find("<rdf:Seq>"), std::string_view::npos);
        EXPECT_NE(packet.find("<rdf:li>1.25</rdf:li>"), std::string_view::npos);

        const ExifTiffSerializeResult measured = serialize_exif_tiff(store, {});
        ASSERT_EQ(measured.status, ExifTiffSerializeStatus::OutputTruncated);
        std::vector<std::byte> tiff(static_cast<size_t>(measured.needed));
        ASSERT_EQ(serialize_exif_tiff(store, tiff).status,
                  ExifTiffSerializeStatus::Ok);
        MetaStore decoded;
        ASSERT_EQ(decode_exif_tiff(tiff, decoded, {}, {}).status,
                  ExifDecodeStatus::Ok);
        decoded.finalize();
        const std::span<const EntryId> version = decoded.find_all(
            make_exif_tag_key_view("ifd0", 0xC612U));
        ASSERT_EQ(version.size(), 1U);
        EXPECT_EQ(decoded.entry(version.front()).origin.wire_type.family,
                  WireFamily::Tiff);
        EXPECT_EQ(decoded.entry(version.front()).origin.wire_type.code, 1U);
        const std::span<const EntryId> curve = decoded.find_all(
            make_exif_tag_key_view("ifd0", 0xF002U));
        ASSERT_EQ(curve.size(), 1U);
        const MetaValue& curve_value = decoded.entry(curve.front()).value;
        ASSERT_EQ(curve_value.kind, MetaValueKind::Array);
        ASSERT_EQ(curve_value.elem_type, MetaElementType::SRational);
        ASSERT_EQ(curve_value.count, 2U);
        const std::span<const std::byte> curve_bytes = decoded.arena().span(
            curve_value.data.span);
        ASSERT_EQ(curve_bytes.size(), sizeof(private_curve));
        std::array<SRational, 2> round_trip_curve {};
        std::copy(curve_bytes.begin(), curve_bytes.end(),
                  reinterpret_cast<std::byte*>(round_trip_curve.data()));
        EXPECT_EQ(round_trip_curve[0].numer, -1);
        EXPECT_EQ(round_trip_curve[0].denom, 2);
        EXPECT_EQ(round_trip_curve[1].numer, 3);
        EXPECT_EQ(round_trip_curve[1].denom, 4);
    }

    TEST(MetadataAuthoring, InvalidRequestDoesNotReplaceOutput)
    {
        MetaStore output              = make_datetime_store();
        const size_t original_entries = output.entries().size();
        const std::array invalid      = {
            authoring_entry(make_exif_tag_key_view("exififd", 0x829AU),
                                 make_value_view_urational(1U, 0U)),
        };
        const MetadataAuthoringResult result = create_metadata_store(invalid,
                                                                     &output);
        EXPECT_EQ(result.status, MetadataAuthoringStatus::ValidationFailed);
        EXPECT_EQ(result.failed_entry, 0U);
        EXPECT_EQ(result.validation_issue,
                  MetadataValidationIssueCode::RationalDenominatorZero);
        EXPECT_EQ(output.entries().size(), original_entries);
        EXPECT_EQ(arena_text(output, output.entry(1U).value),
                  "2026:09:01 12:34:56");

        MetadataAuthoringOptions invalid_options;
        invalid_options.validation.unknown_exif_tags
            = static_cast<MetadataUnknownTagPolicy>(0xFFU);
        EXPECT_EQ(
            create_metadata_store(invalid, &output, invalid_options).status,
            MetadataAuthoringStatus::InvalidOptions);
        EXPECT_EQ(output.entries().size(), original_entries);
    }

    TEST(MetadataValidation, ReportsSchemaDuplicateAndContextFailures)
    {
        const std::array entries = {
            authoring_entry(make_exif_tag_key_view("exififd", 0x010FU),
                            make_value_view_text("Wrong IFD",
                                                 TextEncoding::Ascii)),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x0100U),
                            make_value_view_u32(4000U)),
            authoring_entry(make_exif_tag_key_view("ifd0", 0x0100U),
                            make_value_view_u32(4000U)),
            authoring_entry(make_exif_tag_key_view("exififd", 0x829AU),
                            make_value_view_urational(1U, 0U)),
            authoring_entry(make_xmp_property_key_view("urn:example:test:1.0/",
                                                       "Bad[0]"),
                            make_value_view_text("x", TextEncoding::Utf8)),
        };
        MetadataAuthoringOptions authoring_options;
        authoring_options.validate = false;
        MetaStore store;
        ASSERT_EQ(
            create_metadata_store(entries, &store, authoring_options).status,
            MetadataAuthoringStatus::Ok);

        MetadataValidationOptions validation;
        validation.context.has_dimensions     = true;
        validation.context.width              = 3999U;
        validation.context.height             = 3000U;
        const MetadataValidationResult result = validate_store(store,
                                                               validation);
        EXPECT_EQ(result.status, MetadataValidationStatus::InvalidMetadata);
        EXPECT_TRUE(has_issue(result, MetadataValidationIssueCode::WrongIfd));
        EXPECT_TRUE(
            has_issue(result, MetadataValidationIssueCode::DuplicateSingleton));
        EXPECT_TRUE(
            has_issue(result,
                      MetadataValidationIssueCode::RationalDenominatorZero));
        EXPECT_TRUE(
            has_issue(result,
                      MetadataValidationIssueCode::InvalidXmpPropertyPath));
        EXPECT_TRUE(
            has_issue(result,
                      MetadataValidationIssueCode::ImageContextMismatch));
    }

    TEST(MetadataValidation, ReportsGenericKeyOriginAndStoreLimits)
    {
        MetaStore store;
        ASSERT_NE(store.add_block(BlockInfo {}), kInvalidBlockId);

        Entry malformed_key;
        malformed_key.key.kind                  = MetaKeyKind::BmffField;
        malformed_key.key.data.bmff_field.field = ByteSpan { 100U, 4U };
        malformed_key.value                     = make_u8(1U);
        malformed_key.origin.block              = 0U;
        ASSERT_NE(store.add_entry(malformed_key), kInvalidEntryId);

        Entry malformed_origin;
        malformed_origin.key          = make_comment_key();
        malformed_origin.value        = make_u8(2U);
        malformed_origin.origin.block = 9U;
        ASSERT_NE(store.add_entry(malformed_origin), kInvalidEntryId);
        store.finalize();

        const MetadataValidationResult structural = validate_store(store);
        EXPECT_EQ(structural.status, MetadataValidationStatus::InvalidMetadata);
        EXPECT_TRUE(
            has_issue(structural, MetadataValidationIssueCode::InvalidKey));
        EXPECT_TRUE(
            has_issue(structural, MetadataValidationIssueCode::InvalidOrigin));

        MetadataValidationOptions limited;
        limited.max_entries                     = 1U;
        const MetadataValidationResult resource = validate_store(store,
                                                                 limited);
        EXPECT_EQ(resource.status, MetadataValidationStatus::LimitExceeded);
        EXPECT_TRUE(has_issue(resource,
                              MetadataValidationIssueCode::StoreLimitExceeded));

        MetadataValidationOptions invalid;
        invalid.unknown_exif_tags = static_cast<MetadataUnknownTagPolicy>(
            0xFFU);
        EXPECT_EQ(validate_store(store, invalid).status,
                  MetadataValidationStatus::InvalidArgument);

        MetaStore reserve_limited;
        reserve_limited.constrain_resources(1U, 8U);
        reserve_limited.reserve(2U, 2U, 16U);
        EXPECT_TRUE(reserve_limited.resource_limit_exceeded());
    }

    TEST(MetadataValidation, AcceptsImageTagsInIndexedIfdsAndHonorsEntryOptions)
    {
        const std::array entries = {
            authoring_entry(make_exif_tag_key_view("subifd0", 0x0100U),
                            make_value_view_u32(4096U), tiff_wire(4U), 1U),
            authoring_entry(make_exif_tag_key_view("ifd1", 0x0101U),
                            make_value_view_u32(256U), tiff_wire(4U), 1U),
        };
        MetaStore store;
        ASSERT_EQ(create_metadata_store(entries, &store).status,
                  MetadataAuthoringStatus::Ok);
        EXPECT_TRUE(validate_store(store).ok());

        MetaStore building;
        const BlockId block = building.add_block(BlockInfo {});
        ASSERT_NE(block, kInvalidBlockId);
        Entry entry;
        entry.key          = make_comment_key();
        entry.value        = make_u8(1U);
        entry.origin.block = block;
        const EntryId id   = building.add_entry(entry);
        ASSERT_NE(id, kInvalidEntryId);

        MetadataValidationOptions options;
        options.require_finalized             = true;
        const MetadataValidationResult result = validate_entry(building, id,
                                                               options);
        EXPECT_EQ(result.status, MetadataValidationStatus::InvalidMetadata);
        EXPECT_TRUE(
            has_issue(result, MetadataValidationIssueCode::StoreNotFinalized));
    }

    TEST(ExifTiffSerialize, MeasuresWritesDeterministicallyAndRoundTrips)
    {
        MetaStore store                        = make_datetime_store();
        const ExifTiffSerializeResult measured = serialize_exif_tiff(store, {});
        ASSERT_EQ(measured.status, ExifTiffSerializeStatus::OutputTruncated);
        ASSERT_GT(measured.needed, 8U);
        EXPECT_EQ(measured.written, 0U);

        std::vector<std::byte> first(static_cast<size_t>(measured.needed));
        std::vector<std::byte> second(first.size());
        const ExifTiffSerializeResult first_result = serialize_exif_tiff(store,
                                                                         first);
        const ExifTiffSerializeResult second_result
            = serialize_exif_tiff(store, second);
        ASSERT_EQ(first_result.status, ExifTiffSerializeStatus::Ok);
        ASSERT_EQ(second_result.status, ExifTiffSerializeStatus::Ok);
        EXPECT_EQ(first_result.written, measured.needed);
        EXPECT_EQ(first, second);
        std::array<std::byte, 4> short_output {};
        const ExifTiffSerializeResult short_result
            = serialize_exif_tiff(store, short_output);
        EXPECT_EQ(short_result.status,
                  ExifTiffSerializeStatus::OutputTruncated);
        EXPECT_EQ(short_result.written, short_output.size());
        EXPECT_EQ(short_result.needed, measured.needed);
        EXPECT_TRUE(std::equal(short_output.begin(), short_output.end(),
                               first.begin()));
        ASSERT_GE(first.size(), 8U);
        EXPECT_EQ(first[0], std::byte { 'I' });
        EXPECT_EQ(first[1], std::byte { 'I' });
        EXPECT_EQ(first[2], std::byte { 42U });
        EXPECT_NE(first[0], std::byte { 'E' });

        MetaStore decoded;
        const ExifDecodeResult decoded_result = decode_exif_tiff(first, decoded,
                                                                 {}, {});
        ASSERT_EQ(decoded_result.status, ExifDecodeStatus::Ok);
        decoded.finalize();
        const std::span<const EntryId> make = decoded.find_all(
            make_exif_tag_key_view("ifd0", 0x010FU));
        ASSERT_EQ(make.size(), 1U);
        EXPECT_EQ(arena_text(decoded, decoded.entry(make.front()).value),
                  "Example");

        ExifTiffSerializeOptions invalid;
        invalid.makernote_policy = static_cast<ExifTiffMakerNotePolicy>(0xFFU);
        EXPECT_EQ(serialize_exif_tiff(store, {}, invalid).status,
                  ExifTiffSerializeStatus::InvalidOptions);
    }

    TEST(ExifTiffSerialize, SkipsPointersWithoutCopyingSourceOffsets)
    {
        MetaStore source;
        Entry entry;
        entry.key   = make_exif_tag_key(source.arena(), "ifd0", 0x0112U);
        entry.value = make_u16(6U);
        ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        // Only a page and a SubIFD survive. Their offsets are regenerated.
        for (const auto ifd : { "ifd1", "subifd4" }) {
            entry.key   = make_exif_tag_key(source.arena(), ifd, 0x0100U);
            entry.value = make_u32(240U);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        }
        struct Pointer {
            std::string_view ifd;
            uint16_t tag;
        };
        constexpr std::array pointers {
            Pointer { "ifd0", 0xA005U },    Pointer { "ifd0", 0x8290U },
            Pointer { "ifd1", 0x014AU },    Pointer { "ifd1", 0x8769U },
            Pointer { "subifd4", 0x8825U }, Pointer { "gpsifd", 0x8769U },
            Pointer { "exififd", 0x8825U }, Pointer { "interopifd", 0xA005U },
        };
        for (const auto& pointer : pointers) {
            entry.key   = make_exif_tag_key(source.arena(), pointer.ifd,
                                            pointer.tag);
            entry.value = make_u32(4800U);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        }
        source.finalize();
        ExifTiffSerializeOptions options;
        options.validate        = false;
        options.include_subifds = true;
        std::array<std::byte, 512> bytes {};
        const auto result = serialize_exif_tiff(source, bytes, options);
        ASSERT_TRUE(result.ok());
        EXPECT_EQ(result.entries_serialized, 3U);
        EXPECT_EQ(result.entries_skipped, pointers.size());
        MetaStore decoded;
        ASSERT_EQ(decode_exif_tiff(std::span(bytes).first(result.written),
                                   decoded, {}, {})
                      .status,
                  ExifDecodeStatus::Ok);
        decoded.finalize();
        EXPECT_EQ(decoded.entries().size(), 4U);
        EXPECT_EQ(
            decoded.find_all(make_exif_tag_key_view("ifd0", 0x014AU)).size(),
            1U);
        EXPECT_EQ(
            decoded.find_all(make_exif_tag_key_view("ifd1", 0x0100U)).size(),
            1U);
        EXPECT_EQ(
            decoded.find_all(make_exif_tag_key_view("subifd0", 0x0100U)).size(),
            1U);
    }

    TEST(ExifTiffSerialize, SparseDirectoriesMatchTheirCompactNumericOrder)
    {
        // Missing ordinal numbers do not create empty pages. The final two
        // values belong to the same large page and stay in one directory.
        constexpr std::array<std::string_view, 5> sparse { "subifd4294967295",
                                                           "ifd7", "subifd2",
                                                           "ifd4294967295",
                                                           "ifd4294967295" };
        constexpr std::array<std::string_view, 5> compact { "subifd1", "ifd1",
                                                            "subifd0", "ifd2",
                                                            "ifd2" };
        ExifTiffSerializeOptions options;
        options.validate         = false;
        options.include_subifds  = true;
        options.max_output_bytes = 256U;
        std::array<std::byte, 256> reference {};
        for (const auto& names : { compact, sparse }) {
            MetaStore source;
            for (uint32_t i = 0U; i < names.size(); ++i) {
                Entry entry;
                entry.key   = make_exif_tag_key(source.arena(), names[i],
                                              i == 4U ? 0x0101U : 0x0100U);
                entry.value = make_u32(100U + i);
                ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            }
            source.finalize();
            std::array<std::byte, 256> actual {};
            const auto result = serialize_exif_tiff(source, actual, options);
            ASSERT_TRUE(result.ok());
            EXPECT_EQ(result.entries_serialized, 5U);
            EXPECT_EQ(result.entries_skipped, 0U);
            if (names == compact)
                reference = actual;
            else
                EXPECT_EQ(actual, reference);
        }
    }

    TEST(ExifTiffSerialize, SerializedEmptyDatesAreNotSkipped)
    {
        MetaStore source;
        for (const auto ifd : { "ifd0", "ifd1" }) {
            Entry entry;
            entry.key   = make_exif_tag_key(source.arena(), ifd, 0x0132U);
            entry.value = make_bytes(source.arena(), {});
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        }
        source.finalize();
        ExifTiffSerializeOptions options;
        options.validate = false;
        std::array<std::byte, 96> bytes {};
        const auto result = serialize_exif_tiff(source, bytes, options);
        ASSERT_TRUE(result.ok());
        EXPECT_EQ(result.entries_serialized, 2U);
        EXPECT_EQ(result.entries_skipped, 0U);
    }

    TEST(ExifTiffSerialize, JpegHonorsIfd0MakerNoteWithDecodedFields)
    {
        constexpr std::array note { std::byte { 'N' }, std::byte { 'O' },
                                    std::byte { 'T' }, std::byte { 'E' },
                                    std::byte { 1U },  std::byte { 2U } };
        MetaStore source;
        Entry entry;
        entry.key   = make_exif_tag_key(source.arena(), "ifd0", 0x927CU);
        entry.value = make_bytes(source.arena(), note);
        ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        entry.key   = make_exif_tag_key(source.arena(), "mk_example", 0x0001U);
        entry.value = make_u16(7U);
        ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        entry.key   = make_exif_tag_key(source.arena(), "ifd0", 0x010FU);
        entry.value = make_text(source.arena(), "Example", TextEncoding::Ascii);
        ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
        source.finalize();
        const auto safety = transfer_safety_audit_from_store(
            source, TransferSafetyMode::CompatibleFile);
        EXPECT_EQ(safety.source_makernotes, 1U);
        EXPECT_EQ(makernote_layout_transfer_audit_from_store(source)
                      .raw_payload_count,
                  0U);
        for (const bool keep : { false, true }) {
            PrepareTransferRequest request;
            request.include_xmp_app1  = false;
            request.profile.makernote = keep ? TransferPolicyAction::Keep
                                             : TransferPolicyAction::Drop;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(source, request, &bundle).status,
                TransferStatus::Ok);
            ASSERT_EQ(bundle.blocks.size(), 1U);
            MetaStore decoded;
            ASSERT_EQ(decode_exif_tiff(
                          std::span(bundle.blocks[0].payload).subspan(6U),
                          decoded, {}, {})
                          .status,
                      ExifDecodeStatus::Ok);
            decoded.finalize();
            const auto ids = decoded.find_all(
                make_exif_tag_key_view("ifd0", 0x927CU));
            ASSERT_EQ(ids.size(), keep ? 1U : 0U);
            if (keep) {
                const auto raw = decoded.arena().span(
                    decoded.entry(ids[0]).value.data.span);
                EXPECT_TRUE(std::equal(raw.begin(), raw.end(), note.begin(),
                                       note.end()));
            }
        }
    }

    TEST(ExifTiffSerialize, AppliesOpaqueMakerNotePolicyAndOutputLimit)
    {
        const std::array<std::byte, 6> maker_note = {
            std::byte { 'V' }, std::byte { 'E' }, std::byte { 'N' },
            std::byte { 'D' }, std::byte { 'O' }, std::byte { 'R' },
        };
        const std::array entries = {
            authoring_entry(make_exif_tag_key_view("ifd0", 0x010FU),
                            make_value_view_text("Example",
                                                 TextEncoding::Ascii)),
            authoring_entry(make_exif_tag_key_view("exififd", 0x927CU),
                            make_value_view_bytes(maker_note), tiff_wire(7U),
                            static_cast<uint32_t>(maker_note.size())),
        };
        MetaStore store;
        ASSERT_EQ(create_metadata_store(entries, &store).status,
                  MetadataAuthoringStatus::Ok);

        const ExifTiffSerializeResult dropped = serialize_exif_tiff(store, {});
        ASSERT_EQ(dropped.status, ExifTiffSerializeStatus::OutputTruncated);
        std::vector<std::byte> dropped_bytes(
            static_cast<size_t>(dropped.needed));
        ASSERT_EQ(serialize_exif_tiff(store, dropped_bytes).status,
                  ExifTiffSerializeStatus::Ok);
        MetaStore dropped_store;
        ASSERT_EQ(decode_exif_tiff(dropped_bytes, dropped_store, {}, {}).status,
                  ExifDecodeStatus::Ok);
        dropped_store.finalize();
        EXPECT_TRUE(
            dropped_store.find_all(make_exif_tag_key_view("exififd", 0x927CU))
                .empty());

        ExifTiffSerializeOptions preserve;
        preserve.makernote_policy = ExifTiffMakerNotePolicy::PreserveOpaque;
        const ExifTiffSerializeResult measured = serialize_exif_tiff(store, {},
                                                                     preserve);
        ASSERT_EQ(measured.status, ExifTiffSerializeStatus::OutputTruncated);
        EXPECT_GT(measured.needed, dropped.needed);
        std::vector<std::byte> preserved(static_cast<size_t>(measured.needed));
        ASSERT_EQ(serialize_exif_tiff(store, preserved, preserve).status,
                  ExifTiffSerializeStatus::Ok);
        MetaStore preserved_store;
        ASSERT_EQ(decode_exif_tiff(preserved, preserved_store, {}, {}).status,
                  ExifDecodeStatus::Ok);
        preserved_store.finalize();
        EXPECT_EQ(preserved_store
                      .find_all(make_exif_tag_key_view("exififd", 0x927CU))
                      .size(),
                  1U);

        preserve.max_output_bytes = measured.needed - 1U;
        EXPECT_EQ(serialize_exif_tiff(store, {}, preserve).status,
                  ExifTiffSerializeStatus::LimitExceeded);
    }

    TEST(ExifTiffSerialize, TransferWrappersUseCanonicalPayloadAndPatchOffsets)
    {
        const MetaStore store                  = make_datetime_store();
        const ExifTiffSerializeResult measured = serialize_exif_tiff(store, {});
        ASSERT_EQ(measured.status, ExifTiffSerializeStatus::OutputTruncated);
        std::vector<std::byte> canonical(static_cast<size_t>(measured.needed));
        ASSERT_EQ(serialize_exif_tiff(store, canonical).status,
                  ExifTiffSerializeStatus::Ok);

        struct TargetCase final {
            TransferTargetFormat target = TransferTargetFormat::Jpeg;
            size_t prefix               = 0U;
            bool inject_dng_version     = false;
        };
        static constexpr std::array targets = {
            TargetCase { TransferTargetFormat::Jpeg, 6U, false },
            TargetCase { TransferTargetFormat::Tiff, 6U, false },
            TargetCase { TransferTargetFormat::Dng, 6U, true },
            TargetCase { TransferTargetFormat::Png, 0U, false },
            TargetCase { TransferTargetFormat::Webp, 0U, false },
            TargetCase { TransferTargetFormat::Jp2, 10U, false },
            TargetCase { TransferTargetFormat::Jxl, 10U, false },
            TargetCase { TransferTargetFormat::Heif, 10U, false },
            TargetCase { TransferTargetFormat::Avif, 10U, false },
            TargetCase { TransferTargetFormat::Cr3, 10U, false },
        };
        for (const TargetCase& target_case : targets) {
            std::vector<std::byte> expected = canonical;
            if (target_case.inject_dng_version) {
                ExifTiffSerializeOptions canonical_options;
                canonical_options.include_subifds            = true;
                canonical_options.inject_minimal_dng_version = true;
                const ExifTiffSerializeResult dng_measured
                    = serialize_exif_tiff(store, {}, canonical_options);
                ASSERT_EQ(dng_measured.status,
                          ExifTiffSerializeStatus::OutputTruncated);
                expected.resize(static_cast<size_t>(dng_measured.needed));
                ASSERT_EQ(serialize_exif_tiff(store, expected, canonical_options)
                              .status,
                          ExifTiffSerializeStatus::Ok);
            }
            PrepareTransferRequest request;
            request.target_format      = target_case.target;
            request.include_xmp_app1   = false;
            request.include_icc_app2   = false;
            request.include_iptc_app13 = false;
            PreparedTransferBundle bundle;
            const PrepareTransferResult prepared
                = prepare_metadata_for_target(store, request, &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok);
            const PreparedTransferBlock* block = exif_block(bundle);
            ASSERT_NE(block, nullptr);

            const size_t prefix = target_case.prefix;
            ASSERT_EQ(block->payload.size(), expected.size() + prefix);
            EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                                   block->payload.begin()
                                       + static_cast<ptrdiff_t>(prefix)));
            if (prefix >= 6U) {
                EXPECT_EQ(block->payload[prefix - 6U], std::byte { 'E' });
                EXPECT_EQ(block->payload[prefix - 5U], std::byte { 'x' });
                EXPECT_EQ(block->payload[prefix - 4U], std::byte { 'i' });
                EXPECT_EQ(block->payload[prefix - 3U], std::byte { 'f' });
            }
            ASSERT_EQ(bundle.time_patch_map.size(), 1U);
            const TimePatchSlot& slot = bundle.time_patch_map.front();
            static constexpr std::string_view kTimestamp = "2026:09:01 12:34:56";
            const auto timestamp_bytes = std::as_bytes(
                std::span(kTimestamp.data(), kTimestamp.size()));
            const auto timestamp = std::search(expected.begin(), expected.end(),
                                               timestamp_bytes.begin(),
                                               timestamp_bytes.end());
            ASSERT_NE(timestamp, expected.end());
            EXPECT_EQ(slot.byte_offset, static_cast<uint32_t>(prefix)
                                            + static_cast<uint32_t>(
                                                timestamp - expected.begin()));
        }
    }

}  // namespace
}  // namespace openmeta

namespace openmeta {
namespace {
    TEST(MetadataAuthoring, LensUnknownAperturesAreScopedToExactUnsignedSlots)
    {
        constexpr std::array<URational, 4> lens
            = { URational { 24U, 1U }, { 70U, 1U }, { 0U, 0U }, { 0U, 0U } };
        const std::array<MetaKeyView, 3> keys
            = { make_exif_tag_key_view("exififd", 0xa432U),
                make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                           "LensSpecification"),
                make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                           "LensSpecification") };
        for (const auto& key : keys) {
            const MetadataAuthoringEntry entry {
                key, make_value_view_array(MetaElementType::URational,
                                           std::as_bytes(std::span(lens)), 4U)
            };
            MetaStore store;
            ASSERT_TRUE(
                create_metadata_store(std::span(&entry, 1U), &store).ok());
            EXPECT_TRUE(validate_store(store).ok());
            for (size_t bad_index = 0U; bad_index < 4U; ++bad_index) {
                auto invalid       = lens;
                invalid[bad_index] = bad_index < 2U ? URational { 0U, 0U }
                                                    : URational { 1U, 0U };
                const MetadataAuthoringEntry bad {
                    key,
                    make_value_view_array(MetaElementType::URational,
                                          std::as_bytes(std::span(invalid)), 4U)
                };
                const auto result = create_metadata_store(std::span(&bad, 1U),
                                                          &store);
                EXPECT_EQ(result.status,
                          MetadataAuthoringStatus::ValidationFailed);
                EXPECT_EQ(result.validation_issue,
                          MetadataValidationIssueCode::RationalDenominatorZero);
                EXPECT_EQ(store.entries().size(), 1U);
            }
        }
        for (const auto ns :
             { "http://cipa.jp/exif/1.0/", "http://ns.adobe.com/exif/1.0/" }) {
            for (const auto path :
                 { "LensSpecification[3]", "LensSpecification[4]" }) {
                const MetadataAuthoringEntry entry {
                    make_xmp_property_key_view(ns, path),
                    make_value_view_urational(0U, 0U)
                };
                MetaStore store;
                ASSERT_TRUE(
                    create_metadata_store(std::span(&entry, 1U), &store).ok());
            }
        }
        const std::array<MetaKeyView, 6> wrong_keys
            = { make_exif_tag_key_view("ifd0", 0xa432U),
                make_exif_tag_key_view("exififd", 0x920aU),
                make_xmp_property_key_view("urn:custom", "LensSpecification"),
                make_xmp_property_key_view("http://cipa.jp/exif/1.0/", "Other"),
                make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                           "LensSpecification[1]"),
                make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                           "LensSpecification[03]") };
        for (const auto& key : wrong_keys) {
            for (bool array : { false, true }) {
                const MetadataAuthoringEntry entry {
                    key,
                    array
                        ? make_value_view_array(MetaElementType::URational,
                                                std::as_bytes(std::span(lens)),
                                                4U)
                        : make_value_view_urational(0U, 0U)
                };
                MetaStore store;
                const auto result = create_metadata_store(std::span(&entry, 1U),
                                                          &store);
                EXPECT_EQ(result.status,
                          MetadataAuthoringStatus::ValidationFailed);
                EXPECT_EQ(result.validation_issue,
                          MetadataValidationIssueCode::RationalDenominatorZero);
                EXPECT_EQ(store.entries().size(), 0U);
            }
        }
        for (const auto& key : keys) {
            const MetadataAuthoringEntry short_array {
                key,
                make_value_view_array(MetaElementType::URational,
                                      std::as_bytes(std::span(lens.data(), 3U)),
                                      3U)
            };
            MetaStore store;
            EXPECT_FALSE(
                create_metadata_store(std::span(&short_array, 1U), &store).ok());
            const std::array<SRational, 4> signed_lens
                = { SRational { 24, 1 }, { 70, 1 }, { 0, 0 }, { 0, 0 } };
            const MetadataAuthoringEntry signed_array {
                key,
                make_value_view_array(MetaElementType::SRational,
                                      std::as_bytes(std::span(signed_lens)), 4U)
            };
            EXPECT_FALSE(
                create_metadata_store(std::span(&signed_array, 1U), &store)
                    .ok());
        }
    }
}  // namespace
}  // namespace openmeta
