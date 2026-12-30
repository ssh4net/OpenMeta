// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exif_tiff_decode.h"
#include "openmeta/exr_adapter.h"
#include "openmeta/meta_edit.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/prepared_transfer_handoff.h"
#include "openmeta/random_access_source.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    static MetadataAuthoringEntry exif(uint16_t tag, MetaValueView value)
    {
        return { make_exif_tag_key_view("exififd", tag), value };
    }

    static MetadataAuthoringEntry exif_in(std::string_view ifd, uint16_t tag,
                                          std::string_view value)
    {
        return { make_exif_tag_key_view(ifd, tag),
                 make_value_view_text(value, TextEncoding::Ascii) };
    }

    static MetadataAuthoringEntry xmp_in(std::string_view schema,
                                         std::string_view path,
                                         std::string_view value)
    {
        return { make_xmp_property_key_view(schema, path),
                 make_value_view_text(value, TextEncoding::Ascii) };
    }

    static MetadataAuthoringEntry native(uint32_t part, std::string_view name,
                                         MetaValueView value)
    {
        return { make_exr_attribute_key_view(part, name), value };
    }

    static MetadataAuthoringEntry xmp(std::string_view name,
                                      std::string_view value)
    {
        return { make_xmp_property_key_view("https://example.test/renderer/",
                                            name),
                 make_value_view_text(value, TextEncoding::Utf8) };
    }

    struct ScalarXmpField final {
        std::string_view schema;
        std::string_view path;
        std::string_view value;
    };

    static MetaStore
    xmp_scalar_store(std::initializer_list<ScalarXmpField> fields)
    {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        for (const ScalarXmpField& field : fields) {
            Entry entry;
            entry.key   = make_xmp_property_key(store.arena(), field.schema,
                                                field.path);
            entry.value = make_text(store.arena(), field.value,
                                    TextEncoding::Utf8);
            entry.origin.block      = block;
            entry.origin.wire_type  = WireType { WireFamily::Other, 0U };
            entry.origin.wire_count = static_cast<uint32_t>(field.value.size());
            (void)store.add_entry(entry);
        }
        store.finalize();
        return store;
    }

    static MetaValueView fp(float value)
    {
        return make_value_view_f32_bits(std::bit_cast<uint32_t>(value));
    }

    static PrepareTransferRequest fresh(MetadataTargetProfile profile)
    {
        const bool jpeg  = profile == MetadataTargetProfile::ExifJpeg;
        const bool ycbcr = profile == MetadataTargetProfile::ExifTiffYCbCr;
        PrepareTransferRequest request;
        request.include_xmp_app1          = false;
        request.target_format             = jpeg ? TransferTargetFormat::Jpeg
                                                 : TransferTargetFormat::Tiff;
        request.exif_requirements.profile = profile;
        request.exif_requirements.version = 300U;
        if (jpeg || ycbcr)
            request.exif_requirements.ycbcr_positioning = 1U;
        if (ycbcr)
            request.exif_requirements.ycbcr_subsampling = { 2U, 1U };
        auto& spec                 = request.target_image_spec;
        spec.has_dimensions        = true;
        spec.width                 = 640U;
        spec.height                = 480U;
        spec.has_samples_per_pixel = true;
        spec.samples_per_pixel     = 3U;
        spec.has_exif_color_space  = true;
        spec.exif_color_space      = 1U;
        spec.bits_per_sample_count = 1U;
        spec.bits_per_sample[0]    = 8U;
        if (!jpeg) {
            spec.has_compression                = true;
            spec.compression                    = 1U;
            spec.has_photometric_interpretation = true;
            spec.photometric_interpretation     = ycbcr ? 6U : 2U;
            spec.has_planar_configuration       = true;
            spec.planar_configuration
                = profile == MetadataTargetProfile::ExifTiffRgbPlanar ? 2U : 1U;
        }
        return request;
    }

    static PrepareTransferRequest
    structured_exif_request(TransferLossPolicy policy)
    {
        PrepareTransferRequest request;
        request.target_format     = TransferTargetFormat::Tiff;
        request.include_exif_app1 = true;
        request.include_xmp_app1  = false;
        request.loss_policy       = policy;
        return request;
    }

    static void read_exif(const PreparedTransferBundle& bundle, MetaStore* out)
    {
        const auto block = std::find_if(bundle.blocks.begin(),
                                        bundle.blocks.end(), [](const auto& b) {
                                            return b.kind
                                                   == TransferBlockKind::Exif;
                                        });
        ASSERT_NE(block, bundle.blocks.end());
        auto wire = std::span<const std::byte>(block->payload);
        if (bundle.target_format == TransferTargetFormat::Tiff
            || bundle.target_format == TransferTargetFormat::Jpeg) {
            ASSERT_GT(wire.size(), 6U);
            EXPECT_EQ(std::string_view(
                          reinterpret_cast<const char*>(wire.data()), 6U),
                      std::string_view("Exif\0\0", 6U));
            wire = wire.subspan(6U);
        }
        ASSERT_EQ(decode_exif_tiff(wire, *out, {}, {}).status,
                  ExifDecodeStatus::Ok);
        out->finalize();
    }

    static EntryId add_exif_projection_value(
        MetaStore* store, uint16_t tag, MetaValue value, WireType wire_type,
        uint32_t wire_count, EntryFlags flags = EntryFlags::None,
        BlockId block = kInvalidBlockId, std::string_view ifd = "exififd")
    {
        if (!store || store->is_finalized())
            return kInvalidEntryId;
        Entry entry;
        entry.key               = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value             = value;
        entry.flags             = flags;
        entry.origin.block      = block;
        entry.origin.wire_type  = wire_type;
        entry.origin.wire_count = wire_count;
        return store->add_entry(entry);
    }

    static EntryId add_undefined_exif_entry(MetaStore* store, uint16_t tag,
                                            std::span<const std::byte> payload,
                                            EntryFlags flags = EntryFlags::None,
                                            uint16_t wire_type = 7U)
    {
        if (!store || store->is_finalized())
            return kInvalidEntryId;
        return add_exif_projection_value(store, tag,
                                         make_bytes(store->arena(), payload),
                                         { WireFamily::Tiff, wire_type },
                                         static_cast<uint32_t>(payload.size()),
                                         flags);
    }

    static EntryId add_ifd0_description(MetaStore* store)
    {
        if (!store || store->is_finalized())
            return kInvalidEntryId;
        Entry entry;
        entry.key   = make_exif_tag_key(store->arena(), "ifd0", 0x010EU);
        entry.value = make_text(store->arena(), "ok", TextEncoding::Ascii);
        entry.origin.block      = store->add_block(BlockInfo {});
        entry.origin.wire_type  = { WireFamily::Tiff, 2U };
        entry.origin.wire_count = 3U;
        return store->add_entry(entry);
    }

    static bool report_has_exif_omission(const TransferPropertyReport& report,
                                         EntryId source_entry)
    {
        for (const TransferPropertyOmission& item : report.details) {
            if (item.source_entry == source_entry
                && item.route == TransferPropertyRoute::Exif)
                return true;
        }
        return false;
    }

    static std::span<const std::byte> wire_bytes(std::string_view text)
    {
        return std::as_bytes(std::span(text));
    }

    // Classic TIFF with a four-row DCS directory at 80. The string has
    // no terminator. An optional opaque note pins the output byte order.
    struct KodakDcsFixture final {
        std::array<std::byte, 200U> data {};
        bool little;

        void put(size_t offset, uint32_t value, size_t width)
        {
            ASSERT_LE(offset + width, data.size());
            for (size_t i = 0; i < width; ++i) {
                const size_t index   = little ? i : width - 1U - i;
                data[offset + index] = static_cast<std::byte>(value & 0xFFU);
                value >>= 8U;
            }
        }

        void row(size_t pos, uint16_t tag, uint16_t type, uint32_t count,
                 uint32_t value)
        {
            put(pos, tag, 2U);
            put(pos + 2U, type, 2U);
            put(pos + 4U, count, 4U);
            put(pos + 8U, value, 4U);
        }

        explicit KodakDcsFixture(bool le, bool anchor = false)
            : little(le)
        {
            data[0] = data[1] = le ? std::byte { 'I' } : std::byte { 'M' };
            put(2U, 42U, 2U);
            put(4U, 8U, 4U);
            put(8U, anchor ? 4U : 3U, 2U);
            row(10U, 0x0112U, 3U, 1U, 0U);
            put(18U, 1U, 2U);
            row(22U, 0x0131U, 2U, 4U, 0U);
            const auto software = wire_bytes("DCS");
            std::copy(software.begin(), software.end(), data.begin() + 30);
            row(34U, 0x8290U, 4U, 1U, 80U);

            put(80U, 4U, 2U);
            row(82U, 0U, 1U, 4U, 0x01020304U);
            row(94U, 0x03F1U, 2U, 5U, 134U);
            row(106U, 0x0CE6U, 4U, 1U, 0x12345678U);
            row(118U, 0x0CE7U, 4U, 2U, 140U);
            const auto ascii = wire_bytes("KODAK");
            std::copy(ascii.begin(), ascii.end(), data.begin() + 134);
            put(140U, 0x11223344U, 4U);
            put(144U, 0x55667788U, 4U);
            if (anchor) {
                row(46U, 0x8769U, 4U, 1U, 148U);
                put(148U, 1U, 2U);
                row(150U, 0x927CU, 7U, 8U, 192U);
                const auto note = wire_bytes("NOTE1234");
                std::copy(note.begin(), note.end(), data.begin() + 192);
            }
        }

        MetaStore decode(bool finalize = true) const
        {
            MetaStore store;
            ExifDecodeOptions options;
            options.decode_makernote = true;
            EXPECT_EQ(decode_exif_tiff(data, store, {}, options).status,
                      ExifDecodeStatus::Ok);
            if (finalize)
                store.finalize();
            return store;
        }
    };

    static void expect_no_kodak_link(const MetaStore& source,
                                     PrepareTransferRequest request = {})
    {
        request.include_xmp_app1 = false;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        MetaStore output;
        read_exif(bundle, &output);
        EXPECT_TRUE(
            output.find_all(make_exif_tag_key_view("ifd0", 0x8290U)).empty());
    }

    static void expect_exact_undefined_value(
        const PreparedTransferBundle& bundle, uint16_t tag,
        std::span<const std::byte> payload, bool retained)
    {
        MetaStore decoded;
        read_exif(bundle, &decoded);
        const auto ids = decoded.find_all(
            make_exif_tag_key_view("exififd", tag));
        ASSERT_EQ(ids.size(), retained ? 1U : 0U);
        if (!retained)
            return;
        const Entry& actual = decoded.entry(ids.front());
        ASSERT_EQ(actual.value.kind, MetaValueKind::Bytes);
        const auto value = decoded.arena().span(actual.value.data.span);
        EXPECT_TRUE(std::equal(value.begin(), value.end(), payload.begin(),
                               payload.end()));
    }

    static void expect_big_endian_comment_with_ambiguous_version(
        std::span<const std::byte> payload, bool expected_retained)
    {
        const auto valid_version = wire_bytes("0300");
        MetaStore source;
        const EntryId comment_id
            = add_undefined_exif_entry(&source, 0x9286U, payload,
                                       EntryFlags::ValueBigEndian);
        ASSERT_NE(comment_id, kInvalidEntryId);
        ASSERT_NE(add_undefined_exif_entry(&source, 0x9000U, valid_version),
                  kInvalidEntryId);
        ASSERT_NE(add_undefined_exif_entry(&source, 0x9000U, valid_version),
                  kInvalidEntryId);
        source.finalize();

        PrepareTransferRequest request;
        request.target_format     = TransferTargetFormat::Tiff;
        request.include_exif_app1 = true;
        request.include_xmp_app1  = false;
        request.loss_policy       = TransferLossPolicy::Report;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(report_has_exif_omission(result.property_report, comment_id),
                  !expected_retained);
        expect_exact_undefined_value(bundle, 0x9286U, payload,
                                     expected_retained);
    }

    static void expect_structured_exif_transfer_policy(
        uint16_t tag, std::span<const std::byte> payload,
        TransferLossPolicy policy, bool expected_retained,
        uint16_t wire_type = 7U)
    {
        MetaStore source;
        const EntryId source_id
            = add_undefined_exif_entry(&source, tag, payload, EntryFlags::None,
                                       wire_type);
        ASSERT_NE(source_id, kInvalidEntryId) << "tag=" << tag;
        source.finalize();

        PrepareTransferRequest request = fresh(
            MetadataTargetProfile::ExifTiffRgbChunky);
        request.loss_policy = policy;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        if (!expected_retained) {
            EXPECT_EQ(result.status, TransferStatus::InvalidArgument)
                << "tag=" << tag << " policy=" << static_cast<int>(policy)
                << " message=" << result.message;
            EXPECT_EQ(result.code,
                      PrepareTransferCode::RequestedMetadataNotSerializable)
                << "tag=" << tag;
            EXPECT_TRUE(bundle.blocks.empty());
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
            return;
        }

        ASSERT_EQ(result.status, TransferStatus::Ok)
            << "tag=" << tag << " policy=" << static_cast<int>(policy)
            << " message=" << result.message;
        EXPECT_FALSE(report_has_exif_omission(result.property_report, source_id))
            << "tag=" << tag;
        expect_exact_undefined_value(bundle, tag, payload, true);
    }

    static void expect_structured_exif_failure_cause(
        uint16_t tag, std::span<const std::byte> payload, EntryFlags flags,
        std::string_view cause)
    {
        MetaStore source;
        ASSERT_NE(add_ifd0_description(&source), kInvalidEntryId);
        const EntryId source_id = add_undefined_exif_entry(&source, tag,
                                                           payload, flags);
        ASSERT_NE(source_id, kInvalidEntryId);
        source.finalize();

        auto request = structured_exif_request(TransferLossPolicy::Strict);
        request.max_omission_details = 1U;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Unsupported) << result.message;
        ASSERT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        ASSERT_EQ(result.property_report.details.size(), 1U);
        EXPECT_EQ(result.property_report.details.front().source_entry,
                  source_id);
        if (cause.empty()) {
            EXPECT_EQ(result.message.find("[structured exif"),
                      std::string::npos);
            EXPECT_TRUE(bundle.blocks.empty());
            return;
        }
        const std::string expected = "[structured exif 0x"
                                     + std::string(tag == 0xA40BU   ? "a40b"
                                                   : tag == 0xA302U ? "a302"
                                                   : tag == 0xA20CU ? "a20c"
                                                   : tag == 0x8828U ? "8828"
                                                                    : "unknown")
                                     + " " + std::string(cause) + "]";
        EXPECT_NE(result.message.find(expected), std::string::npos);
        EXPECT_TRUE(bundle.blocks.empty());
    }

    static bool has_exif_tag(const MetaStore& store, uint16_t tag)
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind == MetaKeyKind::ExifTag
                && entry.key.data.exif_tag.tag == tag) {
                return true;
            }
        }
        return false;
    }

    TEST(MetadataProjection,
         BigEndianUserCommentNeedsUnambiguousVersionOnlyForBOMlessUnicode)
    {
        using namespace std::string_view_literals;
        for (const auto payload :
             { "ASCII\0\0\0AB"sv, "JIS\0\0\0\0\0AB"sv, "UNICODE\0\xFE\xFF\0A"sv,
               "UNICODE\0\xFF\xFE"
               "A\0"sv })
            expect_big_endian_comment_with_ambiguous_version(wire_bytes(payload),
                                                             true);
        // No BOM, or an incomplete code unit following a BOM.
        for (const auto payload : { "UNICODE\0\0A"sv, "UNICODE\0\xFE\xFF\0"sv })
            expect_big_endian_comment_with_ambiguous_version(wire_bytes(payload),
                                                             false);
    }

    TEST(MetadataProjection, NikonAliasesRequireAnUnchangedUniqueSourceRow)
    {
        enum class Change {
            Intact,
            Detached,
            WrongOrder,
            WrongType,
            WrongCount,
            WrongValue,
            DirtyOwner,
            DirtyAlias,
            MissingOwner,
            DuplicateOwner,
            DuplicateAlias,
            PrivateRecord,
            PrivateOffset,
            Authored,
            Truncated
        };
        using enum Change;
        for (const auto change :
             { Intact, Detached, WrongOrder, WrongType, WrongCount, WrongValue,
               DirtyOwner, DirtyAlias, MissingOwner, DuplicateOwner,
               DuplicateAlias, PrivateRecord, PrivateOffset, Authored,
               Truncated }) {
            SCOPED_TRACE(static_cast<int>(change));
            MetaStore store;
            Entry owner;
            owner.key   = make_exif_tag_key(store.arena(), "ifd1", 0x0202U);
            owner.value = make_u32(9U);
            owner.origin.block      = store.add_block(BlockInfo {});
            owner.origin.wire_type  = { WireFamily::Tiff, 4U };
            owner.origin.wire_count = 1U;
            if (change == DirtyOwner)
                owner.flags |= EntryFlags::Dirty;
            if (change != MissingOwner) {
                ASSERT_NE(store.add_entry(owner), kInvalidEntryId);
            }
            if (change == DuplicateOwner) {
                ASSERT_NE(store.add_entry(owner), kInvalidEntryId);
            }

            Entry alias = owner;
            alias.key   = make_exif_tag_key(store.arena(), "mk_nikon_preview_0",
                                            0x0202U);
            alias.flags = EntryFlags::Derived;
            switch (change) {
            case Detached:
                alias.origin.block = store.add_block(BlockInfo {});
                break;
            case WrongOrder: ++alias.origin.order_in_block; break;
            case WrongType: alias.origin.wire_type.code = 3U; break;
            case WrongCount: alias.origin.wire_count = 2U; break;
            case WrongValue: alias.value = make_u32(10U); break;
            case DirtyAlias: alias.flags |= EntryFlags::Dirty; break;
            case PrivateRecord: alias.maker_note_record = 14U; break;
            case PrivateOffset: alias.origin.maker_note_offset = 20U; break;
            case Authored: alias.flags = EntryFlags::None; break;
            case Truncated: alias.flags |= EntryFlags::Truncated; break;
            default: break;
            }
            const EntryId first = store.add_entry(alias);
            ASSERT_NE(first, kInvalidEntryId);
            if (change == DuplicateAlias) {
                ASSERT_NE(store.add_entry(alias), kInvalidEntryId);
            }
            store.finalize();
            const uint32_t unmatched = change == Intact           ? 0U
                                       : change == DuplicateAlias ? 2U
                                                                  : 1U;
            EXPECT_EQ(makernote_transfer_audit_from_store(store)
                          .decoded_only_entry_count,
                      unmatched);

            PrepareTransferRequest request;
            request.target_format        = TransferTargetFormat::Jpeg;
            request.profile.safety       = TransferSafetyMode::CompatibleFile;
            request.include_xmp_app1     = false;
            request.loss_policy          = TransferLossPolicy::Preserve;
            request.max_omission_details = 1U;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            EXPECT_EQ(result.property_report.omitted, unmatched);
            if (change == Intact) {
                EXPECT_EQ(result.status, TransferStatus::Ok) << result.message;
                continue;
            }
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                << result.message;
            ASSERT_EQ(result.property_report.details.size(), 1U);
            EXPECT_EQ(result.property_report.details[0].source_entry, first);
            EXPECT_FALSE(result.property_report.details[0].retained_elsewhere);
            EXPECT_TRUE(bundle.blocks.empty());
        }
    }

    TEST(MetadataProjection,
         StructuredExifShapeControlsStrictAndPreserveTransfer)
    {
        using namespace std::string_view_literals;
        // One OECF sample labelled N with a signed rational value of 1/1.
        const auto oecf        = wire_bytes("\1\0\1\0N\0\1\0\0\0\1\0\0\0"sv);
        const auto zero_denom  = wire_bytes("\1\0\1\0N\0\1\0\0\0\0\0\0\0"sv);
        const auto cfa         = wire_bytes("\2\0\1\0\0\1"sv);
        const auto reverse_cfa = wire_bytes("\0\2\0\1\0\1"sv);
        const auto settings    = wire_bytes("\1\0\1\0\xFF\xFE"
                                               "A\0\0\0"sv);
        const auto no_bom      = wire_bytes("\1\0\1\0A\0\0\0"sv);
        for (const auto policy :
             { TransferLossPolicy::Strict, TransferLossPolicy::Preserve }) {
            expect_structured_exif_transfer_policy(0x8828U, oecf, policy, true);
            expect_structured_exif_transfer_policy(0x8828U, zero_denom, policy,
                                                   false);
            expect_structured_exif_transfer_policy(0xA302U, cfa, policy, true);
            expect_structured_exif_transfer_policy(0xA302U, reverse_cfa, policy,
                                                   false);
            expect_structured_exif_transfer_policy(0xA302U, cfa.first(5U),
                                                   policy, false);
            expect_structured_exif_transfer_policy(0xA302U, cfa, policy, false,
                                                   2U);
            expect_structured_exif_transfer_policy(0xA40BU, settings, policy,
                                                   true);
            expect_structured_exif_transfer_policy(0xA40BU, no_bom, policy,
                                                   false);
        }
    }

    TEST(MetadataProjection,
         StructuredExifRefusalIncludesOneBoundedFailureCause)
    {
        using namespace std::string_view_literals;
        const auto no_bom = wire_bytes("\1\0\1\0A\0\0\0"sv);
        MetaStore source;
        ASSERT_NE(add_ifd0_description(&source), kInvalidEntryId);
        const EntryId source_id = add_undefined_exif_entry(&source, 0xA40BU,
                                                           no_bom);
        ASSERT_NE(source_id, kInvalidEntryId);
        source.finalize();

        for (const TransferLossPolicy policy :
             { TransferLossPolicy::Preserve, TransferLossPolicy::Strict,
               TransferLossPolicy::Exact }) {
            auto request                 = structured_exif_request(policy);
            request.max_omission_details = 1U;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            EXPECT_EQ(result.status, TransferStatus::Unsupported)
                << result.message;
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
            EXPECT_EQ(result.property_report.omitted, 1U);
            ASSERT_EQ(result.property_report.details.size(), 1U);
            const TransferPropertyOmission& omission
                = result.property_report.details.front();
            EXPECT_EQ(omission.source_entry, source_id);
            EXPECT_EQ(omission.reason, TransferOmissionReason::Unrepresentable);
            EXPECT_NE(omission.key.find("/0xa40b"), std::string::npos);
            EXPECT_NE(result.message.find(
                          "[structured exif 0xa40b bom-missing-or-invalid]"),
                      std::string::npos);
            EXPECT_TRUE(bundle.blocks.empty());
        }

        const auto short_header     = wire_bytes("\1\0\1"sv);
        const auto zero_dimensions  = wire_bytes("\0\0\1\0"sv);
        const auto invalid_utf16    = wire_bytes("\1\0\1\0\xFF\xFE\0\xD8"sv);
        const auto invalid_name     = wire_bytes("\1\0\1\0\xFF\0"sv);
        const auto wrong_order_cfa  = wire_bytes("\2\0\1\0\0\1"sv);
        const auto invalid_cfa      = wire_bytes("\1\0\1\0\x07"sv);
        const auto short_oecf       = wire_bytes("\1\0\1\0N\0\1\0\0\0"sv);
        const auto zero_denominator = wire_bytes(
            "\1\0\1\0N\0\1\0\0\0\0\0\0\0"sv);
        expect_structured_exif_failure_cause(0xA40BU, short_header,
                                             EntryFlags::None, "short-header");
        expect_structured_exif_failure_cause(0xA40BU, zero_dimensions,
                                             EntryFlags::None,
                                             "zero-dimensions");
        expect_structured_exif_failure_cause(0xA40BU, invalid_utf16,
                                             EntryFlags::None, "utf16-invalid");
        expect_structured_exif_failure_cause(0x8828U, invalid_name,
                                             EntryFlags::None, "invalid-name");
        expect_structured_exif_failure_cause(0xA302U, wrong_order_cfa,
                                             EntryFlags::ValueBigEndian,
                                             "cfa-length");
        expect_structured_exif_failure_cause(0xA302U, invalid_cfa,
                                             EntryFlags::None, "cfa-value");
        expect_structured_exif_failure_cause(0x8828U, short_oecf,
                                             EntryFlags::None, "table-size");
        expect_structured_exif_failure_cause(0xA20CU, zero_denominator,
                                             EntryFlags::None,
                                             "zero-denominator");

        // The diagnostic may recheck one value up to and including 64 KiB.
        // Both sizes must still fail the original shape check.
        std::vector<std::byte> large(64U * 1024U);
        expect_structured_exif_failure_cause(0xA40BU, large, EntryFlags::None,
                                             "zero-dimensions");
        large.push_back(std::byte { 0 });
        expect_structured_exif_failure_cause(0xA40BU, large, EntryFlags::None,
                                             {});

        MetaStore wrong_type_source;
        ASSERT_NE(add_ifd0_description(&wrong_type_source), kInvalidEntryId);
        Entry wrong_type;
        wrong_type.key = make_exif_tag_key(wrong_type_source.arena(), "exififd",
                                           0xA40BU);
        wrong_type.value             = make_u32(1U);
        wrong_type.origin.wire_type  = { WireFamily::Tiff, 3U };
        wrong_type.origin.wire_count = 1U;
        const EntryId wrong_type_id  = wrong_type_source.add_entry(wrong_type);
        ASSERT_NE(wrong_type_id, kInvalidEntryId);
        wrong_type_source.finalize();
        auto wrong_type_request = structured_exif_request(
            TransferLossPolicy::Strict);
        wrong_type_request.max_omission_details = 1U;
        PreparedTransferBundle wrong_type_bundle;
        const auto wrong_type_result
            = prepare_metadata_for_target(wrong_type_source, wrong_type_request,
                                          &wrong_type_bundle);
        ASSERT_EQ(wrong_type_result.status, TransferStatus::Unsupported)
            << wrong_type_result.message;
        EXPECT_NE(wrong_type_result.message.find(
                      "[structured exif 0xa40b wire-type]"),
                  std::string::npos);

        auto report_request = structured_exif_request(
            TransferLossPolicy::Report);
        report_request.max_omission_details = 1U;
        PreparedTransferBundle report_bundle;
        const auto report_result = prepare_metadata_for_target(source,
                                                               report_request,
                                                               &report_bundle);
        EXPECT_EQ(report_result.status, TransferStatus::Ok)
            << report_result.message;
        EXPECT_EQ(report_result.property_report.omitted, 1U);
        EXPECT_EQ(report_result.message.find("[structured exif"),
                  std::string::npos);

        auto request = structured_exif_request(TransferLossPolicy::Preserve);
        request.max_omission_details = 0U;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        EXPECT_EQ(result.status, TransferStatus::Unsupported) << result.message;
        EXPECT_EQ(result.property_report.omitted, 1U);
        EXPECT_TRUE(result.property_report.details.empty());
        EXPECT_EQ(result.message.find("[structured exif"), std::string::npos);
    }

    TEST(MetadataProjection,
         StructuredExifDiagnosticUsesFirstUnretainedDetailedCause)
    {
        using namespace std::string_view_literals;
        const auto no_bom           = wire_bytes("\1\0\1\0A\0\0\0"sv);
        const auto zero_denominator = wire_bytes(
            "\1\0\1\0N\0\1\0\0\0\0\0\0\0"sv);
        MetaStore source;
        ASSERT_NE(add_ifd0_description(&source), kInvalidEntryId);
        const EntryId first  = add_undefined_exif_entry(&source, 0xA40BU,
                                                        no_bom);
        const EntryId second = add_undefined_exif_entry(&source, 0x8828U,
                                                        zero_denominator);
        ASSERT_NE(first, kInvalidEntryId);
        ASSERT_NE(second, kInvalidEntryId);
        source.finalize();

        auto request = structured_exif_request(TransferLossPolicy::Strict);
        request.include_xmp_app1     = true;
        request.xmp_project_exif     = true;
        request.xmp_include_existing = false;
        request.max_omission_details = 8U;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Unsupported) << result.message;
        uint32_t first_routes = 0U;
        for (const TransferPropertyOmission& item :
             result.property_report.details) {
            if (item.source_entry == first)
                ++first_routes;
        }
        EXPECT_GE(first_routes, 2U);
        const size_t diagnostic = result.message.find("[structured exif");
        ASSERT_NE(diagnostic, std::string::npos) << result.message;
        EXPECT_EQ(result.message.find("[structured exif", diagnostic + 1U),
                  std::string::npos);
        EXPECT_NE(result.message.find("0xa40b bom-missing-or-invalid"),
                  std::string::npos);
        EXPECT_EQ(result.message.find("0x8828 zero-denominator"),
                  std::string::npos);
    }

    TEST(MetadataProjection,
         StructuredExifDiagnosticDoesNotReadBeyondTruncatedDetails)
    {
        using namespace std::string_view_literals;
        const auto no_bom = wire_bytes("\1\0\1\0A\0\0\0"sv);
        MetaStore source;
        ASSERT_NE(add_ifd0_description(&source), kInvalidEntryId);
        const BlockId block = source.add_block(BlockInfo {});
        Entry unknown_ifd;
        unknown_ifd.key   = make_exif_tag_key(source.arena(), "unmapped", 1U);
        unknown_ifd.value = make_text(source.arena(), "x", TextEncoding::Utf8);
        unknown_ifd.origin.block      = block;
        unknown_ifd.origin.wire_type  = { WireFamily::Other, 0U };
        unknown_ifd.origin.wire_count = 1U;
        const EntryId first           = source.add_entry(unknown_ifd);
        const EntryId second = add_undefined_exif_entry(&source, 0xA40BU,
                                                        no_bom);
        ASSERT_NE(first, kInvalidEntryId);
        ASSERT_NE(second, kInvalidEntryId);
        source.finalize();

        auto request = structured_exif_request(TransferLossPolicy::Preserve);
        request.max_omission_details = 1U;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Unsupported) << result.message;
        ASSERT_TRUE(result.property_report.truncated);
        ASSERT_EQ(result.property_report.details.size(), 1U);
        EXPECT_EQ(result.property_report.details.front().source_entry, first);
        EXPECT_EQ(result.message.find("[structured exif"), std::string::npos);
    }

    TEST(MetadataProjection,
         UserCommentRefusalReportsWrongTypeAndAmbiguousDuplicates)
    {
        static constexpr std::string_view kPrivateText
            = "private-user-comment-text";
        MetaStore wrong_type_source;
        ASSERT_NE(add_ifd0_description(&wrong_type_source), kInvalidEntryId);
        const EntryId wrong_type_id = add_exif_projection_value(
            &wrong_type_source, 0x9286U,
            make_text(wrong_type_source.arena(), kPrivateText,
                      TextEncoding::Ascii),
            { WireFamily::Tiff, 2U },
            static_cast<uint32_t>(kPrivateText.size() + 1U));
        ASSERT_NE(wrong_type_id, kInvalidEntryId);
        wrong_type_source.finalize();

        auto request = structured_exif_request(TransferLossPolicy::Strict);
        request.max_omission_details = 1U;
        PreparedTransferBundle wrong_type_bundle;
        const auto wrong_type_result
            = prepare_metadata_for_target(wrong_type_source, request,
                                          &wrong_type_bundle);
        ASSERT_EQ(wrong_type_result.status, TransferStatus::Unsupported)
            << wrong_type_result.message;
        ASSERT_EQ(wrong_type_result.property_report.details.size(), 1U);
        EXPECT_EQ(wrong_type_result.property_report.details.front().source_entry,
                  wrong_type_id);
        EXPECT_NE(wrong_type_result.message.find(
                      "[exif user-comment 0x9286 wire-type]"),
                  std::string::npos);
        EXPECT_EQ(wrong_type_result.message.find(kPrivateText),
                  std::string::npos);

        using namespace std::string_view_literals;
        const auto valid_comment = wire_bytes("ASCII\0\0\0comment"sv);
        MetaStore duplicate_source;
        ASSERT_NE(add_ifd0_description(&duplicate_source), kInvalidEntryId);
        ASSERT_NE(add_exif_projection_value(
                      &duplicate_source, 0x9286U,
                      make_text(duplicate_source.arena(), kPrivateText,
                                TextEncoding::Ascii),
                      { WireFamily::Tiff, 2U },
                      static_cast<uint32_t>(kPrivateText.size() + 1U)),
                  kInvalidEntryId);
        ASSERT_NE(add_undefined_exif_entry(&duplicate_source, 0x9286U,
                                           valid_comment),
                  kInvalidEntryId);
        duplicate_source.finalize();

        PreparedTransferBundle duplicate_bundle;
        const auto duplicate_result
            = prepare_metadata_for_target(duplicate_source, request,
                                          &duplicate_bundle);
        ASSERT_EQ(duplicate_result.status, TransferStatus::Unsupported)
            << duplicate_result.message;
        EXPECT_NE(duplicate_result.message.find(
                      "[exif user-comment 0x9286 duplicate]"),
                  std::string::npos);
        EXPECT_EQ(duplicate_result.message.find(kPrivateText),
                  std::string::npos);

        const auto malformed_comment = wire_bytes("UNICODE\0\xFE\xFF\xD8\0"sv);
        MetaStore malformed_source;
        ASSERT_NE(add_ifd0_description(&malformed_source), kInvalidEntryId);
        const EntryId malformed_id
            = add_undefined_exif_entry(&malformed_source, 0x9286U,
                                       malformed_comment,
                                       EntryFlags::ValueBigEndian);
        ASSERT_NE(malformed_id, kInvalidEntryId);
        malformed_source.finalize();

        PreparedTransferBundle malformed_bundle;
        const auto malformed_result
            = prepare_metadata_for_target(malformed_source, request,
                                          &malformed_bundle);
        ASSERT_EQ(malformed_result.status, TransferStatus::Unsupported)
            << malformed_result.message;
        ASSERT_EQ(malformed_result.property_report.details.size(), 1U);
        EXPECT_EQ(malformed_result.property_report.details.front().source_entry,
                  malformed_id);
        EXPECT_NE(malformed_result.message.find(
                      "[exif user-comment 0x9286 malformed-text]"),
                  std::string::npos);

        MetaStore authored_source;
        ASSERT_NE(add_ifd0_description(&authored_source), kInvalidEntryId);
        const EntryId authored_id = add_exif_projection_value(
            &authored_source, 0x9286U,
            make_bytes(authored_source.arena(), valid_comment),
            { WireFamily::Other, 0U },
            static_cast<uint32_t>(valid_comment.size()));
        ASSERT_NE(authored_id, kInvalidEntryId);
        authored_source.finalize();
        PreparedTransferBundle authored_bundle;
        const auto authored_result
            = prepare_metadata_for_target(authored_source, request,
                                          &authored_bundle);
        ASSERT_EQ(authored_result.status, TransferStatus::Ok)
            << authored_result.message;
        EXPECT_FALSE(report_has_exif_omission(authored_result.property_report,
                                              authored_id));
        EXPECT_EQ(authored_result.message.find("[exif user-comment"),
                  std::string::npos);

        request.max_omission_details = 0U;
        PreparedTransferBundle zero_detail_bundle;
        const auto zero_detail_result
            = prepare_metadata_for_target(wrong_type_source, request,
                                          &zero_detail_bundle);
        EXPECT_EQ(zero_detail_result.status, TransferStatus::Unsupported)
            << zero_detail_result.message;
        EXPECT_TRUE(zero_detail_result.property_report.details.empty());
        EXPECT_EQ(zero_detail_result.message.find("[exif user-comment"),
                  std::string::npos);
    }

    TEST(MetadataProjection,
         LearningOptOutRefusalReportsWrongTypeAndMalformedShape)
    {
        MetaStore wrong_type_source;
        ASSERT_NE(add_ifd0_description(&wrong_type_source), kInvalidEntryId);
        const EntryId wrong_type_id
            = add_exif_projection_value(&wrong_type_source, 0x9287U,
                                        make_u32(1U), { WireFamily::Tiff, 4U },
                                        1U);
        ASSERT_NE(wrong_type_id, kInvalidEntryId);
        wrong_type_source.finalize();

        auto request = structured_exif_request(TransferLossPolicy::Strict);
        request.max_omission_details = 1U;
        PreparedTransferBundle wrong_type_bundle;
        const auto wrong_type_result
            = prepare_metadata_for_target(wrong_type_source, request,
                                          &wrong_type_bundle);
        ASSERT_EQ(wrong_type_result.status, TransferStatus::Unsupported)
            << wrong_type_result.message;
        ASSERT_EQ(wrong_type_result.property_report.details.size(), 1U);
        EXPECT_EQ(wrong_type_result.property_report.details.front().source_entry,
                  wrong_type_id);
        EXPECT_NE(wrong_type_result.message.find(
                      "[exif learning-opt-out-in 0x9287 wire-type]"),
                  std::string::npos);

        using namespace std::string_view_literals;
        const auto invalid_default = wire_bytes("\1\0\1\0\0\0"sv);
        MetaStore malformed_source;
        ASSERT_NE(add_ifd0_description(&malformed_source), kInvalidEntryId);
        const EntryId malformed_id = add_undefined_exif_entry(&malformed_source,
                                                              0x9287U,
                                                              invalid_default);
        ASSERT_NE(malformed_id, kInvalidEntryId);
        malformed_source.finalize();

        PreparedTransferBundle malformed_bundle;
        const auto malformed_result
            = prepare_metadata_for_target(malformed_source, request,
                                          &malformed_bundle);
        ASSERT_EQ(malformed_result.status, TransferStatus::Unsupported)
            << malformed_result.message;
        ASSERT_EQ(malformed_result.property_report.details.size(), 1U);
        EXPECT_EQ(malformed_result.property_report.details.front().source_entry,
                  malformed_id);
        EXPECT_NE(malformed_result.message.find(
                      "[exif learning-opt-out-in 0x9287 default-usage]"),
                  std::string::npos);
        const std::string raw_payload("\1\0\1\0\0\0", 6U);
        EXPECT_EQ(malformed_result.message.find(raw_payload),
                  std::string::npos);
    }

    TEST(MetadataProjection, RequiredExifProfilesSurviveActualWireRoundTrip)
    {
        MetaStore empty;
        empty.finalize();
        for (const auto profile : { MetadataTargetProfile::ExifJpeg,
                                    MetadataTargetProfile::ExifTiffRgbChunky,
                                    MetadataTargetProfile::ExifTiffRgbPlanar,
                                    MetadataTargetProfile::ExifTiffYCbCr }) {
            SCOPED_TRACE(static_cast<int>(profile));
            auto request = fresh(profile);
            if (profile == MetadataTargetProfile::ExifTiffRgbPlanar)
                request.exif_requirements.version = 310U;
            request.loss_policy = TransferLossPolicy::Strict;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(empty, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_EQ(result.property_report.omitted, 0U);
            MetaStore decoded;
            read_exif(bundle, &decoded);
            MetadataValidationOptions checks;
            checks.context.has_dimensions        = true;
            checks.context.width                 = 640U;
            checks.context.height                = 480U;
            checks.context.has_samples_per_pixel = true;
            checks.context.samples_per_pixel     = 3U;
            checks.target_profile.profile        = profile;
            checks.target_profile.exif_version
                = request.exif_requirements.version;
            checks.target_profile.has_color_space = true;
            checks.target_profile.color_space     = 1U;
            auto verified = validate_store(decoded, checks);
            for (const auto& issue : verified.issues)
                EXPECT_NE(issue.severity, ValidateIssueSeverity::Error)
                    << metadata_validation_issue_code_name(issue.code) << " "
                    << issue.tag;
            EXPECT_TRUE(verified.ok());
            const auto ids = decoded.find_all(
                make_exif_tag_key_view("exififd", 0x9000U));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(decoded.entry(ids.front()).origin.wire_type.code, 7U);
            EXPECT_EQ(decoded.entry(ids.front()).origin.wire_count, 4U);
        }
    }

    TEST(MetadataProjection,
         RequiredProfileRejectsMissingWrongOrConflictingFacts)
    {
        MetaStore store;
        store.finalize();
        PreparedTransferBundle bundle;
        const auto rejected = [&](const PrepareTransferRequest& request) {
            bundle.blocks.resize(1U);
            bundle.generated_xmp_sidecar.resize(1U);
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            EXPECT_EQ(result.status, TransferStatus::InvalidArgument)
                << result.message;
            EXPECT_GT(result.errors, 0U);
            EXPECT_TRUE(bundle.blocks.empty());
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        };
        auto r = fresh(MetadataTargetProfile::ExifJpeg);
        r.exif_requirements.ycbcr_positioning = 0U;
        rejected(r);
        r.exif_requirements.ycbcr_positioning = 2U;
        r.exif_requirements.version           = 0U;
        rejected(r);
        r.exif_requirements.version            = 300U;
        r.target_image_spec.bits_per_sample[0] = 16U;
        rejected(r);
        r.target_image_spec.bits_per_sample[0] = 8U;
        r.target_image_spec.exif_color_space   = 42U;
        rejected(r);
        r.target_image_spec.exif_color_space = 1U;
        r.target_image_spec.has_dimensions   = false;
        rejected(r);
        r.target_image_spec.has_dimensions = true;
        r.target_format                    = TransferTargetFormat::Png;
        rejected(r);
        r = fresh(MetadataTargetProfile::ExifTiffYCbCr);
        r.exif_requirements.ycbcr_subsampling = { 1U, 1U };
        rejected(r);
        r = fresh(MetadataTargetProfile::ExifTiffRgbPlanar);
        r.target_image_spec.planar_configuration = 1U;
        rejected(r);
        r                   = fresh(MetadataTargetProfile::ExifJpeg);
        r.include_exif_app1 = false;
        rejected(r);

        const std::string_view v = "0310";
        const std::array version
            = { exif(0x9000U, make_value_view_bytes(std::as_bytes(
                                  std::span(v.data(), v.size())))) };
        ASSERT_TRUE(create_metadata_store(version, &store).ok());
        r = fresh(MetadataTargetProfile::ExifJpeg);
        rejected(r);
        r.exif_requirements.version = 310U;
        ASSERT_EQ(prepare_metadata_for_target(store, r, &bundle).status,
                  TransferStatus::Ok);
        MetaStore decoded;
        read_exif(bundle, &decoded);
        EXPECT_EQ(
            decoded.find_all(make_exif_tag_key_view("exififd", 0x9000U)).size(),
            1U);
    }

    TEST(MetadataProjection, FreshIsoUsesShortWithExplicitExtendedSpeed)
    {
        for (const uint32_t iso : { 65534U, 65535U, 65536U, 100000U }) {
            SCOPED_TRACE(iso);
            std::vector<MetadataAuthoringEntry> entries
                = { exif(0x8827U, make_value_view_u16(static_cast<uint16_t>(
                                      std::min(iso, 65535U)))) };
            if (iso >= 65535U) {
                entries.push_back(exif(0x8830U, make_value_view_u16(3U)));
                entries.push_back(exif(0x8833U, make_value_view_u32(iso)));
            }
            MetaStore store;
            ASSERT_TRUE(create_metadata_store(entries, &store).ok());
            PrepareTransferRequest request;
            request.xmp_portable_profile = XmpPortableProfile::Standard;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            MetaStore readback;
            read_exif(bundle, &readback);
            const auto ids = readback.find_all(
                make_exif_tag_key_view("exififd", 0x8827U));
            ASSERT_EQ(ids.size(), 1U);
            const auto& base = readback.entry(ids.front());
            EXPECT_EQ(base.origin.wire_type.code, 3U);
            EXPECT_EQ(base.value.data.u64, std::min(iso, 65535U));
            const auto& packet = bundle.generated_xmp_sidecar;
            const std::string_view xml(reinterpret_cast<const char*>(
                                           packet.data()),
                                       packet.size());
            EXPECT_NE(xml.find("<exifEX:PhotographicSensitivity>"
                               + std::to_string(std::min(iso, 65535U)) + "<"),
                      std::string_view::npos);
            if (iso >= 65535U) {
                const auto speeds = readback.find_all(
                    make_exif_tag_key_view("exififd", 0x8833U));
                ASSERT_EQ(speeds.size(), 1U);
                EXPECT_EQ(readback.entry(speeds.front()).value.data.u64, iso);
                EXPECT_EQ(readback.entry(speeds.front()).origin.wire_type.code,
                          4U);
                EXPECT_NE(xml.find("<exifEX:ISOSpeed>" + std::to_string(iso)
                                   + "<"),
                          std::string_view::npos);
            }
            EXPECT_EQ(result.property_report.omitted, 0U) << result.message;
        }
    }

    TEST(MetadataProjection,
         InvalidApertureOrIsoNeverLeaksThroughUncheckedInput)
    {
        auto wrong_hint      = exif(0x8827U, make_value_view_u16(100U));
        wrong_hint.wire_type = { WireFamily::Tiff, 4U };
        for (const auto& bad :
             { exif(0x829DU, make_value_view_urational(0U, 1U)),
               exif(0x8827U, make_value_view_u32(100000U)), wrong_hint }) {
            const std::array entries {
                bad, exif(0x920AU, make_value_view_urational(50U, 1U))
            };
            MetaStore store;
            EXPECT_FALSE(create_metadata_store(entries, &store).ok());
            MetadataAuthoringOptions unchecked;
            unchecked.validate = false;
            ASSERT_TRUE(create_metadata_store(entries, &store, unchecked).ok());
            PrepareTransferRequest request;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            ASSERT_EQ(result.property_report.omitted, 1U) << result.message;
            ASSERT_EQ(result.property_report.details.size(), 1U);
            EXPECT_EQ(result.property_report.details[0].reason,
                      TransferOmissionReason::Invalid);
            MetaStore readback;
            read_exif(bundle, &readback);
            EXPECT_TRUE(readback.find_all(bad.key).empty());
            EXPECT_EQ(readback.find_all(entries[1].key).size(), 1U);
            request.loss_policy = TransferLossPolicy::Strict;
            EXPECT_EQ(prepare_metadata_for_target(store, request, &bundle).code,
                      PrepareTransferCode::PropertyLoss);
            EXPECT_TRUE(bundle.blocks.empty());
        }
    }

    // Simulate wire types retained by a TIFF reader. Authored entries are
    // deliberately dirty and must never take this conversion path.
    static EntryId add_capture_scalar(MetaStore& store, uint16_t tag,
                                      uint16_t wire, MetaValue value,
                                      EntryFlags flags = EntryFlags::None,
                                      uint32_t count   = 1U)
    {
        return add_exif_projection_value(&store, tag, value,
                                         { WireFamily::Tiff, wire }, count,
                                         flags, 0U);
    }

    TEST(MetadataProjection, NormalizeOnlyExactDecodedCaptureScalars)
    {
        MetaStore source;
        ASSERT_EQ(source.add_block(BlockInfo {}), 0U);
        const EntryId aperture = add_capture_scalar(source, 0x829DU, 10U,
                                                    make_srational(28, 10));
        const EntryId iso      = add_capture_scalar(source, 0x8827U, 4U,
                                                    make_u32(640U));
        source.finalize();
        for (const bool portable : { false, true }) {
            PrepareTransferRequest request;
            request.include_xmp_app1     = portable;
            request.loss_policy          = TransferLossPolicy::Preserve;
            request.max_omission_details = 0U;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_EQ(result.property_report.omitted, 0U);
            MetaStore target;
            read_exif(bundle, &target);
            const auto f = target.find_all(
                make_exif_tag_key_view("exififd", 0x829DU));
            const auto s = target.find_all(
                make_exif_tag_key_view("exififd", 0x8827U));
            ASSERT_EQ(f.size(), 1U);
            ASSERT_EQ(s.size(), 1U);
            const auto& number      = target.entry(f.front());
            const auto& sensitivity = target.entry(s.front());
            EXPECT_EQ(number.origin.wire_type.code, 5U);
            EXPECT_EQ(number.origin.wire_count, 1U);
            ASSERT_EQ(number.value.elem_type, MetaElementType::URational);
            EXPECT_EQ(number.value.data.ur.numer, 28U);
            EXPECT_EQ(number.value.data.ur.denom, 10U);
            EXPECT_EQ(sensitivity.origin.wire_type.code, 3U);
            EXPECT_EQ(sensitivity.origin.wire_count, 1U);
            ASSERT_EQ(sensitivity.value.elem_type, MetaElementType::U16);
            EXPECT_EQ(sensitivity.value.data.u64, 640U);
            if (portable) {
                const auto& data = bundle.generated_xmp_sidecar;
                ASSERT_FALSE(data.empty());
                const std::string_view xml(reinterpret_cast<const char*>(
                                               data.data()),
                                           data.size());
                EXPECT_NE(xml.find("<exif:FNumber>28/10<"),
                          std::string_view::npos);
                EXPECT_NE(xml.find(">640<"), std::string_view::npos);
            }
        }
        EXPECT_EQ(source.entry(aperture).value.elem_type,
                  MetaElementType::SRational);
        EXPECT_EQ(source.entry(aperture).origin.wire_type.code, 10U);
        EXPECT_EQ(source.entry(iso).value.elem_type, MetaElementType::U32);
        EXPECT_EQ(source.entry(iso).origin.wire_type.code, 4U);
    }

    TEST(MetadataProjection, AmbiguousOrEditedCaptureValuesRemainInvalid)
    {
        const auto rejected = [](MetaValue value,
                                 EntryFlags flags = EntryFlags::None,
                                 uint32_t count = 1U, bool duplicate = false) {
            MetaStore source;
            ASSERT_NE(add_ifd0_description(&source), kInvalidEntryId);
            const bool iso      = value.elem_type == MetaElementType::U32;
            const uint16_t tag  = iso ? 0x8827U : 0x829DU;
            const uint16_t wire = iso ? 4U : 10U;
            const auto id = add_capture_scalar(source, tag, wire, value, flags,
                                               count);
            if (duplicate)
                (void)add_capture_scalar(source, tag, wire, value);
            source.finalize();
            PrepareTransferRequest request;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_TRUE(report_has_exif_omission(result.property_report, id));
            MetaStore readback;
            read_exif(bundle, &readback);
            EXPECT_FALSE(has_exif_tag(readback, tag));
            request.loss_policy          = TransferLossPolicy::Preserve;
            request.max_omission_details = 0U;
            const auto limited = prepare_metadata_for_target(source, request,
                                                             &bundle);
            EXPECT_EQ(limited.code, PrepareTransferCode::PropertyLoss);
            EXPECT_EQ(limited.message.find("[exif "), std::string::npos);
            EXPECT_TRUE(bundle.blocks.empty());
            if (flags == EntryFlags::None && count == 1U) {
                request.max_omission_details = 1U;
                const auto sampled
                    = prepare_metadata_for_target(source, request, &bundle);
                EXPECT_EQ(sampled.code, PrepareTransferCode::PropertyLoss);
                const auto cause = duplicate ? " duplicate]" : " wire-type]";
                EXPECT_NE(sampled.message.find(cause), std::string::npos)
                    << sampled.message;
            }
        };
        for (const auto value :
             { make_u32(0U), make_u32(65535U), make_u32(65536U),
               make_srational(0, 1), make_srational(1, 0),
               make_srational(-1, 2), make_srational(-1, -2) })
            rejected(value);
        for (const auto value : { make_u32(320U), make_srational(32, 10) }) {
            rejected(value, EntryFlags::Dirty);
            rejected(value, EntryFlags::Derived);
            rejected(value, EntryFlags::Truncated);
            rejected(value, EntryFlags::Unreadable);
            rejected(value, EntryFlags::None, 2U);
            rejected(value, EntryFlags::None, 1U, true);
        }
    }

    TEST(MetadataProjection, ExrCaptureAloneProvidesARealExifPayload)
    {
        const std::array fields
            = { native(0U, "cameraMake",
                       make_value_view_text("Camera", TextEncoding::Utf8)),
                native(0U, "cameraModel",
                       make_value_view_text("Model", TextEncoding::Utf8)),
                native(0U, "expTime", fp(0.125F)),
                native(0U, "isoSpeed", fp(200.0F)) };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        const auto snapshot = build_transfer_source_snapshot(source);
        PrepareTransferRequest request;
        request.target_image_spec.has_dimensions = true;
        request.target_image_spec.width          = 1200U;
        request.target_image_spec.height         = 800U;
        PreparedTransferBundle bundle;
        for (const bool mirror : { true, false }) {
            request.include_xmp_app1 = mirror;
            const auto result = prepare_metadata_for_target_snapshot(snapshot,
                                                                     request,
                                                                     &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            MetaStore decoded;
            read_exif(bundle, &decoded);
            EXPECT_TRUE(has_exif_tag(decoded, 0x010FU));
            EXPECT_TRUE(has_exif_tag(decoded, 0x0110U));
            EXPECT_TRUE(has_exif_tag(decoded, 0x829AU));
            const auto speeds = decoded.find_all(
                make_exif_tag_key_view("exififd", 0x8827U));
            ASSERT_EQ(speeds.size(), 1U);
            EXPECT_EQ(decoded.entry(speeds.front()).value.data.u64, 200U);
            EXPECT_EQ(bundle.generated_xmp_sidecar.empty(), !mirror);
        }
    }

    TEST(MetadataProjection, NativeExrAuthoringIsTypedOwnedAndTransactional)
    {
        std::string name        = "lensModel";
        std::string lens        = "test lens";
        const std::array fields = {
            native(2U, name, make_value_view_text(lens, TextEncoding::Utf8)),
            native(2U, "aperture", fp(2.8F)),
            native(2U, "samples", make_value_view_i32(-3)),
            native(2U, "ratio", make_value_view_srational(-3, 4)),
            native(2U, "scale",
                   make_value_view_f64_bits(std::bit_cast<uint64_t>(0.25)))
        };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        name[0]          = 'X';
        lens[0]          = 'X';
        const auto exact = make_exr_attribute_key_view(2U, "lensModel");
        ASSERT_EQ(store.find_all(exact).size(), 1U);
        const auto& entry = store.entry(store.find_all(exact)[0]);
        EXPECT_EQ(entry.origin.wire_type.code, 20U);
        EXPECT_EQ(entry.origin.wire_count, 9U);
        EXPECT_EQ(store.arena().span(entry.value.data.span).front(),
                  std::byte { 't' });
        MetadataTypedEditingOperation set;
        set.kind  = MetadataEditingOperationKind::Set;
        set.entry = native(2U, "aperture", fp(8.0F));
        MetaStore changed;
        ASSERT_TRUE(
            edit_metadata_typed(store, std::span(&set, 1U), &changed).ok());
        ExrAdapterBatch batch;
        ASSERT_EQ(build_exr_attribute_batch(changed, &batch).status,
                  ExrAdapterStatus::Ok);
        ASSERT_EQ(batch.attributes.size(), 5U);
        const auto attr
            = std::find_if(batch.attributes.begin(), batch.attributes.end(),
                           [](const auto& a) { return a.name == "aperture"; });
        ASSERT_NE(attr, batch.attributes.end());
        EXPECT_EQ(attr->type_name, "float");
        EXPECT_EQ(attr->value, (std::vector<std::byte> {
                                   std::byte { 0 }, std::byte { 0 },
                                   std::byte { 0 }, std::byte { 0x41 } }));
        auto wrong_hint      = native(2U, "aperture", fp(4.0F));
        wrong_hint.wire_type = { WireFamily::Other, 7U };
        for (const auto& invalid :
             { native(2U, "dataWindow", fp(1.0F)),
               native(0U, "channels", fp(1.0F)), native(0U, "type", fp(1.0F)),
               native(0U, "bad\nname", fp(1.0F)),
               native(2U, "chromaticities", fp(1.0F)),
               native(2U, "timeCode", make_value_view_i32(1)),
               native(2U, "cameraUuid", make_value_view_i32(3)),
               native(2U, "framesPerSecond", fp(30.0F)),
               native(2U, "captureRate", make_value_view_srational(-24, 1)),
               native(2U, "aperture", fp(0.0F)),
               native(2U, "aperture", make_value_view_i32(3)),
               native(2U, "scale", fp(std::numeric_limits<float>::infinity())),
               native(2U, "ratio", make_value_view_srational(3, -1)),
               native(2U, "capDate",
                      make_value_view_text("2025:02:29 11:00:00",
                                           TextEncoding::Ascii)),
               wrong_hint }) {
            EXPECT_FALSE(
                create_metadata_store(std::span(&invalid, 1U), &changed).ok());
            EXPECT_EQ(changed.entries().size(), 5U);
            set.entry = invalid;
            EXPECT_FALSE(
                edit_metadata_typed(store, std::span(&set, 1U), &changed).ok());
            EXPECT_EQ(changed.entries().size(), 5U);
        }

        MetadataTypedEditingOperation remove;
        remove.kind      = MetadataEditingOperationKind::Remove;
        remove.entry.key = exact;
        ASSERT_TRUE(
            edit_metadata_typed(changed, { &remove, 1U }, &changed).ok());
        ASSERT_EQ(build_exr_attribute_batch(changed, &batch).status,
                  ExrAdapterStatus::Ok);
        EXPECT_EQ(batch.attributes.size(), 4U);
        EXPECT_TRUE(
            std::none_of(batch.attributes.begin(), batch.attributes.end(),
                         [](const auto& a) { return a.name == "lensModel"; }));
    }

    TEST(MetadataProjection,
         MixedExrKeepsSosFieldsAndReportsOnlyContradictorySpeed)
    {
        const std::array fields = { exif(0x8827U, make_value_view_u16(400U)),
                                    exif(0x8830U, make_value_view_u16(1U)),
                                    exif(0x8831U, make_value_view_u32(400U)),
                                    exif(0x8833U, make_value_view_u32(800U)) };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Exr;
        request.exr_mode      = TransferExrMode::StandardWithText;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(store, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_EQ(result.property_report.omitted, 1U);
        ASSERT_EQ(result.property_report.details.size(), 1U);
        const auto& loss = result.property_report.details.front();
        EXPECT_EQ(loss.source_entry, 3U);
        EXPECT_EQ(loss.reason, TransferOmissionReason::Invalid);
        ExrAdapterBatch batch;
        ASSERT_EQ(build_prepared_exr_attribute_batch(bundle, &batch).status,
                  ExrAdapterStatus::Ok);
        ASSERT_EQ(batch.attributes.size(), 3U);
        for (const auto& attribute : batch.attributes) {
            EXPECT_NE(attribute.name, "isoSpeed");
            EXPECT_EQ(attribute.type_name, "string");
        }
    }

    TEST(MetadataProjection,
         ExrRejectsInexactSpeedAndHonorsNativeAttributePrecedence)
    {
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Exr;
        request.exr_mode      = TransferExrMode::Standard;
        request.loss_policy   = TransferLossPolicy::Strict;
        PreparedTransferBundle bundle;
        for (const uint32_t iso : { 16777216U, 16777217U, UINT32_MAX }) {
            SCOPED_TRACE(iso);
            const std::array fields
                = { exif(0x8827U, make_value_view_u16(UINT16_MAX)),
                    exif(0x8830U, make_value_view_u16(3U)),
                    exif(0x8833U, make_value_view_u32(iso)) };
            MetaStore store;
            ASSERT_TRUE(create_metadata_store(fields, &store).ok());
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            if (iso == 16777216U) {
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                ASSERT_EQ(bundle.blocks.size(), 1U);
            } else {
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
                EXPECT_TRUE(bundle.blocks.empty());
                ASSERT_EQ(result.property_report.details.size(), 3U);
                for (const auto& loss : result.property_report.details)
                    EXPECT_EQ(loss.reason,
                              TransferOmissionReason::Unrepresentable);
            }
        }
        for (float aperture : { 2.0F, 4.0F }) {
            const std::array fields
                = { exif(0x829DU, make_value_view_urational(2U, 1U)),
                    native(0U, "aperture", fp(aperture)) };
            MetaStore store;
            ASSERT_TRUE(create_metadata_store(fields, &store).ok());
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            if (aperture == 2.0F) {
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                EXPECT_EQ(bundle.blocks.size(), 1U);
                EXPECT_EQ(result.property_report.omitted, 0U);
            } else {
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
                EXPECT_TRUE(bundle.blocks.empty());
                ASSERT_EQ(result.property_report.details.size(), 1U);
                EXPECT_EQ(result.property_report.details[0].source_entry, 0U);
                EXPECT_EQ(result.property_report.details[0].reason,
                          TransferOmissionReason::Conflict);
            }
        }
    }

    class RecordingEmitter final : public ExrTransferEmitter {
    public:
        std::vector<ExrPreparedAttribute> values;
        TransferStatus
        set_attribute(const ExrPreparedAttribute& attr) noexcept override
        {
            values.push_back(attr);
            return TransferStatus::Ok;
        }
    };

    TEST(MetadataProjection,
         TypedExrSurvivesPersistenceHandoffAndCompiledReplay)
    {
        const std::array entries
            = { native(3U, "aperture", fp(4.0F)),
                exif(0x829DU, make_value_view_urational(2U, 1U)) };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(entries, &store).ok());
        auto snapshot = build_transfer_source_snapshot(store);
        PrepareTransferRequest request;
        request.target_format   = TransferTargetFormat::Exr;
        request.exr_mode        = TransferExrMode::Standard;
        request.exr_target_part = 1U;
        request.loss_policy     = TransferLossPolicy::Strict;
        PreparedTransferBundle bundle;
        const auto prepared
            = prepare_metadata_for_target_snapshot(snapshot, request, &bundle);
        ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
        ASSERT_EQ(bundle.blocks.size(), 2U);
        PreparedTransferAdapterView view;
        ASSERT_EQ(build_prepared_transfer_adapter_view(bundle, &view).status,
                  TransferStatus::Ok);
        ASSERT_EQ(view.ops.size(), 2U);
        PreparedTransferHandoff handoff;
        ASSERT_TRUE(
            prepare_transfer_handoff(snapshot, request, {}, &handoff).ok());
        PreparedTransferHandoffInstance instance;
        ASSERT_TRUE(
            create_prepared_transfer_handoff_instance(handoff, &instance).ok());
        for (uint32_t i = 0U; i < 2U; ++i) {
            const uint32_t part = i == 0U ? 1U : 3U;
            ExrPreparedAttributeView attr;
            ASSERT_EQ(get_prepared_transfer_adapter_exr_attribute_view(
                          bundle, view.ops[i], &attr)
                          .status,
                      TransferStatus::Ok);
            EXPECT_EQ(attr.part_index, part);
            EXPECT_EQ(attr.name, "aperture");
            EXPECT_EQ(attr.type_name, "float");
            ASSERT_EQ(attr.value.size(), 4U);
            EXPECT_EQ(attr.value[2],
                      i == 0U ? std::byte { 0 } : std::byte { 0x80 });
            EXPECT_EQ(attr.value[3], std::byte { 0x40 });
            PreparedTransferHandoffOperationView op;
            ASSERT_TRUE(
                prepared_transfer_handoff_operation(handoff, i, &op).ok());
            EXPECT_EQ(op.exr_part_index, part);
            EXPECT_EQ(op.exr_type_name, "float");
            ASSERT_TRUE(
                prepared_transfer_handoff_instance_operation(instance, i, &op)
                    .ok());
            EXPECT_EQ(op.exr_part_index, part);
            EXPECT_EQ(op.exr_type_name, "float");
            EXPECT_TRUE(std::equal(attr.value.begin(), attr.value.end(),
                                   op.exr_value.begin(), op.exr_value.end()));
        }
        handoff.reset();
        PreparedTransferHandoffOperationView detached;
        ASSERT_TRUE(prepared_transfer_handoff_instance_operation(instance, 1U,
                                                                 &detached)
                        .ok());
        EXPECT_EQ(detached.exr_type_name, "float");
        EXPECT_EQ(detached.exr_name, "aperture");
        EXPECT_EQ(detached.exr_part_index, 3U);
        PreparedTransferPayloadBatch batch;
        ASSERT_EQ(build_prepared_transfer_payload_batch(bundle, &batch).status,
                  TransferStatus::Ok);
        std::vector<std::byte> bytes;
        ASSERT_EQ(
            serialize_prepared_transfer_payload_batch(batch, &bytes).status,
            TransferStatus::Ok);
        PreparedTransferPayloadBatch parsed;
        ASSERT_EQ(
            deserialize_prepared_transfer_payload_batch(bytes, &parsed).status,
            TransferStatus::Ok);
        ASSERT_EQ(parsed.payloads.size(), 2U);
        EXPECT_EQ(parsed.payloads[1].route, "exr:attribute-typed");
        EXPECT_EQ(parsed.payloads[1].payload, bundle.blocks[1].payload);
        PreparedTransferExecutionPlan plan;
        ASSERT_EQ(compile_prepared_transfer_execution(bundle, {}, &plan).status,
                  TransferStatus::Ok);
        RecordingEmitter emitter;
        const auto result = emit_prepared_transfer_compiled(&bundle, plan,
                                                            emitter);
        ASSERT_EQ(result.emit.status, TransferStatus::Ok);
        ASSERT_EQ(emitter.values.size(), 2U);
        EXPECT_EQ(emitter.values[1].part_index, 3U);
        EXPECT_EQ(emitter.values[1].type_name, "float");
        ASSERT_EQ(result.exr_attribute_summary.size(), 2U);
        EXPECT_EQ(result.exr_attribute_summary[0].part_index, 1U);
        EXPECT_EQ(result.exr_attribute_summary[1].part_index, 3U);

        const auto original = bundle.blocks.front();
        for (int change = 0; change < 5; ++change) {
            auto& block = bundle.blocks.front();
            block       = original;
            ASSERT_GT(block.payload.size(), 20U);
            switch (change) {
            case 0: block.payload.pop_back(); break;
            case 1: block.payload[7] = std::byte { 1 }; break;
            case 2: block.payload[16] = std::byte { 'x' }; break;
            case 3: block.payload.back() = std::byte { 0 }; break;
            case 4: block.payload.push_back(std::byte { 0 }); break;
            }
            EXPECT_NE(build_prepared_transfer_adapter_view(bundle, &view).status,
                      TransferStatus::Ok);
            ExrAdapterBatch invalid;
            EXPECT_NE(
                build_prepared_exr_attribute_batch(bundle, &invalid).status,
                ExrAdapterStatus::Ok);
        }
    }

    TEST(MetadataProjection,
         CustomScalarDuplicatesAreComparedWithinTheirNamespace)
    {
        constexpr std::string_view microsoft
            = "http://ns.microsoft.com/photo/1.0/";
        constexpr std::string_view vendor = "urn:example:vendor-one";
        const MetaStore equivalent        = xmp_scalar_store({
            { microsoft, "CreatorAppId", "editor-app" },
            { microsoft, "CreatorAppId", "editor-app" },
            { microsoft, "CreatorOpenWithUIOptions", "open-with" },
            { microsoft, "CreatorOpenWithUIOptions", "open-with" },
            { vendor, "CreatorAppId", "other-app" },
        });
        ASSERT_EQ(equivalent.entries().size(), 5U);

        const auto count_value = [](std::string_view xml,
                                    std::string_view value) {
            size_t count  = 0U;
            size_t offset = 0U;
            while ((offset = xml.find(value, offset))
                   != std::string_view::npos) {
                ++count;
                offset += value.size();
            }
            return count;
        };

        PrepareTransferRequest request;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.xmp_preferred_prefixes.push_back(
            { std::string(microsoft), "msphoto" });
        request.loss_policy = TransferLossPolicy::Report;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(equivalent, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 0U);
        ASSERT_FALSE(bundle.generated_xmp_sidecar.empty());
        const auto equivalent_xml = std::string_view(
            reinterpret_cast<const char*>(bundle.generated_xmp_sidecar.data()),
            bundle.generated_xmp_sidecar.size());
        EXPECT_EQ(count_value(equivalent_xml,
                              "<msphoto:CreatorAppId>editor-app<"),
                  1U);
        EXPECT_EQ(count_value(equivalent_xml, "open-with"), 1U);
        EXPECT_EQ(count_value(equivalent_xml, "other-app"), 1U);

        request.loss_policy = TransferLossPolicy::Strict;
        result = prepare_metadata_for_target(equivalent, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 0U);
        EXPECT_FALSE(bundle.generated_xmp_sidecar.empty());

        request.loss_policy = TransferLossPolicy::Report;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::KnownPortableOnly;
        result = prepare_metadata_for_target(equivalent, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 5U);
        EXPECT_EQ(result.property_report.filtered, 5U);
        ASSERT_EQ(result.property_report.details.size(), 5U);
        for (const auto& detail : result.property_report.details)
            EXPECT_EQ(detail.reason, TransferOmissionReason::Filtered);
        EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());

        const MetaStore conflicting = xmp_scalar_store({
            { microsoft, "CreatorAppId", "editor-app-one" },
            { microsoft, "CreatorAppId", "editor-app-two" },
        });
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        result = prepare_metadata_for_target(conflicting, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 1U);
        ASSERT_EQ(result.property_report.details.size(), 1U);
        EXPECT_EQ(result.property_report.details[0].source_entry, 1U);
        EXPECT_EQ(result.property_report.details[0].reason,
                  TransferOmissionReason::Conflict);
        ASSERT_FALSE(bundle.generated_xmp_sidecar.empty());
        const auto conflicting_xml = std::string_view(
            reinterpret_cast<const char*>(bundle.generated_xmp_sidecar.data()),
            bundle.generated_xmp_sidecar.size());
        EXPECT_EQ(count_value(conflicting_xml, "editor-app-one"), 1U);
        EXPECT_EQ(count_value(conflicting_xml, "editor-app-two"), 0U);

        request.loss_policy = TransferLossPolicy::Strict;
        result = prepare_metadata_for_target(conflicting, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(result.property_report.omitted, 1U);
        EXPECT_TRUE(bundle.blocks.empty());
        EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
    }

    TEST(MetadataProjection, CompareAgainstTheSerializedExifScalar)
    {
        constexpr std::string_view ns = "http://ns.adobe.com/exif/1.0/";
        constexpr std::array file_source { std::byte { 3 } };
        constexpr std::array scene_type { std::byte { 1 } };
        const std::array fields {
            exif(0xA300U, make_value_view_bytes(file_source)),
            exif(0xA301U, make_value_view_bytes(scene_type)),
            exif(0x9208U, make_value_view_u16(2U)),
            xmp_in(ns, "FileSource", "3"),
            xmp_in(ns, "SceneType", "1"),
            xmp_in(ns, "LightSource", "Fluorescent")
        };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        PrepareTransferRequest request;
        request.include_exif_app1 = false;
        request.loss_policy       = TransferLossPolicy::Strict;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 0U);
        const auto& bytes = bundle.generated_xmp_sidecar;
        ASSERT_FALSE(bytes.empty());
        const std::string_view xml(reinterpret_cast<const char*>(bytes.data()),
                                   bytes.size());
        EXPECT_NE(xml.find("<exif:FileSource>3<"), std::string_view::npos);
        EXPECT_NE(xml.find("<exif:SceneType>1<"), std::string_view::npos);
        EXPECT_NE(xml.find("<exif:LightSource>Fluorescent<"),
                  std::string_view::npos);

        // XML entity spellings in a literal value are different from the
        // characters represented by those entities in a packet.
        const std::array conflict { fields[0], xmp_in(ns, "FileSource", "2"),
                                    exif_in("ifd0", 0x010FU, "A&B"),
                                    xmp_in("http://ns.adobe.com/tiff/1.0/",
                                           "Make", "A&amp;B") };
        MetaStore different;
        ASSERT_TRUE(create_metadata_store(conflict, &different).ok());
        request.loss_policy = TransferLossPolicy::Preserve;
        result = prepare_metadata_for_target(different, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(result.property_report.omitted, 2U);
        EXPECT_TRUE(bundle.blocks.empty());
    }

    static EntryId add_xmp_text(MetaStore& store, BlockId block,
                                std::string_view schema, std::string_view path,
                                std::string_view text,
                                EntryFlags flags = EntryFlags::None)
    {
        Entry entry;
        entry.key          = make_xmp_property_key(store.arena(), schema, path);
        entry.origin.block = block;
        entry.origin.wire_type  = { WireFamily::Other, 0U };
        entry.origin.wire_count = static_cast<uint32_t>(text.size());
        entry.value = make_text(store.arena(), text, TextEncoding::Utf8);
        entry.flags = flags;
        return store.add_entry(entry);
    }

    TEST(MetadataProjection, MixedExrRejectsOnlyUnwritableTextAndReportsTheLoss)
    {
        constexpr auto schema = "http://ns.adobe.com/xap/1.0/";
        for (bool overflow : { false, true }) {
            SCOPED_TRACE(overflow);
            MetaStore store;
            const auto block = store.add_block(BlockInfo {});
            add_exif_projection_value(&store, 0x829DU, make_urational(28U, 10U),
                                      { WireFamily::Tiff, 5U }, 1U,
                                      EntryFlags::None, block);
            if (overflow) {
                for (unsigned n = 0; n < 4096U; ++n) {
                    add_xmp_text(store, block, schema,
                                 "Field" + std::to_string(n), "kept");
                }
            } else {
                add_xmp_text(store, block, schema, std::string(256U, 'x'),
                             "long");
                add_xmp_text(store, block, schema, "Bad\tName", "control");
                add_xmp_text(store, block, schema, "Broken", "\xFF");
                add_xmp_text(store, block, schema, "Keep", "kept");
            }
            store.finalize();
            PrepareTransferRequest request;
            request.target_format = TransferTargetFormat::Exr;
            request.exr_mode      = TransferExrMode::StandardWithText;
            PreparedTransferBundle bundle;
            auto result = prepare_metadata_for_target(store, request, &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_EQ(result.property_report.omitted, overflow ? 1U : 3U)
                << result.message;
            ExrAdapterBatch batch;
            ASSERT_EQ(build_prepared_exr_attribute_batch(bundle, &batch).status,
                      ExrAdapterStatus::Ok);
            EXPECT_EQ(batch.attributes.size(), overflow ? 4096U : 2U);
            EXPECT_EQ(std::count_if(batch.attributes.begin(),
                                    batch.attributes.end(),
                                    [](const auto& a) {
                                        return a.name == "aperture"
                                               && a.type_name == "float";
                                    }),
                      1);
            EXPECT_EQ(std::count_if(batch.attributes.begin(),
                                    batch.attributes.end(),
                                    [](const auto& a) {
                                        return a.type_name == "string"
                                               && std::ranges::equal(
                                                   a.value, wire_bytes("kept"));
                                    }),
                      overflow ? 4095 : 1);
            request.loss_policy = TransferLossPolicy::Strict;
            result = prepare_metadata_for_target(store, request, &bundle);
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                << result.message;
            EXPECT_TRUE(bundle.blocks.empty());
        }
    }

    TEST(MetadataProjection, StandardExrKeepsByteOrientedCommentsAsSafeText)
    {
        // A JPEG COM segment is a byte string. The reader can classify it
        // as ASCII even when a control byte prevents a direct text export.
        for (bool control : { true, false }) {
            SCOPED_TRACE(control);
            MetaStore store;
            Entry comment;
            comment.origin.block     = store.add_block(BlockInfo {});
            comment.key              = make_comment_key();
            comment.origin.wire_type = { WireFamily::Other, 0U };
            comment.value            = make_text(store.arena(),
                                      control ? "A\001B" : "Plain",
                                                 TextEncoding::Ascii);
            ASSERT_NE(store.add_entry(comment), kInvalidEntryId);
            store.finalize();
            PrepareTransferRequest request;
            request.target_format = TransferTargetFormat::Exr;
            request.exr_mode      = TransferExrMode::StandardWithText;
            request.loss_policy   = TransferLossPolicy::Strict;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_EQ(result.property_report.omitted, 0U);
            ExrAdapterBatch batch;
            ASSERT_EQ(build_prepared_exr_attribute_batch(bundle, &batch).status,
                      ExrAdapterStatus::Ok);
            ASSERT_EQ(batch.attributes.size(), 1U);
            const auto& attr = batch.attributes[0];
            EXPECT_EQ(attr.name, "comment");
            EXPECT_EQ(attr.type_name, "string");
            const std::string_view serialized(reinterpret_cast<const char*>(
                                                  attr.value.data()),
                                              attr.value.size());
            EXPECT_EQ(serialized, control ? "0x410142" : "Plain");
        }
    }

    TEST(MetadataProjection, StrictExrUsesTheLiveValueAndIgnoresDirectoryLinks)
    {
        for (bool deleted_first : { false, true }) {
            MetaStore store;
            const auto block = store.add_block(BlockInfo {});
            add_exif_projection_value(&store, 0x8769U, make_u32(100U),
                                      { WireFamily::Tiff, 4U }, 1U,
                                      EntryFlags::None, block, "ifd0");
            for (bool deleted : { deleted_first, !deleted_first }) {
                add_exif_projection_value(&store, 0x829DU,
                                          make_urational(deleted ? 4U : 2U, 1U),
                                          { WireFamily::Tiff, 5U }, 1U,
                                          deleted ? EntryFlags::Deleted
                                                  : EntryFlags::None,
                                          block);
            }
            store.finalize();
            PrepareTransferRequest request;
            request.target_format = TransferTargetFormat::Exr;
            request.exr_mode      = TransferExrMode::Standard;
            request.loss_policy   = TransferLossPolicy::Strict;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            ExrAdapterBatch batch;
            ASSERT_EQ(build_prepared_exr_attribute_batch(bundle, &batch).status,
                      ExrAdapterStatus::Ok);
            ASSERT_EQ(batch.attributes.size(), 1U);
            EXPECT_EQ(batch.attributes.front().name, "aperture");
            EXPECT_TRUE(std::ranges::equal(
                batch.attributes.front().value,
                wire_bytes(std::string_view("\0\0\0\x40", 4U))));
        }
    }

    static std::string_view projection_xml(const PreparedTransferBundle& bundle)
    {
        const auto& bytes = bundle.generated_xmp_sidecar;
        if (bytes.empty())
            return {};
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    TEST(MetadataProjection, ExactCameraFractionsAndVersionsRespectBothWinners)
    {
        constexpr std::string_view ns = "http://ns.adobe.com/exif/1.0/";
        const auto source             = [ns](std::string_view exposure,
                                 std::string_view bias,
                                 std::string_view version) {
            MetaStore store;
            (void)store.add_block(BlockInfo {});
            (void)add_capture_scalar(store, 0x829AU, 5U,
                                                 make_urational(1U, 125U));
            (void)add_capture_scalar(store, 0x9204U, 10U,
                                                 make_srational(-1, 2));
            Entry entry;
            entry.key = make_exif_tag_key(store.arena(), "exififd", 0x9000U);
            entry.origin.block      = 0U;
            entry.origin.wire_type  = { WireFamily::Tiff, 7U };
            entry.origin.wire_count = 4U;
            entry.value = make_bytes(store.arena(), wire_bytes("0231"));
            (void)store.add_entry(entry);
            const auto block = store.add_block(BlockInfo {});
            (void)add_xmp_text(store, block, ns, "ExposureTime", exposure);
            (void)add_xmp_text(store, block, ns, "ExposureBiasValue", bias);
            (void)add_xmp_text(store, block, ns, "ExifVersion", version);
            store.finalize();
            return store;
        };
        for (const auto winner : { XmpConflictPolicy::ExistingWins,
                                   XmpConflictPolicy::GeneratedWins }) {
            PrepareTransferRequest request;
            request.include_exif_app1    = false;
            request.xmp_conflict_policy  = winner;
            request.loss_policy          = TransferLossPolicy::Preserve;
            request.max_omission_details = 0U;
            PreparedTransferBundle bundle;
            const auto matching = source("0.008", "-0.500", "0.2.3.1");
            const auto ok       = prepare_metadata_for_target(matching, request,
                                                              &bundle);
            ASSERT_EQ(ok.status, TransferStatus::Ok) << ok.message;
            EXPECT_EQ(ok.property_report.omitted, 0U);
            const auto xml      = projection_xml(bundle);
            const bool existing = winner == XmpConflictPolicy::ExistingWins;
            EXPECT_NE(xml.find(existing ? ">0.008<" : ">1/125<"),
                      std::string_view::npos);
            EXPECT_NE(xml.find(existing ? ">0.2.3.1<" : ">0231<"),
                      std::string_view::npos);
            const auto reject = [&](std::string_view t, std::string_view b,
                                    std::string_view v) {
                const auto other  = source(t, b, v);
                const auto result = prepare_metadata_for_target(other, request,
                                                                &bundle);
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                    << t << b << v;
                EXPECT_TRUE(bundle.blocks.empty());
                EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
            };
            for (const auto text : { "0.008000001", "1/0", "1/125 sec.", "8e-3",
                                     "42949672960/0", "-0.008" })
                reject(text, "-0.5", "0.2.3.1");
            reject("2/250", "0.5", "0.2.3.1");
            reject("2/250", "-0.5 EV", "0.2.3.1");
            reject("2/250", "-0.5", "0.2.3.2");
            reject("2/250", "-0.5", "0.231");
        }
    }

    TEST(MetadataProjection, CompareOnlyKnownDuplicateCameraProperties)
    {
        constexpr std::string_view exif_ns = "http://ns.adobe.com/exif/1.0/";
        const auto check                   = [](std::string_view schema,
                              std::string_view second) {
            const auto source = xmp_scalar_store(
                { { schema, "FNumber", "28/10" },
                  { schema, "FNumber", second } });
            PrepareTransferRequest request;
            request.include_exif_app1 = false;
            request.xmp_existing_namespace_policy
                = XmpExistingNamespacePolicy::PreserveCustom;
            request.loss_policy = TransferLossPolicy::Preserve;
            PreparedTransferBundle bundle;
            return prepare_metadata_for_target(source, request, &bundle).code;
        };
        EXPECT_EQ(check(exif_ns, "2.800"), PrepareTransferCode::None);
        EXPECT_EQ(check(exif_ns, "2.801"), PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(check("https://example.test/", "2.800"),
                  PrepareTransferCode::PropertyLoss);
    }

    TEST(MetadataProjection, CompareFourOrderedLensValuesAsOneSequence)
    {
        enum class Variant {
            Exact,
            Unknown,
            Changed,
            Short,
            Extra,
            Duplicate,
            Split,
            MissingBlock,
            Unreadable,
            WrongPath,
            DuplicateNative
        };
        const auto source = [](Variant test) {
            MetaStore store;
            std::array<URational, 4> values { URational { 24U, 1U },
                                              URational { 70U, 1U },
                                              URational { 28U, 10U },
                                              URational { 4U, 1U } };
            if (test == Variant::Unknown)
                values[3] = { 0U, 0U };
            Entry lens;
            lens.key   = make_exif_tag_key(store.arena(), "exififd", 0xa432U);
            lens.value = make_urational_array(store.arena(), values);
            lens.origin.block      = store.add_block(BlockInfo {});
            lens.origin.wire_type  = { WireFamily::Tiff, 5U };
            lens.origin.wire_count = 4U;
            (void)store.add_entry(lens);
            if (test == Variant::DuplicateNative)
                (void)store.add_entry(lens);
            const auto block                  = test == Variant::MissingBlock
                                                    ? kInvalidBlockId
                                                    : store.add_block(BlockInfo {});
            constexpr std::string_view schema = "http://cipa.jp/exif/1.0/";
            (void)add_xmp_text(store, block, schema, "LensSpecification[1]",
                               "48/2");
            (void)add_xmp_text(store, block, schema, "LensSpecification[2]",
                               "70/1");
            (void)add_xmp_text(store, block, schema, "LensSpecification[3]",
                               test == Variant::Changed ? "2.801" : "2.8");
            if (test != Variant::Short)
                (void)add_xmp_text(store,
                                   test == Variant::Split
                                       ? store.add_block(BlockInfo {})
                                       : block,
                                   schema,
                                   test == Variant::WrongPath
                                       ? "LensSpecification[04]"
                                       : "LensSpecification[4]",
                                   test == Variant::Unknown ? "0/0" : "4/1",
                                   test == Variant::Unreadable
                                       ? EntryFlags::Unreadable
                                       : EntryFlags::None);
            if (test == Variant::Duplicate || test == Variant::Extra)
                (void)add_xmp_text(store, block, schema,
                                   test == Variant::Duplicate
                                       ? "LensSpecification[4]"
                                       : "LensSpecification[5]",
                                   "4/1");
            store.finalize();
            return store;
        };
        for (const auto profile : { XmpPortableProfile::Compatibility,
                                    XmpPortableProfile::Standard }) {
            for (const auto winner : { XmpConflictPolicy::GeneratedWins,
                                       XmpConflictPolicy::ExistingWins }) {
                PrepareTransferRequest request;
                request.include_exif_app1    = false;
                request.xmp_portable_profile = profile;
                request.xmp_conflict_policy  = winner;
                request.loss_policy          = TransferLossPolicy::Preserve;
                PreparedTransferBundle bundle;
                for (const auto test : { Variant::Exact, Variant::Unknown }) {
                    const auto s      = source(test);
                    const auto result = prepare_metadata_for_target(s, request,
                                                                    &bundle);
                    ASSERT_EQ(result.status, TransferStatus::Ok)
                        << result.message << ' ' << static_cast<int>(winner);
                    EXPECT_EQ(result.property_report.omitted, 0U);
                    const auto xml = projection_xml(bundle);
                    EXPECT_NE(xml.find("<exifEX:LensSpecification>"),
                              std::string_view::npos);
                    EXPECT_NE(xml.find("<rdf:Seq>"), std::string_view::npos);
                    EXPECT_NE(xml.find(test == Variant::Unknown ? ">0/0<"
                                                                : ">4/1<"),
                              std::string_view::npos);
                }
                request.max_omission_details = 0U;
                for (const auto test :
                     { Variant::Changed, Variant::Short, Variant::Extra,
                       Variant::Duplicate, Variant::Split,
                       Variant::MissingBlock, Variant::Unreadable,
                       Variant::WrongPath, Variant::DuplicateNative }) {
                    const auto s      = source(test);
                    const auto result = prepare_metadata_for_target(s, request,
                                                                    &bundle);
                    EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                        << result.message << ' ' << static_cast<int>(test);
                    EXPECT_TRUE(bundle.blocks.empty());
                }
            }
        }
    }

    TEST(MetadataProjection, IdentityPaddingMustBeUnambiguousAndBytePreserving)
    {
        constexpr std::string_view ns = "http://ns.adobe.com/tiff/1.0/";
        constexpr std::string_view padded("A&B\0\0\0", 6U);
        constexpr std::string_view extra("A&B\0XY", 6U);
        const auto source = [ns](std::string_view bytes,
                                 std::string_view existing) {
            MetaStore store;
            Entry value;
            value.key = make_exif_tag_key(store.arena(), "ifd0", 0x010fU);
            value.origin.block      = store.add_block(BlockInfo {});
            value.origin.wire_type  = { WireFamily::Tiff, 2U };
            value.origin.wire_count = static_cast<uint32_t>(bytes.size());
            value.value = make_bytes(store.arena(), wire_bytes(bytes));
            (void)store.add_entry(value);
            if (!existing.empty())
                (void)add_xmp_text(store, store.add_block(BlockInfo {}), ns,
                                   "Make", existing);
            store.finalize();
            return store;
        };
        for (const auto winner : { XmpConflictPolicy::CurrentBehavior,
                                   XmpConflictPolicy::GeneratedWins,
                                   XmpConflictPolicy::ExistingWins }) {
            PrepareTransferRequest request;
            request.xmp_conflict_policy = winner;
            request.loss_policy         = TransferLossPolicy::Preserve;
            PreparedTransferBundle bundle;
            for (const auto bytes : { padded, extra }) {
                const auto s      = source(bytes, "A&B");
                const auto result = prepare_metadata_for_target(s, request,
                                                                &bundle);
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                EXPECT_NE(projection_xml(bundle).find("<tiff:Make>A&amp;B<"),
                          std::string_view::npos);
                MetaStore target;
                read_exif(bundle, &target);
                const auto ids = target.find_all(
                    make_exif_tag_key_view("ifd0", 0x010fU));
                ASSERT_EQ(ids.size(), 1U);
                const auto& value = target.entry(ids.front());
                // Only uniform NUL padding proves an ASCII name. Private
                // trailing bytes remain opaque and must survive unchanged.
                EXPECT_EQ(value.origin.wire_type.code,
                          bytes == padded ? 2U : 7U);
                ASSERT_EQ(value.origin.wire_count, bytes.size());
                EXPECT_TRUE(std::ranges::equal(target.arena().span(
                                                   value.value.data.span),
                                               wire_bytes(bytes)));
            }
            request.include_exif_app1 = false;
            for (const auto text : { "A&amp;B", "B" }) {
                const auto s = source(padded, text);
                EXPECT_EQ(prepare_metadata_for_target(s, request, &bundle).code,
                          PrepareTransferCode::PropertyLoss);
                EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
            }
        }
    }

    static MetaStore standard_identity_source(uint16_t tag,
                                              std::string_view schema,
                                              std::string_view path,
                                              std::string_view bytes,
                                              std::string_view existing)
    {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        Entry native;
        native.key              = make_exif_tag_key(store.arena(), "ifd0", tag);
        native.value            = make_bytes(store.arena(), wire_bytes(bytes));
        native.origin.block     = block;
        native.origin.wire_type = { WireFamily::Tiff, 2U };
        native.origin.wire_count = static_cast<uint32_t>(bytes.size());
        (void)store.add_entry(native);
        if (!existing.empty()) {
            (void)add_xmp_text(store, store.add_block(BlockInfo {}), schema,
                               path, existing);
        }
        store.finalize();
        return store;
    }

    TEST(MetadataProjection, StandardIdentityPaddingClaimsOnlyEmittedText)
    {
        struct FieldCase final {
            uint16_t tag;
            std::string_view schema;
            std::string_view path;
        };
        static constexpr std::array fields = {
            FieldCase { 0x010eU, "http://ns.adobe.com/tiff/1.0/",
                        "ImageDescription" },
            FieldCase { 0x0131U, "http://ns.adobe.com/xap/1.0/", "CreatorTool" },
            FieldCase { 0x013bU, "http://purl.org/dc/elements/1.1/",
                        "creator[1]" },
            FieldCase { 0x8298U, "http://purl.org/dc/elements/1.1/",
                        "rights[@xml:lang=x-default]" },
        };
        constexpr std::string_view padded("A&B\0\0\0", 6U);
        constexpr std::string_view opaque("A&B\0XY", 6U);
        for (const FieldCase& field : fields) {
            PrepareTransferRequest request;
            request.xmp_portable_profile = XmpPortableProfile::Standard;
            request.xmp_conflict_policy  = XmpConflictPolicy::GeneratedWins;
            request.loss_policy          = TransferLossPolicy::Preserve;
            PreparedTransferBundle bundle;

            const MetaStore valid
                = standard_identity_source(field.tag, field.schema, field.path,
                                           padded, {});
            const auto valid_result
                = prepare_metadata_for_target(valid, request, &bundle);
            ASSERT_EQ(valid_result.status, TransferStatus::Ok)
                << field.path << ": " << valid_result.message;
            const std::string_view valid_xml = projection_xml(bundle);
            EXPECT_NE(valid_xml.find("A&amp;B"), std::string_view::npos)
                << field.path;
            EXPECT_EQ(valid_xml.find("stored-text"), std::string_view::npos)
                << field.path;

            const MetaStore opaque_store
                = standard_identity_source(field.tag, field.schema, field.path,
                                           opaque, "stored-text");
            const auto opaque_result
                = prepare_metadata_for_target(opaque_store, request, &bundle);
            ASSERT_EQ(opaque_result.status, TransferStatus::Ok)
                << field.path << ": " << opaque_result.message;
            const std::string_view opaque_xml = projection_xml(bundle);
            EXPECT_EQ(opaque_xml.find("A&amp;B"), std::string_view::npos)
                << field.path;
            EXPECT_NE(opaque_xml.find("stored-text"), std::string_view::npos)
                << field.path;
        }
    }

    TEST(MetadataProjection, RetainMatchingTimestampDigitsAndZone)
    {
        const auto source = [](std::string_view stamp) {
            constexpr std::string_view schema = "http://ns.adobe.com/exif/1.0/";
            const std::array fields {
                exif_in("exififd", 0x9003U, "2026:07:08 09:10:11"),
                exif_in("exififd", 0x9291U, "045"),
                exif_in("exififd", 0x9011U, "+00:00"),
                xmp_in(schema, "DateTimeOriginal", stamp)
            };
            MetaStore store;
            EXPECT_TRUE(create_metadata_store(fields, &store).ok());
            return store;
        };
        for (const auto profile : { XmpPortableProfile::Compatibility,
                                    XmpPortableProfile::Standard }) {
            PrepareTransferRequest request;
            request.xmp_portable_profile = profile;
            request.loss_policy          = TransferLossPolicy::Preserve;
            request.max_omission_details = 0U;
            PreparedTransferBundle bundle;
            const auto matching = source("2026-07-08T09:10:11.045000Z");
            const auto ok       = prepare_metadata_for_target(matching, request,
                                                              &bundle);
            ASSERT_EQ(ok.status, TransferStatus::Ok) << ok.message;
            const auto xml = projection_xml(bundle);
            EXPECT_TRUE(xml.find("09:10:11.045000Z<") != std::string_view::npos
                        || xml.find("09:10:11.045000+00:00<")
                               != std::string_view::npos);
            for (const auto stamp : { "2026-07-08T09:10:11.045001Z",
                                      "2026-07-08T09:10:11.045000-00:01",
                                      "2026-07-08T09:10:12.045000Z" }) {
                const auto conflict = source(stamp);
                const auto result
                    = prepare_metadata_for_target(conflict, request, &bundle);
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                    << stamp;
                EXPECT_TRUE(bundle.blocks.empty());
            }
        }
    }

    TEST(MetadataProjection, FlashChildrenMustMatchTheWinningFlashCode)
    {
        constexpr std::string_view ns = "http://ns.adobe.com/exif/1.0/";
        enum class Input { Same, Different, Duplicate, Partial, OtherChild };
        for (const auto variant :
             { Input::Same, Input::Different, Input::Duplicate, Input::Partial,
               Input::OtherChild }) {
            SCOPED_TRACE(static_cast<int>(variant));
            std::vector fields { exif(0x9209U, make_value_view_u16(95U)),
                                 xmp_in(ns, "Flash/Fired", "True"),
                                 xmp_in(ns, "Flash/Function", "False"),
                                 xmp_in(ns, "Flash/exif:Mode", "3"),
                                 xmp_in(ns, "Flash/Return", "3"),
                                 xmp_in(ns, "Flash/RedEyeMode", "1") };
            if (variant == Input::Different)
                fields[2] = xmp_in(ns, "Flash/Function", "True");
            if (variant == Input::Partial)
                fields.pop_back();
            if (variant == Input::Duplicate)
                fields.push_back(xmp_in(ns, "Flash/Mode", "3"));
            if (variant == Input::OtherChild)
                fields.push_back(xmp_in(ns, "Flash/Unknown", "1"));
            MetaStore source;
            ASSERT_TRUE(create_metadata_store(fields, &source).ok());
            PrepareTransferRequest request;
            request.include_exif_app1 = false;
            request.loss_policy       = TransferLossPolicy::Preserve;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            if (variant != Input::Same) {
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
                EXPECT_TRUE(bundle.blocks.empty());
                if (variant == Input::Different) {
                    ASSERT_EQ(result.property_report.details.size(), 1U);
                    const auto& item = result.property_report.details.front();
                    EXPECT_EQ(item.source_entry, 2U);
                    EXPECT_EQ(item.reason, TransferOmissionReason::Conflict);
                }
                continue;
            }
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_EQ(result.property_report.omitted, 0U);
            const auto& bytes = bundle.generated_xmp_sidecar;
            ASSERT_FALSE(bytes.empty());
            const std::string_view xml(reinterpret_cast<const char*>(
                                           bytes.data()),
                                       bytes.size());
            EXPECT_NE(xml.find("<exif:Flash>95<"), std::string_view::npos);
        }
    }

    TEST(MetadataProjection, PreserveMatchingCameraDatePrecisionInBothProfiles)
    {
        constexpr std::string_view ns        = "http://ns.adobe.com/exif/1.0/";
        constexpr std::string_view time      = "2026:07:08 09:10:11";
        constexpr std::string_view original  = "2026-07-08T09:10:11.045+09:00";
        constexpr std::string_view digitized = "2026-07-08T09:10:11-05:00";
        const std::array fields { exif_in("exififd", 0x9003U, time),
                                  exif_in("exififd", 0x9004U, time),
                                  xmp_in(ns, "DateTimeOriginal", original),
                                  xmp_in(ns, "DateTimeDigitized", digitized) };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        for (const auto profile : { XmpPortableProfile::Compatibility,
                                    XmpPortableProfile::Standard }) {
            PrepareTransferRequest request;
            request.xmp_portable_profile = profile;
            request.loss_policy          = TransferLossPolicy::Strict;
            PreparedTransferBundle bundle;
            auto result = prepare_metadata_for_target(source, request, &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            const auto& bytes = bundle.generated_xmp_sidecar;
            ASSERT_FALSE(bytes.empty());
            const std::string_view xml(reinterpret_cast<const char*>(
                                           bytes.data()),
                                       bytes.size());
            EXPECT_NE(
                xml.find(
                    "<exif:DateTimeOriginal>2026-07-08T09:10:11.045+09:00<"),
                std::string_view::npos);
            EXPECT_NE(xml.find(
                          "<exif:DateTimeDigitized>2026-07-08T09:10:11-05:00<"),
                      std::string_view::npos);

            request.loss_policy          = TransferLossPolicy::Preserve;
            request.max_omission_details = 0U;
            request.xmp_conflict_policy  = XmpConflictPolicy::GeneratedWins;
            result = prepare_metadata_for_target(source, request, &bundle);
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
            EXPECT_TRUE(result.property_report.truncated);
            EXPECT_TRUE(bundle.blocks.empty());
            request.xmp_conflict_policy = XmpConflictPolicy::CurrentBehavior;
            for (const auto& competing :
                 { exif_in("exififd", 0x9011U, "+08:00"),
                   exif_in("exififd", 0x9291U, "046"),
                   xmp_in(ns, "DateTimeOriginal",
                          "2026-07-08T09:10:11.045+08:00"),
                   xmp_in(ns, "DateTimeOriginal",
                          "2026-07-08T09:10:12.045+09:00") }) {
                const std::array conflict { fields[0], fields[2], competing };
                MetaStore other;
                ASSERT_TRUE(create_metadata_store(conflict, &other).ok());
                result = prepare_metadata_for_target(other, request, &bundle);
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                    << result.message;
                EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
            }
        }
    }

    TEST(MetadataProjection, CompareExistingDatesWithTheEmittedTimestamp)
    {
        constexpr std::string_view ns   = "http://ns.adobe.com/xap/1.0/";
        constexpr std::string_view time = "2026:07:08 09:10:11";
        for (const auto profile : { XmpPortableProfile::Compatibility,
                                    XmpPortableProfile::Standard }) {
            constexpr std::array dates { "2026-07-08T09:10:11.234+09:00",
                                         "2026-07-08T09:10:12.234+09:00",
                                         "2026-07-08T09:10:11.235+09:00",
                                         "2026-07-08T09:10:11.234+08:00" };
            // Standard assembles the EXIF fraction and offset. Compatibility
            // can retain the existing alias precision for a matching second.
            const size_t cases = profile == XmpPortableProfile::Standard
                                     ? dates.size()
                                     : 2U;
            for (size_t i = 0; i < cases; ++i) {
                SCOPED_TRACE(dates[i]);
                const std::array fields { exif_in("ifd0", 0x0132U, time),
                                          exif_in("exififd", 0x9004U, time),
                                          exif_in("exififd", 0x9290U, "234"),
                                          exif_in("exififd", 0x9010U, "+09:00"),
                                          xmp_in(ns, "ModifyDate", dates[i]),
                                          xmp_in(ns, "CreateDate",
                                                 "2026-07-08T09:10:11.567Z") };
                MetaStore source;
                ASSERT_TRUE(create_metadata_store(fields, &source).ok());
                PrepareTransferRequest request;
                request.xmp_portable_profile = profile;
                request.loss_policy          = TransferLossPolicy::Preserve;
                PreparedTransferBundle bundle;
                const auto result = prepare_metadata_for_target(source, request,
                                                                &bundle);
                if (i != 0U) {
                    EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
                    EXPECT_TRUE(bundle.blocks.empty());
                    EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
                    ASSERT_FALSE(result.property_report.details.empty());
                    const auto& item = result.property_report.details.back();
                    EXPECT_EQ(item.reason, TransferOmissionReason::Conflict);
                    EXPECT_EQ(item.source_entry, 4U);
                    continue;
                }
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                const auto& bytes = bundle.generated_xmp_sidecar;
                ASSERT_FALSE(bytes.empty());
                const std::string_view xml(reinterpret_cast<const char*>(
                                               bytes.data()),
                                           bytes.size());
                EXPECT_NE(xml.find("2026-07-08T09:10:11.234+09:00"),
                          std::string_view::npos);
                EXPECT_NE(xml.find("2026-07-08T09:10:11.567Z"),
                          std::string_view::npos);
            }
        }
    }

    TEST(MetadataProjection, MisplacedInteropPointerDoesNotEstablishAnIndex)
    {
        enum class Case {
            InvalidIndex,
            WithSibling,
            MultiplePointers,
            Dirty,
            Ascii,
            Canonical,
            Orphan,
            MixedBlocks
        };
        for (const auto test :
             { Case::InvalidIndex, Case::WithSibling, Case::MultiplePointers,
               Case::Dirty, Case::Ascii, Case::Canonical, Case::Orphan,
               Case::MixedBlocks }) {
            SCOPED_TRACE(static_cast<int>(test));
            MetaStore source;
            ASSERT_NE(add_ifd0_description(&source), kInvalidEntryId);
            const BlockId exif_block    = source.add_block(BlockInfo {});
            const BlockId interop_block = source.add_block(BlockInfo {});
            const auto add = [&](BlockId block, std::string_view ifd,
                                 uint16_t tag, MetaValue value, uint16_t wire,
                                 uint32_t count   = 1U,
                                 EntryFlags flags = EntryFlags::None) {
                return add_exif_projection_value(&source, tag, value,
                                                 { WireFamily::Tiff, wire },
                                                 count, flags, block, ifd);
            };
            EntryId pointer = kInvalidEntryId;
            if (test != Case::Orphan)
                pointer = add(0U, "ifd0", 0xa005U, make_u32(128U), 4U);
            if (test == Case::MultiplePointers)
                (void)add(0U, "ifd0", 0xa005U, make_u32(256U), 4U);
            if (test == Case::Canonical)
                (void)add(exif_block, "exififd", 0xa005U, make_u32(256U), 4U);
            (void)add(exif_block, "exififd", 0x829aU, make_urational(1U, 60U),
                      5U);
            const bool ascii = test == Case::Ascii;
            const auto value
                = ascii ? make_text(source.arena(), "R98", TextEncoding::Ascii)
                        : make_bytes(source.arena(), wire_bytes("binary data"));
            const auto index = add(
                test == Case::Orphan ? kInvalidBlockId : interop_block,
                "interopifd", 1U, value, ascii ? 2U : 7U, ascii ? 4U : 11U,
                test == Case::Dirty ? EntryFlags::Dirty : EntryFlags::None);
            const bool sibling = test != Case::InvalidIndex;
            if (sibling)
                (void)add(test == Case::MixedBlocks
                              ? source.add_block(BlockInfo {})
                              : interop_block,
                          "interopifd", 0xf123U, make_u16(7U), 3U);
            source.finalize();
            PrepareTransferRequest request;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            MetaStore target;
            read_exif(bundle, &target);
            const bool reject = test == Case::InvalidIndex
                                || test == Case::WithSibling;
            const auto present = [&](std::string_view ifd, uint16_t tag) {
                return !target.find_all(make_exif_tag_key_view(ifd, tag))
                            .empty();
            };
            EXPECT_FALSE(present("ifd0", 0xa005U));
            EXPECT_TRUE(present("ifd0", 0x010eU));
            EXPECT_TRUE(present("exififd", 0x829aU));
            EXPECT_EQ(present("exififd", 0xa005U), sibling);
            EXPECT_EQ(present("interopifd", 0xf123U), sibling);
            EXPECT_EQ(present("interopifd", 1U), !reject);
            EXPECT_EQ(report_has_exif_omission(result.property_report, index),
                      reject);
            if (!reject)
                continue;

            EXPECT_TRUE(
                report_has_exif_omission(result.property_report, pointer));
            for (const auto& detail : result.property_report.details) {
                if (detail.source_entry == index) {
                    EXPECT_EQ(detail.reason, TransferOmissionReason::Invalid);
                }
                if (detail.source_entry == pointer) {
                    EXPECT_EQ(detail.reason, TransferOmissionReason::Unmapped);
                }
            }
            request.loss_policy = TransferLossPolicy::Preserve;
            const auto failed   = prepare_metadata_for_target(source, request,
                                                              &bundle);
            EXPECT_EQ(failed.code, PrepareTransferCode::PropertyLoss);
            EXPECT_NE(failed.message.find(
                          "[exif interop-pointer 0xa005 wrong-ifd]"),
                      std::string::npos);
            EXPECT_TRUE(bundle.blocks.empty());
        }
    }

    TEST(MetadataProjection, DirectoryLinksAndMpfIndexAreNotMetadataLoss)
    {
        MetaStore source;
        Entry field;
        field.key   = make_exif_tag_key(source.arena(), "exififd", 0x829AU);
        field.value = make_urational(1U, 60U);
        ASSERT_NE(source.add_entry(field), kInvalidEntryId);
        for (const auto& [ifd, tag] : std::array {
                 std::pair { "ifd0", 0x8769U }, std::pair { "ifd0", 0x8825U },
                 std::pair { "ifd0", 0x014AU },
                 std::pair { "exififd", 0xA005U },
                 std::pair { "mpf0", 0xB000U }, std::pair { "mpf0", 0xB001U },
                 std::pair { "mpf0", 0xB002U }, std::pair { "mpf0", 0xB003U },
                 std::pair { "mpf0", 0xB004U } }) {
            field.key   = make_exif_tag_key(source.arena(), ifd,
                                            static_cast<uint16_t>(tag));
            field.value = make_u32(12345U);
            ASSERT_NE(source.add_entry(field), kInvalidEntryId);
        }
        source.finalize();
        PrepareTransferRequest request;
        request.loss_policy = TransferLossPolicy::Exact;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(source, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 0U);
        MetaStore decoded;
        read_exif(bundle, &decoded);
        EXPECT_TRUE(has_exif_tag(decoded, 0x829AU));
        EXPECT_TRUE(has_exif_tag(decoded, 0x8769U));
        EXPECT_FALSE(has_exif_tag(decoded, 0xB002U));

        MetaStore unrelated;
        field.key   = make_exif_tag_key(unrelated.arena(), "exififd", 0x829AU);
        field.value = make_urational(1U, 60U);
        ASSERT_NE(unrelated.add_entry(field), kInvalidEntryId);
        field.key   = make_exif_tag_key(unrelated.arena(), "mpf0", 0xB20BU);
        field.value = make_u32(1U);
        ASSERT_NE(unrelated.add_entry(field), kInvalidEntryId);
        field.key = make_exif_tag_key(unrelated.arena(), "exififd", 0x8825U);
        ASSERT_NE(unrelated.add_entry(field), kInvalidEntryId);
        unrelated.finalize();
        request.loss_policy = TransferLossPolicy::Preserve;
        result = prepare_metadata_for_target(unrelated, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(result.property_report.affected_entries, 2U);
        EXPECT_TRUE(bundle.blocks.empty());
    }

    TEST(MetadataProjection, ReportsKodakDirectoryWithoutCopyingItsOldOffset)
    {
        MetaStore source;
        Entry make;
        make.key   = make_exif_tag_key(source.arena(), "ifd0", 0x010FU);
        make.value = make_text(source.arena(), "KODAK", TextEncoding::Ascii);
        ASSERT_NE(source.add_entry(make), kInvalidEntryId);
        Entry pointer;
        pointer.key   = make_exif_tag_key(source.arena(), "ifd0", 0x8290U);
        pointer.value = make_u32(8192U);
        const EntryId address = source.add_entry(pointer);
        ASSERT_NE(address, kInvalidEntryId);
        Entry field;
        field.key   = make_exif_tag_key(source.arena(), "mk_kodak_ifd_0",
                                        0x0001U);
        field.value = make_u16(12U);
        ASSERT_NE(source.add_entry(field), kInvalidEntryId);
        source.finalize();

        PrepareTransferRequest request;
        request.include_xmp_app1 = false;
        PreparedTransferBundle bundle;
        const auto report = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(report.status, TransferStatus::Ok) << report.message;
        ASSERT_EQ(report.property_report.details.size(), 2U) << report.message;
        const auto& lost = report.property_report.details.front();
        EXPECT_EQ(lost.source_entry, address);
        EXPECT_EQ(lost.route, TransferPropertyRoute::Exif);
        EXPECT_EQ(lost.reason, TransferOmissionReason::Unmapped);
        EXPECT_TRUE(lost.key.starts_with("ifd0/0x8290"));
        ASSERT_EQ(bundle.blocks.size(), 1U);
        MetaStore decoded;
        ASSERT_EQ(
            decode_exif_tiff(std::span(bundle.blocks[0].payload).subspan(6U),
                             decoded, {}, {})
                .status,
            ExifDecodeStatus::Ok);
        decoded.finalize();
        EXPECT_TRUE(
            decoded.find_all(make_exif_tag_key_view("ifd0", 0x8290U)).empty());
        request.loss_policy = TransferLossPolicy::Strict;
        const auto strict   = prepare_metadata_for_target(source, request,
                                                          &bundle);
        EXPECT_EQ(strict.code, PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
    }

    TEST(MetadataProjection, RebuildsProvenKodakDcsIfdAndRejectsUnprovenLinks)
    {
        constexpr std::array<uint16_t, 4U> tags { 0U, 0x03F1U, 0x0CE6U,
                                                  0x0CE7U };
        constexpr std::array<uint16_t, 4U> types { 1U, 2U, 4U, 4U };
        constexpr std::array<uint32_t, 4U> counts { 4U, 5U, 1U, 2U };
        ExifDecodeOptions options;
        options.decode_makernote = true;
        for (const bool little : { true, false }) {
            for (const bool anchor : { false, true }) {
                const KodakDcsFixture input(little, anchor);
                for (const bool callback : { false, true }) {
                    SCOPED_TRACE(::testing::Message()
                                 << "little=" << little << " anchor=" << anchor
                                 << " callback=" << callback);
                    MetaStore source;
                    if (callback) {
                        const auto memory = make_memory_random_access_source(
                            input.data);
                        std::array<std::byte, 256U> window;
                        std::array<std::byte, 512U> values;
                        window.fill(std::byte { 0xA5 });
                        values.fill(std::byte { 0x5A });
                        std::array<ExifIfdRef, 8U> ifds {};
                        const ExifRandomAccessScratch scratch { window,
                                                                values,
                                                                {} };
                        const auto read = decode_exif_tiff_random_access(
                            make_random_access_source_range(memory), source,
                            ifds, scratch, options);
                        ASSERT_EQ(read.decode.status, ExifDecodeStatus::Ok);
                        EXPECT_TRUE(read.complete());
                        source.finalize();
                    } else {
                        source = input.decode();
                    }

                    PrepareTransferRequest request;
                    request.include_xmp_app1 = false;
                    request.loss_policy      = TransferLossPolicy::Preserve;
                    PreparedTransferBundle bundle;
                    const auto result
                        = prepare_metadata_for_target(source, request, &bundle);
                    ASSERT_EQ(result.status, TransferStatus::Ok)
                        << result.message;
                    ASSERT_EQ(bundle.blocks.size(), 1U);
                    const auto& payload = bundle.blocks.front().payload;
                    ASSERT_GT(payload.size(), 14U);
                    const auto bytes = std::span(payload).subspan(6U);
                    if (anchor) {
                        EXPECT_EQ(bytes[0], input.data[0]);
                        EXPECT_EQ(bytes[1], input.data[1]);
                    }

                    MetaStore output;
                    ASSERT_EQ(
                        decode_exif_tiff(bytes, output, {}, options).status,
                        ExifDecodeStatus::Ok);
                    output.finalize();
                    const auto roots = output.find_all(
                        make_exif_tag_key_view("ifd0", 0x8290U));
                    ASSERT_EQ(roots.size(), 1U);
                    const auto child
                        = output.entry(roots.front()).value.data.u64;
                    EXPECT_NE(child, 80U);
                    ASSERT_LT(child, bytes.size());
                    ASSERT_GE(bytes.size() - child, 54U);
                    for (size_t i = 50U; i < 54U; ++i)
                        EXPECT_EQ(bytes[child + i], std::byte { 0 });
                    for (uint32_t i = 0U; i < tags.size(); ++i) {
                        const auto key
                            = make_exif_tag_key_view("mk_kodak_ifd_0", tags[i]);
                        const auto old_ids = source.find_all(key);
                        const auto new_ids = output.find_all(key);
                        ASSERT_EQ(old_ids.size(), 1U);
                        ASSERT_EQ(new_ids.size(), 1U);
                        const auto& old = source.entry(old_ids.front());
                        const auto& row = output.entry(new_ids.front());
                        EXPECT_EQ(row.maker_note_record, child + 2U + 12U * i);
                        EXPECT_EQ(row.origin.wire_type.code, types[i]);
                        EXPECT_EQ(row.origin.wire_count, counts[i]);
                        ASSERT_EQ(row.value.kind, old.value.kind);
                        if (tags[i] == 0x0CE6U) {
                            ASSERT_EQ(row.value.kind, MetaValueKind::Scalar);
                            EXPECT_EQ(row.value.data.u64, 0x12345678U);
                            continue;
                        }
                        const auto a = source.arena().span(old.value.data.span);
                        const auto b = output.arena().span(row.value.data.span);
                        EXPECT_EQ(a.size(), i == 3U ? 8U : counts[i]);
                        EXPECT_TRUE(
                            std::equal(a.begin(), a.end(), b.begin(), b.end()));
                        EXPECT_NE(row.origin.maker_note_offset,
                                  old.origin.maker_note_offset);
                    }
                }
            }
        }

        const KodakDcsFixture input(false);
        const auto valid = input.decode();
        const auto roots = valid.find_all(
            make_exif_tag_key_view("ifd0", 0x8290U));
        const auto scalars = valid.find_all(
            make_exif_tag_key_view("mk_kodak_ifd_0", 0x0CE6U));
        ASSERT_EQ(roots.size(), 1U);
        ASSERT_EQ(scalars.size(), 1U);
        for (EntryId id : { roots.front(), scalars.front() }) {
            MetaEdit edit;
            edit.set_value(id, make_u32(56U));
            expect_no_kodak_link(commit(valid, std::span(&edit, 1U)));
        }
        MetaEdit remove;
        remove.tombstone(scalars.front());
        expect_no_kodak_link(compact(commit(valid, std::span(&remove, 1U))));

        KodakDcsFixture missing(true);
        missing.put(42U, 0U, 4U);
        expect_no_kodak_link(missing.decode());
        KodakDcsFixture other(true);
        other.put(106U, 0x0201U, 2U);
        expect_no_kodak_link(other.decode());

        MetaStore duplicate = input.decode(false);
        const Entry extra   = duplicate.entry(roots.front());
        ASSERT_NE(duplicate.add_entry(extra), kInvalidEntryId);
        duplicate.finalize();
        expect_no_kodak_link(duplicate);

        for (const TransferPolicyAction action :
             { TransferPolicyAction::Drop, TransferPolicyAction::Rewrite,
               TransferPolicyAction::Invalidate }) {
            PrepareTransferRequest request;
            request.profile.makernote = action;
            expect_no_kodak_link(valid, request);
        }
        for (const bool gps : { false, true }) {
            PrepareTransferRequest request;
            request.omit_gps      = gps;
            request.omit_personal = !gps;
            expect_no_kodak_link(valid, request);
        }
        PrepareTransferRequest rendered;
        rendered.profile.safety = TransferSafetyMode::RenderedImage;
        expect_no_kodak_link(valid, rendered);
        PrepareTransferRequest descriptor;
        descriptor.has_source_raw_data_descriptor = true;
        descriptor.source_raw_data_descriptor.encoding
            = MetadataRawDataEncoding::Rendered;
        expect_no_kodak_link(valid, descriptor);
        PrepareTransferRequest tiff;
        tiff.target_format = TransferTargetFormat::Tiff;
        expect_no_kodak_link(valid, tiff);

        // A fallback policy for another vendor is not an explicit decision
        // to discard the link. An unresolved link must remain in the report.
        MetaStore fallback = input.decode(false);
        Entry unrelated;
        unrelated.key   = make_exif_tag_key(fallback.arena(), "mk_other_0", 1U);
        unrelated.value = make_u16(7U);
        ASSERT_NE(fallback.add_entry(unrelated), kInvalidEntryId);
        fallback.finalize();
        PrepareTransferRequest request;
        request.include_xmp_app1 = false;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(fallback, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        bool unmapped = false;
        for (const auto& item : result.property_report.details) {
            if (item.source_entry == roots.front()
                && item.route == TransferPropertyRoute::Exif) {
                EXPECT_EQ(item.reason, TransferOmissionReason::Unmapped);
                unmapped = true;
            }
        }
        EXPECT_TRUE(unmapped);
        MetaStore output;
        read_exif(bundle, &output);
        EXPECT_TRUE(
            output.find_all(make_exif_tag_key_view("ifd0", 0x8290U)).empty());
    }

    TEST(MetadataProjection,
         ImageFactsAccountForEachSelectedRouteAndRealReplacements)
    {
        const std::array fields {
            exif(0xA001U, make_value_view_u16(1U)),
            exif(0xA002U, make_value_view_u32(48U)),
            exif(0xA003U, make_value_view_u32(32U)),
        };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        const auto snapshot = build_transfer_source_snapshot(source);
        for (const auto target :
             { TransferTargetFormat::Jpeg, TransferTargetFormat::Png,
               TransferTargetFormat::Tiff }) {
            SCOPED_TRACE(static_cast<unsigned>(target));
            PrepareTransferRequest request;
            request.xmp_portable_profile = XmpPortableProfile::Standard;
            request.target_format        = target;
            PreparedTransferBundle bundle;
            for (const auto policy :
                 { TransferLossPolicy::Report, TransferLossPolicy::Strict,
                   TransferLossPolicy::Exact }) {
                request.loss_policy = policy;
                bundle.blocks.resize(1U);
                const auto result = prepare_metadata_for_target(source, request,
                                                                &bundle);
                const auto& report = result.property_report;
                EXPECT_EQ(report.omitted, 6U);
                EXPECT_EQ(report.target_image, 6U);
                EXPECT_EQ(report.filtered, 6U);
                EXPECT_EQ(report.reindexed, 0U);
                EXPECT_EQ(report.affected_entries, 3U);
                ASSERT_EQ(report.details.size(), 6U);
                for (size_t i = 0U; i < report.details.size(); ++i) {
                    const auto& detail = report.details[i];
                    EXPECT_EQ(detail.source_entry, i / 2U);
                    EXPECT_EQ(detail.route, i % 2 == 0U
                                                ? TransferPropertyRoute::Exif
                                                : TransferPropertyRoute::Xmp);
                    EXPECT_EQ(detail.reason,
                              TransferOmissionReason::TargetImage);
                    EXPECT_FALSE(detail.retained_elsewhere);
                    EXPECT_TRUE(detail.output_key.empty());
                }
                EXPECT_NE(report.details[0].key.find("ColorSpace"),
                          std::string::npos);
                EXPECT_NE(report.details[2].key.find("PixelXDimension"),
                          std::string::npos);
                EXPECT_NE(report.details[4].key.find("PixelYDimension"),
                          std::string::npos);
                EXPECT_EQ(result.status, policy == TransferLossPolicy::Exact
                                             ? TransferStatus::Unsupported
                                             : TransferStatus::Ok);
                EXPECT_EQ(result.code, policy == TransferLossPolicy::Exact
                                           ? PrepareTransferCode::PropertyLoss
                                           : PrepareTransferCode::None);
                EXPECT_TRUE(bundle.blocks.empty());
                EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
                EXPECT_FALSE(bundle.tiff_merge_existing_exif);
                EXPECT_EQ(bundle.empty_source,
                          policy != TransferLossPolicy::Exact);
            }
            request.max_omission_details = 0U;
            request.include_xmp_app1     = false;
            auto result = prepare_metadata_for_target_snapshot(snapshot,
                                                               request,
                                                               &bundle);
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
            EXPECT_EQ(result.property_report.target_image, 3U);
            EXPECT_TRUE(result.property_report.details.empty());
            EXPECT_TRUE(result.property_report.truncated);
            request.max_omission_details = 4U;
            request.include_xmp_app1     = true;
            auto& spec                   = request.target_image_spec;
            spec.has_dimensions          = true;
            spec.width                   = 48U;
            spec.height                  = 32U;
            spec.has_exif_color_space    = true;
            spec.exif_color_space        = 1U;
            result = prepare_metadata_for_target_snapshot(snapshot, request,
                                                          &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            EXPECT_EQ(result.property_report.omitted, 0U);
            EXPECT_EQ(bundle.blocks.size(), 2U);
            spec.width = 128U;
            result     = prepare_metadata_for_target_snapshot(snapshot, request,
                                                              &bundle);
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
            ASSERT_EQ(result.property_report.details.size(), 2U);
            EXPECT_EQ(result.property_report.details[0].source_entry, 1U);
            EXPECT_EQ(result.property_report.details[0].reason,
                      TransferOmissionReason::TargetOverride);
            EXPECT_EQ(result.property_report.details[1].reason,
                      TransferOmissionReason::TargetOverride);
            EXPECT_TRUE(bundle.blocks.empty());
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
            request.loss_policy = TransferLossPolicy::Ignore;
            result = prepare_metadata_for_target(source, request, &bundle);
            EXPECT_EQ(result.status, TransferStatus::Ok);
            EXPECT_EQ(result.property_report.omitted, 0U);
            EXPECT_EQ(bundle.blocks.size(), 2U);
        }
    }

    TEST(MetadataProjection, ValidateOnlyStructuresSelectedForTheDestination)
    {
        constexpr std::string_view regions
            = "http://www.metadataworkinggroup.com/schemas/regions/";
        for (const auto ns :
             { regions, std::string_view("urn:example:shapes") }) {
            MetaStore source;
            const BlockId block = source.add_block({});
            Entry entry;
            entry.origin.block = block;
            for (const auto& [path, kind] :
                 std::array { std::pair { "Regions", XmpContainerKind::Struct },
                              std::pair { "Regions/RegionList",
                                          XmpContainerKind::Bag } }) {
                entry.key = make_xmp_property_key(source.arena(), ns, path);
                entry.origin.wire_type
                    = make_xmp_container_entry(ns, path, kind).wire_type;
                ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            }
            // The array item has children but no structure declaration.
            entry.origin.wire_type = {};
            entry.key              = make_xmp_property_key(source.arena(), ns,
                                                           "Regions/RegionList[1]/Name");
            entry.value            = make_text(source.arena(), "excluded",
                                               TextEncoding::Utf8);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            entry.key   = make_xmp_property_key(source.arena(),
                                                "urn:example:note", "Label");
            entry.value = make_text(source.arena(), "preserved",
                                    TextEncoding::Utf8);
            ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
            source.finalize();
            const auto snapshot = build_transfer_source_snapshot(source);
            PrepareTransferRequest request;
            request.xmp_existing_namespace_policy
                = XmpExistingNamespacePolicy::PreserveCustom;
            PreparedTransferBundle bundle;
            for (const bool unchanged : { false, true }) {
                request.xmp_image_data_unchanged = unchanged;
                for (const bool from_snapshot : { false, true }) {
                    const auto result
                        = from_snapshot
                              ? prepare_metadata_for_target_snapshot(snapshot,
                                                                     request,
                                                                     &bundle)
                              : prepare_metadata_for_target(source, request,
                                                            &bundle);
                    const auto& bytes = bundle.generated_xmp_sidecar;
                    if (unchanged || ns != regions) {
                        EXPECT_NE(result.status, TransferStatus::Ok);
                        EXPECT_TRUE(bundle.blocks.empty());
                        EXPECT_TRUE(bytes.empty());
                        continue;
                    }
                    ASSERT_EQ(result.status, TransferStatus::Ok)
                        << result.message;
                    EXPECT_EQ(result.property_report.target_image, 3U);
                    ASSERT_FALSE(bytes.empty());
                    const std::string_view xml(reinterpret_cast<const char*>(
                                                   bytes.data()),
                                               bytes.size());
                    EXPECT_NE(xml.find("preserved"), std::string_view::npos);
                    EXPECT_EQ(xml.find("excluded"), std::string_view::npos);
                }
            }

            if (ns == regions) {
                request.xmp_image_data_unchanged = true;
                request.omit_personal            = true;
                EXPECT_EQ(prepare_metadata_for_target(source, request, &bundle)
                              .status,
                          TransferStatus::Ok);
                request.omit_personal            = false;
                request.xmp_image_data_unchanged = false;
                ExecutePreparedTransferSnapshotOptions edit;
                edit.prepare                = request;
                edit.execute.edit_requested = true;
                edit.execute.edit_apply     = true;
                const std::array jpeg { std::byte { 0xFF }, std::byte { 0xD8 },
                                        std::byte { 0xFF },
                                        std::byte { 0xD9 } };
                const auto applied
                    = execute_prepared_transfer_snapshot(snapshot, jpeg, edit);
                ASSERT_EQ(applied.prepared.prepare.status, TransferStatus::Ok)
                    << applied.prepared.prepare.message;
                EXPECT_EQ(applied.execute.edit_apply.status,
                          TransferStatus::Ok);
                EXPECT_GT(applied.execute.edited_output.size(), jpeg.size());
                // Excluded declarations still count against input budgets.
                request.xmp_structures.max_nodes = 1U;
                EXPECT_EQ(prepare_metadata_for_target(source, request, &bundle)
                              .status,
                          TransferStatus::LimitExceeded);
                EXPECT_TRUE(bundle.blocks.empty());
            }
        }
    }

    TEST(MetadataProjection, ImageBoundXmpRequiresAnUnchangedJpeg)
    {
        constexpr std::string_view mwg
            = "http://www.metadataworkinggroup.com/schemas/regions/";
        constexpr std::string_view dd
            = "http://ns.google.com/photos/dd/1.0/device/";
        constexpr std::string_view camera
            = "http://ns.google.com/photos/1.0/camera/";
        const std::array fields {
            make_xmp_container_entry(mwg, "Regions", XmpContainerKind::Struct),
            make_xmp_container_entry(mwg, "Regions/RegionList",
                                     XmpContainerKind::Bag),
            make_xmp_container_entry(mwg, "Regions/RegionList[1]",
                                     XmpContainerKind::Struct),
            xmp_in(mwg, "Regions/RegionList[1]/Name", "original-face"),
            make_xmp_container_entry(dd, "Container", XmpContainerKind::Struct),
            make_xmp_container_entry(dd, "Container/Directory",
                                     XmpContainerKind::Seq),
            xmp_in(dd, "Container/Directory[1]", "original-aux"),
            xmp_in("http://ns.microsoft.com/photo/1.2/", "RegionInfo",
                   "original-person"),
            xmp_in("http://ns.adobe.com/hdr-gain-map/1.0/", "Version",
                   "original-version"),
            xmp_in("http://ns.google.com/photos/1.0/container/", "Directory",
                   "original-directory"),
            xmp_in(camera, "MotionPhoto", "original-motion"),
            xmp_in(camera, "MicroVideoVersion", "original-version"),
            xmp_in("http://ns.google.com/photos/1.0/panorama/",
                   "FullPanoWidthPixels", "original-width"),
            xmp_in("http://ns.google.com/photos/1.0/depthmap/", "Data",
                   "original-depth"),
            xmp_in(mwg, "Regions.Other", "keep-dotted"),
            xmp_in(camera, "BurstID", "keep-burst"),
            xmp("Regions", "keep-other-namespace"),
        };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        const auto audit = transfer_safety_audit_from_store(
            store, TransferSafetyMode::CompatibleFile);
        EXPECT_EQ(audit.source_image_properties, 14U);
        PrepareTransferRequest request;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.max_omission_details             = 2U;
        request.target_image_spec.has_dimensions = true;
        request.target_image_spec.width          = 480U;
        request.target_image_spec.height         = 320U;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        const auto& packet = bundle.generated_xmp_sidecar;
        ASSERT_FALSE(packet.empty());
        const std::string_view xml(reinterpret_cast<const char*>(packet.data()),
                                   packet.size());
        EXPECT_EQ(xml.find("original-"), std::string_view::npos);
        EXPECT_EQ(xml.find("RegionList"), std::string_view::npos);
        EXPECT_EQ(xml.find("Directory"), std::string_view::npos);
        EXPECT_NE(xml.find("keep-dotted"), std::string_view::npos);
        EXPECT_NE(xml.find("keep-burst"), std::string_view::npos);
        EXPECT_NE(xml.find("keep-other-namespace"), std::string_view::npos);
        EXPECT_EQ(result.property_report.target_image, 14U);
        EXPECT_TRUE(result.property_report.truncated);
        ASSERT_EQ(result.property_report.details.size(), 2U);
        EXPECT_EQ(result.property_report.details.front().reason,
                  TransferOmissionReason::TargetImage);
        request.loss_policy = TransferLossPolicy::Exact;
        result = prepare_metadata_for_target(store, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
        EXPECT_TRUE(packet.empty());

        request.xmp_image_data_unchanged = true;
        result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.target_image, 0U);
        ASSERT_FALSE(packet.empty());
        const std::string_view same(reinterpret_cast<const char*>(packet.data()),
                                    packet.size());
        EXPECT_NE(same.find("original-face"), std::string_view::npos);
        EXPECT_NE(same.find("original-aux"), std::string_view::npos);
        EXPECT_NE(same.find("<rdf:Bag>"), std::string_view::npos);
        EXPECT_NE(same.find("<rdf:Seq>"), std::string_view::npos);

        request.omit_personal = true;
        result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_FALSE(packet.empty());
        const std::string_view filtered(reinterpret_cast<const char*>(
                                            packet.data()),
                                        packet.size());
        EXPECT_EQ(filtered.find("RegionList"), std::string_view::npos);
        EXPECT_EQ(filtered.find("original-person"), std::string_view::npos);
        EXPECT_EQ(filtered.find("original-face"), std::string_view::npos);
        EXPECT_NE(filtered.find("original-aux"), std::string_view::npos);
        request.omit_personal  = false;
        request.profile.safety = TransferSafetyMode::RenderedImage;
        EXPECT_EQ(prepare_metadata_for_target(store, request, &bundle).status,
                  TransferStatus::InvalidArgument);
        EXPECT_TRUE(packet.empty());
        request.profile.safety = TransferSafetyMode::CompatibleFile;
        request.target_format  = TransferTargetFormat::Png;
        EXPECT_EQ(prepare_metadata_for_target(store, request, &bundle).status,
                  TransferStatus::InvalidArgument);
        request.target_format = TransferTargetFormat::Jpeg;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::KnownPortableOnly;
        EXPECT_EQ(prepare_metadata_for_target(store, request, &bundle).status,
                  TransferStatus::InvalidArgument);
    }

    TEST(MetadataProjection, CheckOnlySuppliedXmpDimensions)
    {
        constexpr std::string_view pano
            = "http://ns.google.com/photos/1.0/panorama/";
        const std::array fields {
            xmp_in(pano, "CroppedAreaImageWidthPixels", "480"),
            xmp_in(pano, "CroppedAreaImageHeightPixels", "320"),
        };
        for (const auto& field : fields) {
            MetaStore store;
            ASSERT_TRUE(create_metadata_store({ &field, 1U }, &store).ok());
            PrepareTransferRequest request;
            request.xmp_existing_namespace_policy
                = XmpExistingNamespacePolicy::PreserveCustom;
            request.xmp_image_data_unchanged = true;
            PreparedTransferBundle bundle;
            EXPECT_EQ(
                prepare_metadata_for_target(store, request, &bundle).status,
                TransferStatus::InvalidArgument);
            auto& spec          = request.target_image_spec;
            spec.has_dimensions = true;
            spec.width          = 480U;
            spec.height         = 320U;
            EXPECT_EQ(
                prepare_metadata_for_target(store, request, &bundle).status,
                TransferStatus::Ok);
            EXPECT_FALSE(bundle.generated_xmp_sidecar.empty());
            spec.width  = 320U;
            spec.height = 480U;
            EXPECT_EQ(
                prepare_metadata_for_target(store, request, &bundle).status,
                TransferStatus::InvalidArgument);
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        }
    }

    TEST(MetadataProjection, FlatResourceReferencesHaveNoImplicitChild)
    {
        constexpr std::string_view mm = "http://ns.adobe.com/xap/1.0/mm/";
        const std::array fields {
            xmp_in(mm, "DerivedFrom", "ambiguous-reference"),
            xmp_in(mm, "DocumentID", "known-id"),
        };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        PrepareTransferRequest request;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_EQ(result.property_report.details.size(), 1U);
        EXPECT_EQ(result.property_report.details[0].reason,
                  TransferOmissionReason::Invalid);
        EXPECT_EQ(result.property_report.details[0].source_entry, 0U);
        const auto& packet = bundle.generated_xmp_sidecar;
        ASSERT_FALSE(packet.empty());
        const std::string_view xml(reinterpret_cast<const char*>(packet.data()),
                                   packet.size());
        EXPECT_NE(xml.find("known-id"), std::string_view::npos);
        EXPECT_EQ(xml.find("ambiguous-reference"), std::string_view::npos);
        request.loss_policy = TransferLossPolicy::Strict;
        result = prepare_metadata_for_target(store, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(packet.empty());
        EXPECT_TRUE(bundle.blocks.empty());
    }

    TEST(MetadataProjection,
         ReindexingUsesActualEmittedPositionsAndBoundedOriginalKeys)
    {
        constexpr std::string_view dc = "http://purl.org/dc/elements/1.1/";
        const std::array fields {
            exif_in("ifd0", 0x013BU, "person-secret"),
            xmp_in(dc, "subject[6]", "six-secret"),
            xmp_in(dc, "subject[1]", "one-secret"),
            xmp_in(dc, "subject[3]", "three-secret"),
            xmp_in("http://ns.adobe.com/exif/1.0/", "ExifImageWidth", "48"),
        };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        PrepareTransferRequest request;
        request.omit_personal                    = true;
        request.loss_policy                      = TransferLossPolicy::Exact;
        request.target_image_spec.has_dimensions = true;
        request.target_image_spec.width          = 48U;
        request.target_image_spec.height         = 32U;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(result.property_report.omitted, 0U) << result.message;
        EXPECT_EQ(result.property_report.reindexed, 2U);
        EXPECT_EQ(result.property_report.affected_entries, 2U);
        EXPECT_EQ(result.message.find("secret"), std::string::npos);
        ASSERT_EQ(result.property_report.details.size(), 2U) << result.message;
        const auto& first = result.property_report.details[0];
        const auto& last  = result.property_report.details[1];
        EXPECT_EQ(first.source_entry, 3U);
        EXPECT_EQ(last.source_entry, 1U);
        EXPECT_EQ(first.reason, TransferOmissionReason::Reindexed);
        EXPECT_EQ(first.route, TransferPropertyRoute::Xmp);
        EXPECT_TRUE(first.key.ends_with("subject[3]"));
        EXPECT_TRUE(first.output_key.ends_with("subject[2]"));
        EXPECT_TRUE(last.key.ends_with("subject[6]"));
        EXPECT_TRUE(last.output_key.ends_with("subject[3]"));
        EXPECT_TRUE(bundle.blocks.empty());
        request.loss_policy          = TransferLossPolicy::Strict;
        request.max_omission_details = 1U;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.reindexed, 2U);
        EXPECT_TRUE(result.property_report.truncated);
        EXPECT_EQ(result.property_report.details.size(), 1U);
        EXPECT_FALSE(bundle.generated_xmp_sidecar.empty());
        request.max_omission_details = 0U;
        request.loss_policy          = TransferLossPolicy::Exact;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(result.property_report.reindexed, 2U);
        EXPECT_TRUE(result.property_report.details.empty());
        EXPECT_TRUE(result.property_report.truncated);
        EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        request.xmp_include_existing = false;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.reindexed, 0U);
    }

    TEST(MetadataProjection, EmptyProjectionIsNotAnImplicitReplacement)
    {
        const std::array fields { exif(0x920AU,
                                       make_value_view_urational(50U, 1U)) };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        PrepareTransferRequest request;
        request.xmp_project_exif = false;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        EXPECT_EQ(bundle.blocks[0].kind, TransferBlockKind::Exif);
        EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        EXPECT_FALSE(bundle.remove_existing_xmp);
        request.emit_empty_xmp = true;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok);
        EXPECT_EQ(bundle.blocks.size(), 2U);
        EXPECT_FALSE(bundle.generated_xmp_sidecar.empty());
    }

    TEST(MetadataProjection,
         LossDetailsUseOriginalKeysAndBoundedTotalsWithoutValues)
    {
        const std::array entries = {
            MetadataAuthoringEntry { make_exif_tag_key_view("ifd0", 0x0100U),
                                     make_value_view_u32(888U) },
            xmp("One", "sensitive-text"), xmp("Two", "value2"),
            xmp("Three", "value3")
        };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(entries, &store).ok());
        const auto snapshot = build_transfer_source_snapshot(store);
        PrepareTransferRequest request;
        request.target_format        = TransferTargetFormat::Exr;
        request.max_omission_details = 2U;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target_snapshot(snapshot, request,
                                                           &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok);
        EXPECT_TRUE(bundle.blocks.empty());
        EXPECT_GT(result.warnings, 0U);
        EXPECT_EQ(result.property_report.affected_entries, 3U);
        EXPECT_EQ(result.property_report.omitted, 3U);
        EXPECT_TRUE(result.property_report.truncated);
        ASSERT_EQ(result.property_report.details.size(), 2U);
        EXPECT_EQ(result.property_report.details[0].source_entry, 1U);
        EXPECT_EQ(result.property_report.details[0].route,
                  TransferPropertyRoute::Exr);
        EXPECT_NE(result.message.find("One"), std::string::npos);
        EXPECT_EQ(result.message.find("sensitive-text"), std::string::npos);
        request.loss_policy          = TransferLossPolicy::Strict;
        request.max_omission_details = 0U;
        bundle.blocks.resize(1U);
        result = prepare_metadata_for_target_snapshot(snapshot, request,
                                                      &bundle);
        EXPECT_EQ(result.status, TransferStatus::Unsupported);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(result.property_report.omitted, 3U);
        EXPECT_TRUE(result.property_report.details.empty());
        EXPECT_TRUE(result.property_report.truncated);
        EXPECT_TRUE(bundle.blocks.empty());
        request.loss_policy = TransferLossPolicy::Ignore;
        result = prepare_metadata_for_target(store, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok);
        EXPECT_EQ(result.property_report.omitted, 0U);
        request.max_omission_details = 4097U;
        EXPECT_EQ(prepare_metadata_for_target(store, request, &bundle).status,
                  TransferStatus::InvalidArgument);
    }

    TEST(MetadataProjection,
         ExifOnlyRetentionAndPortableNamespaceFilteringAreDistinct)
    {
        const std::array entries = { exif(0xDEADU, make_value_view_u16(42U)),
                                     xmp("One", "private") };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(entries, &store).ok());
        PrepareTransferRequest request;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        const auto& report = result.property_report;
        ASSERT_EQ(report.details.size(), 2U) << result.message;
        EXPECT_TRUE(report.details[0].retained_elsewhere);
        EXPECT_EQ(report.details[0].route, TransferPropertyRoute::Xmp);
        EXPECT_FALSE(report.details[1].retained_elsewhere);
        EXPECT_EQ(report.details[1].reason, TransferOmissionReason::Filtered);
        EXPECT_EQ(report.retained_elsewhere, 1U);
        EXPECT_EQ(report.filtered, 1U);
        const auto packet            = bundle.generated_xmp_sidecar;
        request.loss_policy          = TransferLossPolicy::Preserve;
        request.max_omission_details = 0U;
        result = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 2U);
        EXPECT_EQ(result.property_report.retained_elsewhere, 1U);
        EXPECT_TRUE(result.property_report.truncated);
        EXPECT_TRUE(result.property_report.details.empty());
        EXPECT_EQ(packet, bundle.generated_xmp_sidecar);
        ASSERT_FALSE(bundle.blocks.empty());
        request.include_exif_app1 = false;
        result = prepare_metadata_for_target(store, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
        EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        request.include_exif_app1 = true;
        request.loss_policy = TransferLossPolicy::Strict;
        result = prepare_metadata_for_target(store, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
        EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        request.xmp_project_exif = false;
        result = prepare_metadata_for_target(store, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.filtered, 1U);
    }

    TEST(MetadataProjection,
         PrivacyFilteringPrecedesDiagnosticsAndStandardTextFallback)
    {
        const auto text = [](std::string_view s) {
            return make_value_view_text(s, TextEncoding::Ascii);
        };
        const std::array fields {
            native(2U, "cameraUuid", text("uuid-secret")),
            native(2U, "owner", text("owner-secret")),
            native(2U, "latitude", fp(12.5F)),
            native(2U, "longitude", fp(-42.5F)),
            native(2U, "altitude", fp(50.0F)),
            native(2U, "lensSerialNumber", text("lens-secret")),
            exif(0xA431U, text("body-secret")),
            exif(0xA435U, text("glass-secret")),
            exif(0x829DU, make_value_view_urational(28U, 10U)),
            xmp("Drops", "private-value")
        };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Exr;
        request.exr_mode      = TransferExrMode::StandardWithText;
        request.omit_personal = true;
        request.omit_gps      = true;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(source, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_EQ(result.property_report.details.size(), 1U) << result.message;
        EXPECT_EQ(result.property_report.details[0].source_entry, 9U);
        EXPECT_EQ(result.message.find("secret"), std::string::npos);
        EXPECT_EQ(result.message.find("private-value"), std::string::npos);
        EXPECT_EQ(result.message.find("SerialNumber"), std::string::npos);
        EXPECT_EQ(result.message.find("latitude"), std::string::npos);
        ExrAdapterBatch batch;
        ASSERT_EQ(build_prepared_exr_attribute_batch(bundle, &batch).status,
                  ExrAdapterStatus::Ok);
        ASSERT_EQ(batch.attributes.size(), 1U);
        EXPECT_EQ(batch.attributes.front().name, "aperture");
        request.loss_policy = TransferLossPolicy::Strict;
        EXPECT_EQ(prepare_metadata_for_target(source, request, &bundle).code,
                  PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
    }

    TEST(MetadataProjection, PersonalFilterCoversIptcPersonRecords)
    {
        constexpr std::string_view ext
            = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
        const std::array fields {
            xmp_in(ext, "PersonInImage[1]", "private-name"),
            xmp_in(ext, "PersonInImageWDetails[1]/PersonName", "private-detail"),
            xmp_in(ext, "PersonInImageWDetails[1]/PersonId[1]", "private-id"),
            xmp_in(ext, "PersonInImageExtra", "keep-suffix"),
            xmp("PersonInImage", "keep-other-schema"),
        };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        PrepareTransferRequest request;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        for (const bool personal : { false, true }) {
            request.omit_personal = personal;
            request.omit_gps      = !personal;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            const auto& packet = bundle.generated_xmp_sidecar;
            ASSERT_FALSE(packet.empty());
            const std::string_view xml(reinterpret_cast<const char*>(
                                           packet.data()),
                                       packet.size());
            EXPECT_NE(xml.find("keep-suffix"), std::string_view::npos);
            EXPECT_NE(xml.find("keep-other-schema"), std::string_view::npos);
            for (const auto value :
                 { "private-name", "private-detail", "private-id" })
                EXPECT_EQ(xml.find(value) == std::string_view::npos, personal)
                    << value;
            EXPECT_EQ(result.message.find("private-"), std::string::npos);
        }
    }

    TEST(MetadataProjection,
         PersonalExifAliasesAreOmittedFromNativeAndPortableXmp)
    {
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        static constexpr std::string_view kExif
            = "http://ns.adobe.com/exif/1.0/";
        static constexpr std::string_view kExifEx = "http://cipa.jp/exif/1.0/";
        static constexpr std::string_view kAux
            = "http://ns.adobe.com/exif/1.0/aux/";
        static constexpr std::string_view kDng = "http://ns.adobe.com/dng/1.0/";
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";

        const std::array fields {
            exif_in("exififd", 0xA437U, "photographer-private"),
            exif_in("exififd", 0xA438U, "editor-private"),
            exif_in("ifd1", 0x5034U, "thumbnail-artist-private"),
            exif_in("ifd1", 0x503BU, "thumbnail-copyright-private"),
            exif_in("ifd0", 0xFDE8U, "owner-private"),
            exif_in("ifd0", 0xFDE9U, "serial-private"),
            exif_in("ifd0", 0x010FU, "Example Camera"),
            exif_in("ifd0", 0x0110U, "Example Model"),
            xmp_in(kTiff, "Artist", "tiff-artist-private"),
            xmp_in(kTiff, "Copyright", "tiff-copyright-private"),
            xmp_in(kTiff, "OwnerName", "tiff-owner-private"),
            xmp_in(kTiff, "SerialNumber", "tiff-serial-private"),
            xmp_in(kTiff, "ThumbnailArtist", "tiff-thumbnail-artist-private"),
            xmp_in(kTiff, "ThumbnailCopyright",
                   "tiff-thumbnail-copyright-private"),
            xmp_in(kExif, "Photographer", "exif-photographer-private"),
            xmp_in(kExif, "ImageEditor", "exif-editor-private"),
            xmp_in(kExif, "OwnerName", "exif-owner-private"),
            xmp_in(kExif, "SerialNumber", "exif-serial-private"),
            xmp_in(kExifEx, "Photographer", "exifex-photographer-private"),
            xmp_in(kExifEx, "ImageEditor", "exifex-editor-private"),
            xmp_in(kExifEx, "OwnerName", "exifex-owner-private"),
            xmp_in(kExifEx, "SerialNumber", "exifex-serial-private"),
            xmp_in(kAux, "OwnerName", "aux-owner-private"),
            xmp_in(kAux, "SerialNumber", "aux-serial-private"),
            xmp_in(kDng, "OwnerName", "dng-owner-private"),
            xmp_in(kDng, "SerialNumber", "dng-serial-private"),
            xmp_in(kDng, "CameraSerialNumber", "camera-serial-private"),
            xmp_in(kAux, "Photographer", "aux-photographer-private"),
            xmp_in(kTiff, "ImageEditor", "tiff-editor-private"),
            xmp_in(kTiff, "OwnerNameExtra", "safe-tiff-extension"),
            xmp_in(kTiff, "SerialNumberFormat", "safe-serial-format"),
            xmp_in(kTiff, "ThumbnailArtistCredit", "safe-thumbnail-credit"),
            xmp_in(kTiff, "Model", "safe-camera-model"),
            xmp_in(kExif, "LensModel", "safe-lens-model"),
            xmp_in(kDc, "subject[1]", "safe-keyword"),
            xmp_in("https://example.test/vendor/", "OwnerName",
                   "safe-vendor-owner")
        };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());

        PrepareTransferRequest request;
        request.target_format        = TransferTargetFormat::Jpeg;
        request.xmp_portable_profile = XmpPortableProfile::Standard;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.omit_personal = true;
        PreparedTransferBundle bundle;
        const PrepareTransferResult result
            = prepare_metadata_for_target(source, request, &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_FALSE(bundle.generated_xmp_sidecar.empty());

        MetaStore decoded_exif;
        read_exif(bundle, &decoded_exif);
        const std::array<uint16_t, 6U> private_native_tags { 0xA437U, 0xA438U,
                                                             0x5034U, 0x503BU,
                                                             0xFDE8U, 0xFDE9U };
        for (const uint16_t tag : private_native_tags) {
            EXPECT_FALSE(has_exif_tag(decoded_exif, tag)) << tag;
        }
        EXPECT_TRUE(has_exif_tag(decoded_exif, 0x010FU));
        EXPECT_TRUE(has_exif_tag(decoded_exif, 0x0110U));

        MetaStore decoded_xmp;
        ASSERT_EQ(
            decode_xmp_packet(bundle.generated_xmp_sidecar, decoded_xmp).status,
            XmpDecodeStatus::Ok);
        decoded_xmp.finalize();
        struct ScopedField final {
            std::string_view schema;
            std::string_view path;
        };
        const std::array private_fields {
            ScopedField { kTiff, "Artist" },
            ScopedField { kTiff, "Copyright" },
            ScopedField { kTiff, "OwnerName" },
            ScopedField { kTiff, "SerialNumber" },
            ScopedField { kTiff, "ThumbnailArtist" },
            ScopedField { kTiff, "ThumbnailCopyright" },
            ScopedField { kExif, "Photographer" },
            ScopedField { kExif, "ImageEditor" },
            ScopedField { kExif, "OwnerName" },
            ScopedField { kExif, "SerialNumber" },
            ScopedField { kExifEx, "Photographer" },
            ScopedField { kExifEx, "ImageEditor" },
            ScopedField { kExifEx, "OwnerName" },
            ScopedField { kExifEx, "SerialNumber" },
            ScopedField { kAux, "OwnerName" },
            ScopedField { kAux, "SerialNumber" },
            ScopedField { kDng, "OwnerName" },
            ScopedField { kDng, "SerialNumber" },
            ScopedField { kDng, "CameraSerialNumber" },
            ScopedField { kAux, "Photographer" },
            ScopedField { kTiff, "ImageEditor" },
        };
        for (const ScopedField& field : private_fields) {
            EXPECT_TRUE(decoded_xmp
                            .find_all(make_xmp_property_key_view(field.schema,
                                                                 field.path))
                            .empty())
                << field.schema << field.path;
        }
        const std::array safe_fields {
            ScopedField { kTiff, "OwnerNameExtra" },
            ScopedField { kTiff, "SerialNumberFormat" },
            ScopedField { kTiff, "ThumbnailArtistCredit" },
            ScopedField { kTiff, "Model" },
            ScopedField { kExif, "LensModel" },
            ScopedField { kDc, "subject[1]" },
            ScopedField { "https://example.test/vendor/", "OwnerName" },
        };
        for (const ScopedField& field : safe_fields) {
            EXPECT_EQ(decoded_xmp
                          .find_all(make_xmp_property_key_view(field.schema,
                                                               field.path))
                          .size(),
                      1U)
                << field.schema << field.path;
        }

        const std::array native_owner_fields {
            exif_in("ifd0", 0xFDE8U, "projected-owner-private"),
            exif_in("ifd0", 0xFDE9U, "projected-serial-private")
        };
        MetaStore native_owner_source;
        ASSERT_TRUE(
            create_metadata_store(native_owner_fields, &native_owner_source)
                .ok());
        PreparedTransferBundle native_owner_bundle;
        ASSERT_EQ(prepare_metadata_for_target(native_owner_source, request,
                                              &native_owner_bundle)
                      .status,
                  TransferStatus::Ok);
        EXPECT_TRUE(native_owner_bundle.generated_xmp_sidecar.empty());
        EXPECT_TRUE(native_owner_bundle.blocks.empty());
        EXPECT_TRUE(native_owner_bundle.remove_existing_exif);
        // The donor only supplied EXIF. A missing XMP projection cannot
        // authorize the deletion of an independent destination packet.
        EXPECT_FALSE(native_owner_bundle.remove_existing_xmp);
        EXPECT_TRUE(native_owner_bundle.require_jpeg_xmp_action);
    }


    TEST(MetadataProjection,
         TruncationOfFlatTextIsVisibleEvenWhenTheBlockExists)
    {
        const std::string long_text(4097U, 'K');
        const std::array fields { MetadataAuthoringEntry {
            make_exif_tag_key_view("ifd0", 0x010EU),
            make_value_view_text(long_text, TextEncoding::Ascii) } };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Exr;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(source, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_EQ(result.property_report.details.size(), 1U);
        EXPECT_EQ(result.property_report.details[0].reason,
                  TransferOmissionReason::Unrepresentable);
        EXPECT_EQ(result.property_report.details[0].source_entry, 0U);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        ExrAdapterBatch batch;
        ASSERT_EQ(build_prepared_exr_attribute_batch(bundle, &batch).status,
                  ExrAdapterStatus::Ok);
        ASSERT_EQ(batch.attributes.size(), 1U);
        // FlatText retains the first 4096 bytes and then appends the
        // existing truncation marker. Strict preparation rejects that loss.
        const auto& payload        = batch.attributes.front().value;
        const std::string expected = long_text.substr(0U, 4096U) + "...";
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(payload.data()),
                                   payload.size()),
                  expected);
        request.loss_policy = TransferLossPolicy::Strict;
        EXPECT_EQ(prepare_metadata_for_target(source, request, &bundle).code,
                  PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
        request.loss_policy = TransferLossPolicy::Ignore;
        EXPECT_EQ(prepare_metadata_for_target(source, request, &bundle).status,
                  TransferStatus::Ok);
        EXPECT_EQ(bundle.blocks.size(), 1U);
    }


    static MetadataAuthoringEntry iim(uint16_t dataset, std::string_view value)
    {
        return { make_iptc_dataset_key_view(2U, dataset),
                 make_value_view_text(value, TextEncoding::Ascii) };
    }

    TEST(MetadataProjection, MatchIptcAgainstEmittedXmpItemsOnceInOrder)
    {
        constexpr std::string_view dc = "http://purl.org/dc/elements/1.1/";
        enum class Input { Same, Different, Swapped, Surplus, OtherLanguage };
        for (const auto variant :
             { Input::Same, Input::Different, Input::Swapped, Input::Surplus,
               Input::OtherLanguage }) {
            SCOPED_TRACE(static_cast<int>(variant));
            std::vector fields { iim(120U, "Caption"),
                                 iim(80U, "Anne"),
                                 iim(80U, "Bob"),
                                 iim(25U, "red"),
                                 iim(25U, "blue"),
                                 xmp_in(dc, "description[@xml:lang=x-default]",
                                        "Caption"),
                                 xmp_in(dc, "creator[2]", "Bob"),
                                 xmp_in(dc, "creator[1]", "Anne"),
                                 xmp_in(dc, "subject[1]", "red"),
                                 xmp_in(dc, "subject[2]", "blue") };
            if (variant == Input::Different)
                fields[4] = iim(25U, "green");
            if (variant == Input::Swapped)
                std::swap(fields[1], fields[2]);
            if (variant == Input::Surplus)
                fields.push_back(iim(25U, "blue"));
            if (variant == Input::OtherLanguage) {
                fields[5] = xmp_in(dc, "description[@xml:lang=x-default]",
                                   "Other");
                fields.push_back(
                    xmp_in(dc, "description[@xml:lang=en]", "Caption"));
            }
            MetaStore source;
            ASSERT_TRUE(create_metadata_store(fields, &source).ok());
            PrepareTransferRequest request;
            request.include_iptc_app13 = false;
            request.loss_policy        = TransferLossPolicy::Strict;
            PreparedTransferBundle bundle;
            auto result = prepare_metadata_for_target(source, request, &bundle);
            if (variant == Input::Same) {
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                EXPECT_EQ(result.property_report.omitted, 0U);
                const auto& bytes = bundle.generated_xmp_sidecar;
                ASSERT_FALSE(bytes.empty());
                const std::string_view xml(reinterpret_cast<const char*>(
                                               bytes.data()),
                                           bytes.size());
                EXPECT_LT(xml.find(">Anne<"), xml.find(">Bob<"));
                EXPECT_NE(xml.find(">Bob<"), std::string_view::npos);
                EXPECT_LT(xml.find(">red<"), xml.find(">blue<"));
                EXPECT_NE(xml.find(">blue<"), std::string_view::npos);
                EXPECT_NE(xml.find(">Caption<"), std::string_view::npos);
                for (const auto policy : { XmpConflictPolicy::ExistingWins,
                                           XmpConflictPolicy::GeneratedWins }) {
                    request.xmp_conflict_policy = policy;
                    result = prepare_metadata_for_target(source, request,
                                                         &bundle);
                    EXPECT_EQ(result.status, TransferStatus::Ok)
                        << result.message;
                    EXPECT_EQ(result.property_report.omitted, 0U);
                }
                continue;
            }
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
            EXPECT_EQ(result.property_report.omitted,
                      variant == Input::Swapped ? 2U : 1U);
            EXPECT_TRUE(bundle.blocks.empty());
            request.max_omission_details = 0U;
            request.loss_policy          = TransferLossPolicy::Preserve;
            result = prepare_metadata_for_target(source, request, &bundle);
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
            EXPECT_TRUE(result.property_report.truncated);
            EXPECT_TRUE(bundle.blocks.empty());
            if (variant != Input::Surplus) {
                request.xmp_conflict_policy = XmpConflictPolicy::GeneratedWins;
                result = prepare_metadata_for_target(source, request, &bundle);
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
                EXPECT_TRUE(result.property_report.truncated);
                EXPECT_TRUE(bundle.blocks.empty());
            }
        }
    }

    TEST(MetadataProjection, MatchIptcDateAndTimeAgainstTheEmittedOffset)
    {
        constexpr std::string_view xap = "http://ns.adobe.com/xap/1.0/";
        for (const bool same : { true, false }) {
            const std::array fields {
                exif_in("exififd", 0x9004U, "2026:07:08 09:10:11"),
                xmp_in(xap, "CreateDate", "2026-07-08T09:10:11+9:00"),
                iim(62U, "20260708"),
                iim(63U, same ? "091011+0900" : "091011+0800")
            };
            MetaStore source;
            ASSERT_TRUE(create_metadata_store(fields, &source).ok());
            PrepareTransferRequest request;
            request.include_iptc_app13   = false;
            request.loss_policy          = TransferLossPolicy::Preserve;
            request.xmp_portable_profile = XmpPortableProfile::Compatibility;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(source, request,
                                                            &bundle);
            if (same) {
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                EXPECT_EQ(result.property_report.omitted, 0U);
                const auto& bytes = bundle.generated_xmp_sidecar;
                ASSERT_FALSE(bytes.empty());
                const std::string_view xml(reinterpret_cast<const char*>(
                                               bytes.data()),
                                           bytes.size());
                EXPECT_NE(xml.find("<xmp:CreateDate>2026-07-08T09:10:11+09:00<"),
                          std::string_view::npos);
            } else {
                EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
                EXPECT_TRUE(bundle.blocks.empty());
                ASSERT_EQ(result.property_report.details.size(), 2U);
                for (const auto& item : result.property_report.details)
                    EXPECT_EQ(item.reason, TransferOmissionReason::Conflict);
            }
        }
    }

    TEST(MetadataProjection, StrictIptcIncludesRealContributionsAndRefusesLoss)
    {
        const std::array fields = { iim(55U, "20261225"),
                                    iim(60U, "110002+0900"),
                                    iim(120U, "Caption"), iim(200U, "custom") };
        MetaStore source;
        ASSERT_TRUE(create_metadata_store(fields, &source).ok());
        PrepareTransferRequest request;
        request.xmp_portable_profile = XmpPortableProfile::Standard;
        request.loss_policy          = TransferLossPolicy::Strict;
        PreparedTransferBundle bundle;
        auto result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
            << result.message;
        EXPECT_TRUE(bundle.blocks.empty());
        ASSERT_EQ(result.property_report.details.size(), 1U) << result.message;
        EXPECT_EQ(result.property_report.details[0].source_entry, 3U);
        EXPECT_EQ(result.property_report.details[0].route,
                  TransferPropertyRoute::Xmp);
        EXPECT_TRUE(result.property_report.details[0].retained_elsewhere);
        request.loss_policy = TransferLossPolicy::Preserve;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.retained_elsewhere, 1U);
        request.include_iptc_app13 = false;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss);
        EXPECT_TRUE(bundle.blocks.empty());
        request.include_iptc_app13 = true;
        request.loss_policy        = TransferLossPolicy::Strict;
        request.xmp_project_iptc = false;
        result = prepare_metadata_for_target(source, request, &bundle);
        EXPECT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.property_report.omitted, 0U);
        EXPECT_TRUE(std::any_of(bundle.blocks.begin(), bundle.blocks.end(),
                                [](const auto& b) {
                                    return b.kind == TransferBlockKind::IptcIim
                                           && !b.payload.empty();
                                }));
    }
}  // namespace
}  // namespace openmeta
