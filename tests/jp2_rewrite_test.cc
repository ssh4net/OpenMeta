// SPDX-License-Identifier: Apache-2.0

#include "icc_authoring_test_fixture.h"
#include "public_metadata_fixtures.h"

#include "openmeta/container_scan.h"
#include "openmeta/exif_tiff_decode.h"
#include "openmeta/icc_decode.h"
#include "openmeta/icc_serialize.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using Bytes                             = std::vector<std::byte>;
constexpr std::array<uint8_t, 16> kExif = { 0x4a, 0x70, 0x67, 0x54, 0x69, 0x66,
                                            0x66, 0x45, 0x78, 0x69, 0x66, 0x2d,
                                            0x3e, 0x4a, 0x50, 0x32 };
constexpr std::array<uint8_t, 16> kXmp  = { 0xbe, 0x7a, 0xcf, 0xcb, 0x97, 0xa9,
                                            0x42, 0xe8, 0x9c, 0x71, 0x99, 0x94,
                                            0x91, 0xe3, 0xaf, 0xac };
constexpr std::array<uint8_t, 16> kIptc = { 0x33, 0xc7, 0xa4, 0xd2, 0xb8, 0x1d,
                                            0x47, 0x23, 0xa0, 0xba, 0xf1, 0xa3,
                                            0xe0, 0x97, 0xad, 0x38 };
constexpr std::array<uint8_t, 16> kGeo  = { 0xb1, 0x4b, 0xf8, 0xbd, 0x08, 0x3d,
                                            0x4b, 0x43, 0xa5, 0xae, 0x8c, 0xd7,
                                            0xd5, 0xa6, 0xce, 0x03 };

static Bytes
bytes(std::string_view value)
{
    const auto* first = reinterpret_cast<const std::byte*>(value.data());
    return Bytes(first, first + value.size());
}

static void
append(Bytes* out, std::span<const std::byte> value)
{
    out->insert(out->end(), value.begin(), value.end());
}

static void
integer(Bytes* out, uint64_t value, unsigned width)
{
    for (unsigned i = width; i != 0; --i) {
        out->push_back(static_cast<std::byte>(value >> ((i - 1) * 8)));
    }
}

enum class SizeForm { Ordinary, Extended, ToEnd };

static Bytes
box(std::string_view type, const Bytes& payload,
    SizeForm form = SizeForm::Ordinary)
{
    Bytes out;
    integer(&out,
            form == SizeForm::Extended ? 1
            : form == SizeForm::ToEnd  ? 0
                                       : 8 + payload.size(),
            4);
    append(&out, bytes(type));
    if (form == SizeForm::Extended) {
        integer(&out, 16 + payload.size(), 8);
    }
    append(&out, payload);
    return out;
}

static Bytes
uuid(const std::array<uint8_t, 16>& id, std::string_view payload,
     SizeForm form = SizeForm::Ordinary)
{
    Bytes out;
    for (uint8_t value : id) {
        out.push_back(static_cast<std::byte>(value));
    }
    append(&out, bytes(payload));
    return box("uuid", out, form);
}

static Bytes
file(std::string_view brand)
{
    Bytes out  = box("jP  ", bytes(std::string_view("\r\n\x87\n", 4)));
    Bytes ftyp = bytes(brand);
    integer(&ftyp, 0, 4);
    append(&ftyp, bytes(brand));
    append(&out, box("ftyp", ftyp));
    return out;
}

static openmeta::ExecutePreparedTransferResult
rewrite(const Bytes& input, bool exif, bool xmp)
{
    openmeta::PreparedTransferBundle bundle;
    bundle.target_format = openmeta::TransferTargetFormat::Jp2;
    if (exif) {
        openmeta::PreparedTransferBlock block;
        block.route    = "jp2:box-exif";
        block.box_type = { 'E', 'x', 'i', 'f' };
        block.payload  = bytes("new-exif");
        bundle.blocks.push_back(block);
    }
    if (xmp) {
        openmeta::PreparedTransferBlock block;
        block.route    = "jp2:box-xml";
        block.box_type = { 'x', 'm', 'l', ' ' };
        block.payload  = bytes("new-xmp");
        bundle.blocks.push_back(block);
    }
    openmeta::ExecutePreparedTransferOptions options;
    options.edit_requested = true;
    options.edit_apply     = true;
    return openmeta::execute_prepared_transfer(&bundle, input, options);
}

static uint32_t
read_u32be(std::span<const std::byte> input, size_t offset) noexcept
{
    return (static_cast<uint32_t>(std::to_integer<uint8_t>(input[offset]))
            << 24U)
           | (static_cast<uint32_t>(
                  std::to_integer<uint8_t>(input[offset + 1U]))
              << 16U)
           | (static_cast<uint32_t>(
                  std::to_integer<uint8_t>(input[offset + 2U]))
              << 8U)
           | static_cast<uint32_t>(
               std::to_integer<uint8_t>(input[offset + 3U]));
}

static Bytes
make_icc_profile_with_reversed_tag_table()
{
    openmeta::test::IccAuthoringFixtureData fixture_data;
    const std::array<openmeta::MetadataAuthoringEntry, 10U> entries
        = openmeta::test::icc_authoring_fixture_entries(fixture_data);
    openmeta::MetaStore authored;
    if (!openmeta::create_metadata_store(entries, &authored).ok()) {
        return {};
    }

    const openmeta::IccProfileSerializeResult measured
        = openmeta::serialize_icc_profile(authored, {});
    if (measured.status != openmeta::IccProfileSerializeStatus::OutputTruncated
        || measured.needed < 156U) {
        return {};
    }
    Bytes profile(static_cast<size_t>(measured.needed));
    const openmeta::IccProfileSerializeResult serialized
        = openmeta::serialize_icc_profile(authored, profile);
    if (!serialized.ok() || serialized.written != profile.size()
        || read_u32be(profile, 128U) != 2U) {
        return {};
    }

    std::array<std::byte, 12U> first_record {};
    std::copy_n(profile.begin() + 132U, first_record.size(),
                first_record.begin());
    std::copy_n(profile.begin() + 144U, first_record.size(),
                profile.begin() + 132U);
    std::copy(first_record.begin(), first_record.end(),
              profile.begin() + 144U);
    return profile;
}

static bool
add_exif_bytes(openmeta::MetaStore* store, openmeta::BlockId block,
               std::string_view ifd, uint16_t tag,
               std::span<const std::byte> value, uint32_t order,
               bool byte_array = false) noexcept
{
    if (!store || value.size() > UINT32_MAX) {
        return false;
    }
    openmeta::Entry entry;
    entry.key = openmeta::make_exif_tag_key(store->arena(), ifd, tag);
    entry.value        = byte_array
                             ? openmeta::make_array(store->arena(),
                                                    openmeta::MetaElementType::U8,
                                                    value, 1U)
                             : openmeta::make_bytes(store->arena(), value);
    entry.origin.block = block;
    entry.origin.order_in_block = order;
    entry.origin.wire_type
        = openmeta::WireType { openmeta::WireFamily::Tiff, 7U };
    if (byte_array) {
        entry.origin.wire_type.code = 1U;
    }
    entry.origin.wire_count = static_cast<uint32_t>(value.size());
    return store->add_entry(entry) != openmeta::kInvalidEntryId;
}

static bool
make_icc_source_store(std::span<const std::byte> profile,
                      openmeta::MetaStore* out,
                      std::span<const std::byte> second_profile = {},
                      bool byte_array                           = false)
{
    if (!out || profile.empty()) {
        return false;
    }
    openmeta::MetaStore store;
    const openmeta::BlockId native_block = store.add_block(openmeta::BlockInfo {});
    if (native_block == openmeta::kInvalidBlockId
        || !add_exif_bytes(&store, native_block, "ifd0", 34675U, profile, 0U,
                           byte_array)) {
        return false;
    }
    const std::array<std::byte, 4U> auxiliary = {
        std::byte { 'a' }, std::byte { 'u' }, std::byte { 'x' },
        std::byte { '!' },
    };
    if (!add_exif_bytes(&store, native_block, "exififd", 34675U, auxiliary,
                        1U)) {
        return false;
    }
    const openmeta::IccDecodeResult decoded
        = openmeta::decode_icc_profile(profile, store);
    if (decoded.status != openmeta::IccDecodeStatus::Ok) {
        return false;
    }
    if (!second_profile.empty()
        && openmeta::decode_icc_profile(second_profile, store).status
               != openmeta::IccDecodeStatus::Ok) {
        return false;
    }
    store.finalize();
    *out = std::move(store);
    return true;
}

static const openmeta::PreparedTransferBlock*
find_prepared_route(const openmeta::PreparedTransferBundle& bundle,
                    std::string_view route) noexcept
{
    for (const openmeta::PreparedTransferBlock& block : bundle.blocks) {
        if (block.route == route) {
            return &block;
        }
    }
    return nullptr;
}

static bool
decode_prepared_exif(const openmeta::PreparedTransferBlock& block,
                     bool jp2_box,
                     openmeta::MetaStore* out)
{
    if (!out) {
        return false;
    }
    const size_t tiff_offset = jp2_box ? 10U : 6U;
    if (block.payload.size() < tiff_offset) {
        return false;
    }
    if (jp2_box && read_u32be(block.payload, 0U) != 6U) {
        return false;
    }
    static constexpr std::array<std::byte, 6U> kExifPrefix = {
        std::byte { 'E' }, std::byte { 'x' }, std::byte { 'i' },
        std::byte { 'f' }, std::byte { 0U }, std::byte { 0U },
    };
    if (!std::equal(kExifPrefix.begin(), kExifPrefix.end(),
                    block.payload.begin() + (jp2_box ? 4U : 0U))) {
        return false;
    }
    std::array<openmeta::ExifIfdRef, 64U> ifds {};
    const openmeta::ExifDecodeResult decoded = openmeta::decode_exif_tiff(
        std::span<const std::byte>(block.payload.data() + tiff_offset,
                                   block.payload.size() - tiff_offset),
        *out, ifds, openmeta::ExifDecodeOptions {});
    if (decoded.status != openmeta::ExifDecodeStatus::Ok) {
        return false;
    }
    out->finalize();
    return true;
}

static std::span<const std::byte>
jp2_colr_icc_profile(const openmeta::PreparedTransferBlock& block) noexcept
{
    if (block.payload.size() < 11U || read_u32be(block.payload, 0U)
                                          != block.payload.size()
        || read_u32be(block.payload, 4U)
               != openmeta::fourcc('c', 'o', 'l', 'r')
        || block.payload[8U] != std::byte { 2U }) {
        return {};
    }
    return std::span<const std::byte>(block.payload.data() + 11U,
                                      block.payload.size() - 11U);
}

static void
expect_exif_icc_scopes(const openmeta::PreparedTransferBundle& bundle,
                       std::string_view route, bool jp2_box,
                       bool expect_primary_ifd0_icc)
{
    const openmeta::PreparedTransferBlock* exif
        = find_prepared_route(bundle, route);
    ASSERT_NE(exif, nullptr);
    openmeta::MetaStore decoded_exif;
    ASSERT_TRUE(decode_prepared_exif(*exif, jp2_box, &decoded_exif));
    EXPECT_EQ(decoded_exif.find_all(
                  openmeta::make_exif_tag_key_view("ifd0", 34675U))
                  .size(),
              expect_primary_ifd0_icc ? 1U : 0U);
    const std::span<const openmeta::EntryId> auxiliary_ids
        = decoded_exif.find_all(
            openmeta::make_exif_tag_key_view("exififd", 34675U));
    ASSERT_EQ(auxiliary_ids.size(), 1U);
    const openmeta::Entry& auxiliary
        = decoded_exif.entry(auxiliary_ids.front());
    ASSERT_EQ(auxiliary.value.kind, openmeta::MetaValueKind::Bytes);
    static constexpr std::array<std::byte, 4U> kAuxiliary = {
        std::byte { 'a' }, std::byte { 'u' }, std::byte { 'x' },
        std::byte { '!' },
    };
    const std::span<const std::byte> auxiliary_value
        = decoded_exif.arena().span(auxiliary.value.data.span);
    EXPECT_TRUE(std::equal(kAuxiliary.begin(), kAuxiliary.end(),
                           auxiliary_value.begin(), auxiliary_value.end()));
}

TEST(Jp2Rewrite, ReplacesSelectedLiteralAndUuidCarriersOnly)
{
    for (std::string_view brand : { "jp2 ", "jph " }) {
        for (unsigned selected = 1; selected <= 3; ++selected) {
            SCOPED_TRACE(brand);
            SCOPED_TRACE(selected);
            const bool exif = (selected & 1) != 0;
            const bool xmp  = (selected & 2) != 0;
            Bytes input     = file(brand);
            Bytes expected  = input;
            constexpr std::string_view old_xmp = "<x:xmpmeta/>";
            const std::array<Bytes, 4> old
                = { box("Exif", bytes("old-exif")),
                    uuid(kExif, "old-exif-uuid"), box("xml ", bytes(old_xmp)),
                    uuid(kXmp, old_xmp, SizeForm::Extended) };
            for (size_t i = 0; i < old.size(); ++i) {
                append(&input, old[i]);
                if (i < 2 ? !exif : !xmp) {
                    append(&expected, old[i]);
                }
            }
            std::array<uint8_t, 16> unknown = kXmp;
            unknown.back() ^= 1;
            const std::array<Bytes, 5> preserved
                = { uuid(unknown, "unknown-uuid"), uuid(kIptc, "iptc"),
                    uuid(kGeo, "geotiff"), box("free", bytes("keep-padding")),
                    box("jp2c", bytes("keep-codestream")) };
            for (const Bytes& keep : preserved) {
                append(&input, keep);
                append(&expected, keep);
            }
            if (exif) {
                append(&expected, box("Exif", bytes("new-exif")));
            }
            if (xmp) {
                append(&expected, box("xml ", bytes("new-xmp")));
            }
            const auto result = rewrite(input, exif, xmp);
            ASSERT_EQ(result.edit_plan_status, openmeta::TransferStatus::Ok);
            ASSERT_EQ(result.edit_apply.status, openmeta::TransferStatus::Ok);
            EXPECT_EQ(result.edited_output, expected);
        }
    }
}

TEST(Jp2Rewrite,
     PreservesCleanNativeIccAndSuppressesPrimaryExifDuplicateOnly)
{
    const Bytes source_profile = make_icc_profile_with_reversed_tag_table();
    ASSERT_FALSE(source_profile.empty());

    openmeta::MetaStore source_store;
    ASSERT_TRUE(make_icc_source_store(source_profile, &source_store));
    const openmeta::IccProfileSerializeResult canonical_size
        = openmeta::serialize_icc_profile(source_store, {});
    ASSERT_EQ(canonical_size.status,
              openmeta::IccProfileSerializeStatus::OutputTruncated);
    Bytes canonical_profile(static_cast<size_t>(canonical_size.needed));
    const openmeta::IccProfileSerializeResult canonical_result
        = openmeta::serialize_icc_profile(source_store, canonical_profile);
    ASSERT_TRUE(canonical_result.ok());
    ASSERT_NE(canonical_profile, source_profile);

    openmeta::PrepareTransferRequest jp2_request;
    jp2_request.target_format = openmeta::TransferTargetFormat::Jp2;
    openmeta::PreparedTransferBundle clean_bundle;
    const openmeta::PrepareTransferResult clean_prepared
        = openmeta::prepare_metadata_for_target(source_store, jp2_request,
                                                &clean_bundle);
    ASSERT_EQ(clean_prepared.status, openmeta::TransferStatus::Ok)
        << clean_prepared.message;
    const openmeta::PreparedTransferBlock* clean_icc
        = find_prepared_route(clean_bundle, "jp2:box-jp2h-colr");
    ASSERT_NE(clean_icc, nullptr);
    const std::span<const std::byte> preserved_profile
        = jp2_colr_icc_profile(*clean_icc);
    ASSERT_EQ(preserved_profile.size(), source_profile.size());
    EXPECT_TRUE(std::equal(source_profile.begin(), source_profile.end(),
                           preserved_profile.begin()));
    expect_exif_icc_scopes(clean_bundle, "jp2:box-exif", true, false);

    // A TIFF can expose its ICC entries via two reader paths. Preserve the
    // original table layout only when every typed observation agrees.
    for (const bool conflict : { false, true }) {
        SCOPED_TRACE(conflict);
        Bytes repeated_profile = source_profile;
        if (conflict) {
            repeated_profile[80] ^= std::byte { 1 };  // ICC profile creator
        }
        openmeta::MetaStore repeated;
        ASSERT_TRUE(
            make_icc_source_store(source_profile, &repeated, repeated_profile));
        openmeta::PreparedTransferBundle bundle;
        ASSERT_EQ(openmeta::prepare_metadata_for_target(repeated, jp2_request,
                                                        &bundle)
                      .status,
                  openmeta::TransferStatus::Ok);
        const auto* block = find_prepared_route(bundle, "jp2:box-jp2h-colr");
        ASSERT_NE(block, nullptr);
        const auto actual = jp2_colr_icc_profile(*block);
        EXPECT_EQ(std::equal(actual.begin(), actual.end(),
                             source_profile.begin(), source_profile.end()),
                  !conflict);
    }

    Bytes zero_declared_profile = source_profile;
    std::fill(zero_declared_profile.begin(), zero_declared_profile.begin() + 4U,
              std::byte { 0U });
    openmeta::MetaStore zero_declared_store;
    ASSERT_TRUE(make_icc_source_store(zero_declared_profile,
                                      &zero_declared_store));
    openmeta::PreparedTransferBundle zero_declared_bundle;
    const openmeta::PrepareTransferResult zero_declared_prepared
        = openmeta::prepare_metadata_for_target(
            zero_declared_store, jp2_request, &zero_declared_bundle);
    ASSERT_EQ(zero_declared_prepared.status, openmeta::TransferStatus::Ok)
        << zero_declared_prepared.message;
    const openmeta::PreparedTransferBlock* zero_declared_icc
        = find_prepared_route(zero_declared_bundle,
                              "jp2:box-jp2h-colr");
    ASSERT_NE(zero_declared_icc, nullptr);
    const std::span<const std::byte> zero_declared_output
        = jp2_colr_icc_profile(*zero_declared_icc);
    ASSERT_FALSE(zero_declared_output.empty());
    EXPECT_FALSE(std::equal(zero_declared_profile.begin(),
                            zero_declared_profile.end(),
                            zero_declared_output.begin(),
                            zero_declared_output.end()));
    EXPECT_EQ(read_u32be(zero_declared_output, 0U),
              zero_declared_output.size());

    openmeta::MetadataTypedEditingOperation set_creator;
    set_creator.kind = openmeta::MetadataEditingOperationKind::Set;
    set_creator.entry.key
        = openmeta::make_icc_header_field_key_view(80U);
    set_creator.entry.value = openmeta::make_value_view_u32(0x4E455721U);
    const std::array<openmeta::MetadataTypedEditingOperation, 1U> edits = {
        set_creator,
    };
    openmeta::MetaStore edited_store;
    const openmeta::MetadataTypedEditingResult edited
        = openmeta::edit_metadata_typed(source_store, edits, &edited_store);
    ASSERT_TRUE(edited.ok());

    openmeta::PreparedTransferBundle edited_bundle;
    const openmeta::PrepareTransferResult edited_prepared
        = openmeta::prepare_metadata_for_target(edited_store, jp2_request,
                                                &edited_bundle);
    ASSERT_EQ(edited_prepared.status, openmeta::TransferStatus::Ok)
        << edited_prepared.message;
    const openmeta::PreparedTransferBlock* edited_icc
        = find_prepared_route(edited_bundle, "jp2:box-jp2h-colr");
    ASSERT_NE(edited_icc, nullptr);
    const std::span<const std::byte> edited_profile
        = jp2_colr_icc_profile(*edited_icc);
    ASSERT_FALSE(edited_profile.empty());
    EXPECT_FALSE(std::equal(source_profile.begin(), source_profile.end(),
                            edited_profile.begin(), edited_profile.end()));
    EXPECT_EQ(read_u32be(edited_profile, 80U), 0x4E455721U);
    expect_exif_icc_scopes(edited_bundle, "jp2:box-exif", true, false);

    // PSD strips IFD0 ICC during raster filtering. The resource should still
    // carry the verified original unless the typed profile has been edited.
    openmeta::PrepareTransferRequest psd;
    psd.target_format = openmeta::TransferTargetFormat::Psd;
    openmeta::MetaStore byte_store;
    ASSERT_TRUE(make_icc_source_store(source_profile, &byte_store, {}, true));
    openmeta::PreparedTransferBundle byte_bundle;
    ASSERT_EQ(openmeta::prepare_metadata_for_target(byte_store, psd,
                                                    &byte_bundle)
                  .status,
              openmeta::TransferStatus::Ok);
    const auto* byte_icc = find_prepared_route(byte_bundle, "psd:icc");
    ASSERT_NE(byte_icc, nullptr);
    EXPECT_EQ(byte_icc->payload, source_profile);
    for (bool dirty : { false, true }) {
        SCOPED_TRACE(dirty);
        const auto& donor = dirty ? edited_store : source_store;
        openmeta::PreparedTransferBundle bundle;
        const auto prepared = openmeta::prepare_metadata_for_target(donor, psd,
                                                                    &bundle);
        ASSERT_EQ(prepared.status, openmeta::TransferStatus::Ok)
            << prepared.message;
        const auto* block = find_prepared_route(bundle, "psd:icc");
        ASSERT_NE(block, nullptr);
        ASSERT_GE(block->payload.size(), 84U);
        if (dirty) {
            EXPECT_EQ(read_u32be(block->payload, 80U), 0x4E455721U);
        } else {
            EXPECT_EQ(block->payload, source_profile);
        }
    }

    openmeta::PrepareTransferRequest omitted_request = jp2_request;
    omitted_request.include_icc_app2 = false;
    openmeta::PreparedTransferBundle omitted_bundle;
    const openmeta::PrepareTransferResult omitted_prepared
        = openmeta::prepare_metadata_for_target(source_store, omitted_request,
                                                &omitted_bundle);
    ASSERT_EQ(omitted_prepared.status, openmeta::TransferStatus::Ok)
        << omitted_prepared.message;
    EXPECT_EQ(find_prepared_route(omitted_bundle, "jp2:box-jp2h-colr"),
              nullptr);
    expect_exif_icc_scopes(omitted_bundle, "jp2:box-exif", true, false);

    openmeta::PrepareTransferRequest removed_request = jp2_request;
    removed_request.remove_existing_icc = true;
    openmeta::PreparedTransferBundle removed_bundle;
    const openmeta::PrepareTransferResult removed_prepared
        = openmeta::prepare_metadata_for_target(source_store, removed_request,
                                                &removed_bundle);
    ASSERT_EQ(removed_prepared.status, openmeta::TransferStatus::Ok)
        << removed_prepared.message;
    EXPECT_TRUE(removed_bundle.remove_existing_icc);
    EXPECT_EQ(find_prepared_route(removed_bundle, "jp2:box-jp2h-colr"),
              nullptr);
    expect_exif_icc_scopes(removed_bundle, "jp2:box-exif", true, false);

    openmeta::PrepareTransferRequest jpeg_request;
    jpeg_request.target_format = openmeta::TransferTargetFormat::Jpeg;
    openmeta::PreparedTransferBundle jpeg_bundle;
    const openmeta::PrepareTransferResult jpeg_prepared
        = openmeta::prepare_metadata_for_target(source_store, jpeg_request,
                                                &jpeg_bundle);
    ASSERT_EQ(jpeg_prepared.status, openmeta::TransferStatus::Ok)
        << jpeg_prepared.message;
    expect_exif_icc_scopes(jpeg_bundle, "jpeg:app1-exif", false, true);
}

TEST(Jp2Rewrite, TypedFileEditsUseExifAndXmpUuidsOnlyForJp2)
{
    const Bytes tiff = openmeta::test_fixture::tiff_with_nikon_makernote();
    const std::string_view raw(reinterpret_cast<const char*>(tiff.data()),
                               tiff.size());
    constexpr std::string_view packet
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/></x:xmpmeta>";

    openmeta::PreparedTransferBundle bundle;
    bundle.target_format = openmeta::TransferTargetFormat::Jp2;
    openmeta::PreparedTransferBlock exif;
    exif.kind     = openmeta::TransferBlockKind::Exif;
    exif.route    = "jp2:box-exif";
    exif.box_type = { 'E', 'x', 'i', 'f' };
    integer(&exif.payload, 6U, 4U);
    append(&exif.payload, bytes(std::string_view("Exif\0\0", 6U)));
    append(&exif.payload, tiff);
    openmeta::PreparedTransferBlock xmp;
    xmp.kind      = openmeta::TransferBlockKind::Xmp;
    xmp.route     = "jp2:box-xml";
    xmp.box_type  = { 'x', 'm', 'l', ' ' };
    xmp.payload   = bytes(packet);
    bundle.blocks = { exif, xmp };
    openmeta::ExecutePreparedTransferOptions edit;
    edit.edit_requested = true;
    edit.edit_apply     = true;
    for (const auto brand :
         { std::string_view("jp2 "), std::string_view("jph ") }) {
        SCOPED_TRACE(brand);
        Bytes image = file(brand);
        append(&image, uuid(kExif, "old camera"));
        append(&image, uuid(kXmp, "old packet"));
        const Bytes media = box("jp2c", bytes("sample data"));
        append(&image, media);
        Bytes expected = file(brand);
        append(&expected, media);
        if (brand == "jp2 ") {
            append(&expected, uuid(kExif, raw));
            append(&expected, uuid(kXmp, packet));
        } else {
            append(&expected, box("Exif", exif.payload));
            append(&expected, box("xml ", xmp.payload));
        }
        const auto actual = openmeta::execute_prepared_transfer(&bundle, image,
                                                                edit);
        ASSERT_EQ(actual.edit_plan_status, openmeta::TransferStatus::Ok)
            << actual.edit_plan_message;
        ASSERT_EQ(actual.edit_apply.status, openmeta::TransferStatus::Ok)
            << actual.edit_apply.message;
        EXPECT_EQ(actual.edited_output, expected);
        EXPECT_EQ(bundle.blocks[0].payload, exif.payload);
        EXPECT_EQ(bundle.blocks[1].payload, xmp.payload);
    }

    // Do not reinterpret an arbitrary prefix as an EXIF header or
    // accidentally publish a partial package when the offset is invalid.
    bundle.blocks[0].payload[0] = std::byte { 0xff };
    const auto invalid
        = openmeta::execute_prepared_transfer(&bundle, file("jp2 "), edit);
    EXPECT_EQ(invalid.edit_plan_status, openmeta::TransferStatus::Malformed);
    EXPECT_TRUE(invalid.edited_output.empty());
}

TEST(Jp2Rewrite, KeepsPreservedZeroLengthBoxLast)
{
    const std::array<Bytes, 3> terminals
        = { box("jp2c", bytes("codestream"), SizeForm::ToEnd),
            uuid(kIptc, "iptc", SizeForm::ToEnd),
            uuid(kExif, "unselected-exif", SizeForm::ToEnd) };
    for (const Bytes& terminal : terminals) {
        Bytes input    = file("jph ");
        Bytes expected = input;
        append(&input, terminal);
        append(&expected, box("xml ", bytes("new-xmp")));
        append(&expected, terminal);
        const auto result = rewrite(input, false, true);
        ASSERT_EQ(result.edit_apply.status, openmeta::TransferStatus::Ok);
        EXPECT_EQ(result.edited_output, expected);
    }
}

TEST(Jp2Rewrite, ReplacesSelectedZeroLengthUuidBox)
{
    Bytes input    = file("jp2 ");
    Bytes expected = input;
    append(&input, uuid(kXmp, "old-xmp", SizeForm::ToEnd));
    append(&expected, box("xml ", bytes("new-xmp")));
    const auto result = rewrite(input, false, true);
    ASSERT_EQ(result.edit_apply.status, openmeta::TransferStatus::Ok);
    EXPECT_EQ(result.edited_output, expected);
}

TEST(Jp2Rewrite, RejectsMalformedBoxSizesWithoutOutput)
{
    std::vector<Bytes> malformed = { box("uuid", Bytes(15)),
                                     box("uuid", Bytes(15), SizeForm::Extended),
                                     bytes("short") };
    for (uint64_t size :
         { uint64_t(15), uint64_t(32), std::numeric_limits<uint64_t>::max() }) {
        Bytes extended;
        integer(&extended, 1, 4);
        append(&extended, bytes("jp2c"));
        integer(&extended, size, 8);
        malformed.push_back(extended);
    }
    for (const Bytes& tail : malformed) {
        Bytes input = file("jp2 ");
        append(&input, tail);
        const Bytes before = input;
        const auto result  = rewrite(input, true, true);
        EXPECT_EQ(result.edit_plan_status, openmeta::TransferStatus::Malformed);
        EXPECT_TRUE(result.edited_output.empty());
        EXPECT_EQ(input, before);
    }
}

struct BoundedSource {
    const Bytes* input;
    uint64_t forbidden_begin;
    uint64_t forbidden_end;
};

static openmeta::RandomAccessIoResult
read_at(void* context, uint64_t offset,
        std::span<std::byte> destination) noexcept
{
    const auto& source = *static_cast<const BoundedSource*>(context);
    if (offset > source.input->size()
        || destination.size() > source.input->size() - offset
        || (offset < source.forbidden_end
            && offset + destination.size() > source.forbidden_begin)) {
        return { openmeta::RandomAccessIoCode::IoError, 0 };
    }
    std::memcpy(destination.data(), source.input->data() + offset,
                destination.size());
    return { openmeta::RandomAccessIoCode::Ok, destination.size() };
}

TEST(Jp2Rewrite, OnlyXmpRootsAreScannedAndRemovedFromXmlBoxes)
{
    Bytes input = file("jp2 ");
    for (const std::string_view text :
         { "<gml:FeatureCollection><rdf:RDF/></gml:FeatureCollection>",
           "<?xpacket begin=''?><!-- <x:xmpmeta/> --><gml:Feature/>",
           "<rdf:RDF xmlns:rdf='urn:unrelated'/>", "<x:xmpmetadata/>",
           "<!-- preserved <rdf:RDF/> -->", "<geo title='rdf:RDF'/>" }) {
        append(&input, box("xml ", bytes(text)));
    }
    Bytes expected = input;
    append(&expected, box("xml ", bytes("new-xmp")));
    for (const std::string_view text :
         { "\xEF\xBB\xBF<?xml version='1.0'?>\n<!-- metadata -->"
           "<?xpacket begin=''?><x:xmpmeta xmlns:x='adobe:ns:meta/'/>",
           "<alt:RDF a='x' xmlns:alt = 'http://www.w3.org/1999/02/22-rdf-syntax-ns#'/>",
           "<xmpmeta xmlns=\"adobe:ns:meta/\"/>" }) {
        append(&input, box("xml ", bytes(text)));
    }
    BoundedSource context { &input, 0U, 0U };
    openmeta::RandomAccessSourceRange range;
    range.source = openmeta::make_callback_random_access_source(input.size(),
                                                                &context,
                                                                read_at);
    range.size   = input.size();
    std::array<std::byte, 32> window;
    openmeta::ContainerRandomAccessScratch scratch;
    scratch.read_window                       = window;
    scratch.window_options.minimum_read_bytes = 0U;
    std::array<openmeta::ContainerBlockRef, 10> contiguous, positional;
    const auto a = openmeta::scan_jp2(input, contiguous);
    const auto b = openmeta::scan_jp2_random_access(range, positional, scratch,
                                                    { 256, 4096, 32 });
    ASSERT_EQ(a.status, openmeta::ScanStatus::Ok);
    ASSERT_EQ(a.written, 3U);
    ASSERT_TRUE(b.complete());
    ASSERT_EQ(b.scan.written, a.written);
    for (uint32_t i = 0U; i < a.written; ++i) {
        EXPECT_EQ(contiguous[i].kind, openmeta::ContainerBlockKind::Xmp);
        EXPECT_EQ(positional[i].kind, contiguous[i].kind);
        EXPECT_EQ(positional[i].data_offset, contiguous[i].data_offset);
    }
    const auto result = rewrite(input, false, true);
    ASSERT_EQ(result.edit_apply.status, openmeta::TransferStatus::Ok);
    EXPECT_EQ(result.edited_output, expected);
}

TEST(Jp2Rewrite, PositionalUuidScanMatchesAndSkipsCodestream)
{
    for (std::string_view brand : { "jp2 ", "jph " }) {
        Bytes input = file(brand);
        append(&input, uuid(kExif, "IIExif", SizeForm::Extended));
        const uint64_t codestream_begin = input.size() + 8;
        append(&input, box("jp2c", Bytes(1024 * 1024, std::byte { 0x55 })));
        const uint64_t codestream_end = input.size();
        append(&input, uuid(kXmp, "<xmp/>", SizeForm::ToEnd));
        BoundedSource context { &input, codestream_begin, codestream_end };
        openmeta::RandomAccessSourceRange range;
        range.source
            = openmeta::make_callback_random_access_source(input.size(),
                                                           &context, read_at);
        range.size = input.size();
        std::array<std::byte, 32> window;
        openmeta::ContainerRandomAccessScratch scratch;
        scratch.read_window                       = window;
        scratch.window_options.minimum_read_bytes = 0;
        std::array<openmeta::ContainerBlockRef, 4> contiguous, positional;
        const auto a = openmeta::scan_jp2(input, contiguous);
        const auto b = openmeta::scan_jp2_random_access(range, positional,
                                                        scratch,
                                                        { 128, 512, 32 });
        ASSERT_EQ(a.status, openmeta::ScanStatus::Ok);
        ASSERT_EQ(a.written, 2U);
        ASSERT_TRUE(b.complete()) << static_cast<unsigned>(b.input.code)
                                  << " at " << b.input.failure_offset;
        ASSERT_EQ(b.scan.status, a.status);
        ASSERT_EQ(b.scan.written, a.written);
        EXPECT_LE(b.input.bytes_requested, 512U);
        for (uint32_t i = 0; i < a.written; ++i) {
            EXPECT_EQ(positional[i].kind, contiguous[i].kind);
            EXPECT_EQ(positional[i].format, contiguous[i].format);
            EXPECT_EQ(positional[i].outer_offset, contiguous[i].outer_offset);
            EXPECT_EQ(positional[i].outer_size, contiguous[i].outer_size);
            EXPECT_EQ(positional[i].data_offset, contiguous[i].data_offset);
            EXPECT_EQ(positional[i].data_size, contiguous[i].data_size);
        }
    }
}
}  // namespace
