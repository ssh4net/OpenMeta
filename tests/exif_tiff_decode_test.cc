// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exif_tiff_decode.h"

#include "../src/openmeta/exif_tiff_decode_internal.h"
#include "../src/openmeta/raf_decode_internal.h"
#include "openmeta/byte_arena.h"
#include "openmeta/meta_edit.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/simple_meta.h"
#include "openmeta/vendor_raw_processing.h"
#include "openmeta/xmp_dump.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
#    include <zlib.h>
#endif

namespace openmeta {
namespace {

    static void append_bytes(std::vector<std::byte>* out, std::string_view s)
    {
        for (const char c : s) {
            out->push_back(static_cast<std::byte>(c));
        }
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


    static void append_u64le(std::vector<std::byte>* out, uint64_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 16) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 24) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 32) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 40) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 48) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 56) & 0xFF) });
    }


    static void append_u16be(std::vector<std::byte>* out, uint16_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) });
    }


    static void append_u32be(std::vector<std::byte>* out, uint32_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 24) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 16) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) });
    }

    static void append_jpeg_segment(std::vector<std::byte>* out,
                                    uint16_t marker,
                                    std::span<const std::byte> payload)
    {
        out->push_back(std::byte { 0xFF });
        out->push_back(std::byte { static_cast<uint8_t>(marker & 0xFF) });
        const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2U);
        append_u16be(out, seg_len);
        out->insert(out->end(), payload.begin(), payload.end());
    }


    static void write_u32le_at(std::vector<std::byte>* out, size_t off,
                               uint32_t v)
    {
        ASSERT_TRUE(out != nullptr);
        ASSERT_LE(off + 4U, out->size());
        (*out)[off + 0U] = std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) };
        (*out)[off + 1U] = std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) };
        (*out)[off + 2U] = std::byte { static_cast<uint8_t>((v >> 16) & 0xFF) };
        (*out)[off + 3U] = std::byte { static_cast<uint8_t>((v >> 24) & 0xFF) };
    }


    static void write_i32le_at(std::vector<std::byte>* out, size_t off,
                               int32_t v)
    {
        uint32_t bits = 0U;
        std::memcpy(&bits, &v, sizeof(bits));
        write_u32le_at(out, off, bits);
    }


    static uint32_t f32_bits(float v) noexcept
    {
        uint32_t bits = 0U;
        std::memcpy(&bits, &v, sizeof(bits));
        return bits;
    }


    static std::string_view arena_string(const ByteArena& arena,
                                         const MetaValue& v)
    {
        const std::span<const std::byte> bytes = arena.span(v.data.span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }


    struct TiffCallbackState final {
        std::span<const std::byte> bytes;
        uint64_t max_bytes   = UINT64_MAX;
        uint64_t max_request = 0U;
        uint32_t calls       = 0U;
    };


    static RandomAccessIoResult
    tiff_read_at(void* context, uint64_t offset,
                 std::span<std::byte> destination) noexcept
    {
        TiffCallbackState* state = static_cast<TiffCallbackState*>(context);
        state->calls += 1U;
        if (destination.size() > state->max_request) {
            state->max_request = destination.size();
        }
        uint64_t available = 0U;
        if (offset <= state->bytes.size()) {
            available = static_cast<uint64_t>(state->bytes.size()) - offset;
        }
        uint64_t count = static_cast<uint64_t>(destination.size());
        if (count > available) {
            count = available;
        }
        if (count > state->max_bytes) {
            count = state->max_bytes;
        }
        if (count != 0U) {
            std::memcpy(destination.data(),
                        state->bytes.data() + static_cast<size_t>(offset),
                        static_cast<size_t>(count));
        }
        return RandomAccessIoResult { RandomAccessIoCode::Ok, count };
    }

    static MetaKeyView exif_key(std::string_view ifd, uint16_t tag);


    static std::vector<std::byte>
    make_minolta_parent_tiff(uint32_t settings_offset)
    {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, 8U);

        append_u16le(&tiff, 2U);
        append_u16le(&tiff, 0x010FU);
        append_u16le(&tiff, 2U);
        append_u32le(&tiff, 8U);
        append_u32le(&tiff, 38U);
        append_u16le(&tiff, 0x8769U);
        append_u16le(&tiff, 4U);
        append_u32le(&tiff, 1U);
        append_u32le(&tiff, 46U);
        append_u32le(&tiff, 0U);
        append_bytes(&tiff, "Minolta");
        tiff.push_back(std::byte { 0 });

        append_u16le(&tiff, 1U);
        append_u16le(&tiff, 0x927CU);
        append_u16le(&tiff, 7U);
        append_u32le(&tiff, 66U);
        append_u32le(&tiff, 64U);
        append_u32le(&tiff, 0U);

        append_u16le(&tiff, 5U);
        const uint16_t main_tags[4] = { 0x0100U, 0x0101U, 0x0102U,
                                        0x0103U };
        const uint32_t main_values[4] = { 640U, 480U, 1U, 7U };
        for (uint32_t i = 0U; i < 4U; ++i) {
            append_u16le(&tiff, main_tags[i]);
            append_u16le(&tiff, 4U);
            append_u32le(&tiff, 1U);
            append_u32le(&tiff, main_values[i]);
        }
        append_u16le(&tiff, 0x0114U);
        append_u16le(&tiff, 7U);
        append_u32le(&tiff, 6U);
        append_u32le(&tiff, settings_offset);
        append_u32le(&tiff, 0U);

        tiff.resize(230U, std::byte { 0 });
        const uint8_t settings[6] = { 0x01U, 0x02U, 0x03U,
                                      0x04U, 0x05U, 0x06U };
        const uint8_t decoy[6] = { 0x11U, 0x22U, 0x33U,
                                   0x44U, 0x55U, 0x66U };
        for (uint32_t i = 0U; i < 6U; ++i) {
            tiff[160U + i] = std::byte { settings[i] };
            tiff[224U + i] = std::byte { decoy[i] };
        }
        return tiff;
    }


    static void expect_minolta_parent_tiff_values(const MetaStore& store)
    {
        const std::span<const EntryId> main_ids = store.find_all(
            exif_key("mk_minolta0", 0x0100U));
        ASSERT_EQ(main_ids.size(), 1U);
        const Entry& main = store.entry(main_ids[0]);
        EXPECT_EQ(main.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(main.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(main.value.data.u64, 640U);

        const uint16_t derived_tags[3] = { 0x0000U, 0x0001U, 0x0002U };
        const uint16_t derived_values[3] = { 0x0102U, 0x0304U, 0x0506U };
        for (uint32_t i = 0U; i < 3U; ++i) {
            const std::span<const EntryId> ids = store.find_all(exif_key(
                "mk_minolta_camerasettings5d_0", derived_tags[i]));
            ASSERT_EQ(ids.size(), 1U);
            const Entry& entry = store.entry(ids[0]);
            EXPECT_EQ(entry.value.kind, MetaValueKind::Scalar);
            EXPECT_EQ(entry.value.elem_type, MetaElementType::U16);
            EXPECT_EQ(entry.value.data.u64, derived_values[i]);
            EXPECT_TRUE(any(entry.flags, EntryFlags::Derived));
        }
    }


    static void expect_minolta_settings_unreadable(const MetaStore& store)
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_minolta0", 0x0114U));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_TRUE(any(store.entry(ids[0]).flags, EntryFlags::Unreadable));
    }


    static MetaKeyView exif_key(std::string_view ifd, uint16_t tag)
    {
        MetaKeyView key;
        key.kind              = MetaKeyKind::ExifTag;
        key.data.exif_tag.ifd = ifd;
        key.data.exif_tag.tag = tag;
        return key;
    }


    static void append_tiff_field(std::vector<std::byte>* tiff, uint16_t tag,
                                  uint16_t type, uint32_t count, uint32_t data)
    {
        append_u16le(tiff, tag);
        append_u16le(tiff, type);
        append_u32le(tiff, count);
        append_u32le(tiff, data);
    }

    TEST(ExifTiffDecodeTest, NikonLayoutAuditBoundsTheNestedPreview)
    {
        enum class Layout {
            Complete,
            NoPreview,
            ShortPayload,
            BadPointer,
            BadType,
            DuplicateOffset,
            MissingLength,
            Overlap,
            Chained,
            Oversized
        };
        using enum Layout;
        for (const bool little : { false, true }) {
            const auto u16 = little ? append_u16le : append_u16be;
            const auto u32 = little ? append_u32le : append_u32be;
            for (const auto layout :
                 { Complete, NoPreview, ShortPayload, BadPointer, BadType,
                   DuplicateOffset, MissingLength, Overlap, Chained,
                   Oversized }) {
                SCOPED_TRACE(little);
                SCOPED_TRACE(static_cast<int>(layout));
                std::vector<std::byte> note;
                append_bytes(&note, std::string_view("Nikon\0\2\0\0\0", 10U));
                append_bytes(&note, little ? "II" : "MM");
                u16(&note, 42U);
                u32(&note, 8U);
                u16(&note, 1U);
                u16(&note, layout == NoPreview ? 1U : 0x0011U);
                u16(&note, 4U);
                u32(&note, 1U);
                u32(&note, layout == BadPointer ? UINT32_MAX : 26U);
                u32(&note, 0U);
                if (layout != NoPreview) {
                    u16(&note, 2U);
                    u16(&note, 0x0201U);
                    u16(&note, layout == BadType ? 3U : 4U);
                    u32(&note, 1U);
                    u32(&note, layout == Overlap ? 26U : 56U);
                    u16(&note, layout == DuplicateOffset ? 0x0201U
                               : layout == MissingLength ? 0x0100U
                                                         : 0x0202U);
                    u16(&note, 4U);
                    u32(&note, 1U);
                    u32(&note, layout == Oversized ? UINT32_MAX : 4U);
                    u32(&note, layout == Chained ? 26U : 0U);
                    append_bytes(&note,
                                 layout == ShortPayload ? "ABC" : "ABCD");
                }
                MetaStore store;
                Entry entry;
                entry.key   = make_exif_tag_key(store.arena(), "exififd",
                                                0x927CU);
                entry.value = make_bytes(store.arena(), note);
                ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
                store.finalize();
                const auto audit = makernote_layout_transfer_audit_from_store(
                    store);
                const bool contained = layout == Complete
                                       || layout == NoPreview;
                EXPECT_TRUE(audit.embedded_tiff_validation_available);
                EXPECT_EQ(audit.embedded_tiff_validation_passed, contained);
                EXPECT_EQ(audit.embedded_tiff_offsets_self_contained,
                          contained);
                EXPECT_FALSE(audit.vendor_private_offsets_verified);
                EXPECT_FALSE(audit.semantic_roundtrip_validation_available);
            }
        }
    }

    TEST(ExifTiffDecodeTest, NikonPreviewAliasesFollowTheirOuterOwners)
    {
        // A type 1 MakerNote with no private rows. All three preview aliases
        // must refer to the thumbnail IFD, not to the opaque MakerNote.
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, 8U);
        append_u16le(&tiff, 2U);
        append_tiff_field(&tiff, 0x010FU, 2U, 6U, 122U);
        append_tiff_field(&tiff, 0x8769U, 4U, 1U, 38U);
        append_u32le(&tiff, 70U);
        append_u16le(&tiff, 1U);
        append_tiff_field(&tiff, 0x927CU, 7U, 14U, 56U);
        append_u32le(&tiff, 0U);
        append_bytes(&tiff, std::string_view("Nikon\0\1\0", 8U));
        append_u16le(&tiff, 0U);
        append_u32le(&tiff, 0U);
        append_u16le(&tiff, 3U);
        append_tiff_field(&tiff, 0x0103U, 3U, 1U, 6U);
        append_tiff_field(&tiff, 0x0201U, 4U, 1U, 112U);
        append_tiff_field(&tiff, 0x0202U, 4U, 1U, 10U);
        append_u32le(&tiff, 0U);
        append_bytes(&tiff, "THUMB-IFD!");
        append_bytes(&tiff, std::string_view("NIKON\0", 6U));

        MetaStore store;
        ExifDecodeOptions options;
        options.decode_makernote = true;
        std::array<ExifIfdRef, 8U> ifds {};
        const auto decoded = decode_exif_tiff(tiff, store, ifds, options);
        ASSERT_EQ(decoded.status, ExifDecodeStatus::Ok);
        EXPECT_EQ(decoded.entries_decoded, 9U);
        store.finalize();
        constexpr uint16_t tags[] = { 0x0103U, 0x0201U, 0x0202U };
        for (const uint16_t tag : tags) {
            const auto originals = store.find_all(exif_key("ifd1", tag));
            const auto aliases   = store.find_all(
                exif_key("mk_nikon_preview_0", tag));
            ASSERT_EQ(originals.size(), 1U);
            ASSERT_EQ(aliases.size(), 1U);
            const Entry& owner = store.entry(originals.front());
            const Entry& alias = store.entry(aliases.front());
            EXPECT_TRUE(any(alias.flags, EntryFlags::Derived));
            EXPECT_EQ(alias.origin.block, owner.origin.block);
            EXPECT_EQ(alias.origin.order_in_block, owner.origin.order_in_block);
            EXPECT_EQ(alias.origin.maker_note_offset, 0U);
            EXPECT_EQ(alias.maker_note_record, 0U);
        }
        EXPECT_EQ(
            makernote_transfer_audit_from_store(store).decoded_only_entry_count,
            0U);

        PrepareTransferRequest request;
        request.target_format        = TransferTargetFormat::Jpeg;
        request.include_icc_app2     = false;
        request.include_iptc_app13   = false;
        request.profile.safety       = TransferSafetyMode::CompatibleFile;
        request.profile.makernote    = TransferPolicyAction::Keep;
        request.loss_policy          = TransferLossPolicy::Preserve;
        request.max_omission_details = 8U;
        PreparedTransferBundle bundle;
        const auto kept = prepare_metadata_for_target(store, request, &bundle);
        ASSERT_EQ(kept.status, TransferStatus::Ok) << kept.message;
        // XMP cannot express either the note or IFD1 Compression. EXIF
        // retained both. The two layout offsets have no portable meaning.
        EXPECT_EQ(kept.property_report.omitted, 2U);
        EXPECT_EQ(kept.property_report.retained_elsewhere, 2U);
        for (const auto& item : kept.property_report.details) {
            EXPECT_EQ(item.route, TransferPropertyRoute::Xmp);
            EXPECT_EQ(item.key.find("mk_nikon"), std::string::npos);
        }

        request.max_omission_details = 0U;
        request.loss_policy          = TransferLossPolicy::Strict;
        EXPECT_EQ(prepare_metadata_for_target(store, request, &bundle).code,
                  PrepareTransferCode::PropertyLoss);
        request.loss_policy    = TransferLossPolicy::Preserve;
        request.profile.safety = TransferSafetyMode::RenderedImage;
        const auto rendered    = prepare_metadata_for_target(store, request,
                                                             &bundle);
        EXPECT_EQ(rendered.code, PrepareTransferCode::PropertyLoss);
        EXPECT_EQ(rendered.property_report.omitted, 2U);
        EXPECT_EQ(rendered.property_report.filtered, 1U);
        EXPECT_TRUE(rendered.property_report.details.empty());
        EXPECT_TRUE(bundle.blocks.empty());

        // With XMP deselected, an explicit EXIF drop is the sole omission.
        request.include_xmp_app1  = false;
        request.profile.safety    = TransferSafetyMode::CompatibleFile;
        request.profile.makernote = TransferPolicyAction::Drop;
        const auto dropped        = prepare_metadata_for_target(store, request,
                                                                &bundle);
        ASSERT_EQ(dropped.status, TransferStatus::Ok) << dropped.message;
        EXPECT_EQ(dropped.property_report.omitted, 1U);
        EXPECT_EQ(dropped.property_report.filtered, 1U);
        bool explicit_drop = false;
        for (const auto& policy : bundle.policy_decisions) {
            if (policy.subject == TransferPolicySubject::MakerNote)
                explicit_drop = policy.reason
                                == TransferPolicyReason::ExplicitDrop;
        }
        EXPECT_TRUE(explicit_drop);
        request.profile.makernote = TransferPolicyAction::Keep;
        request.omit_personal     = true;
        const auto privacy        = prepare_metadata_for_target(store, request,
                                                                &bundle);
        ASSERT_EQ(privacy.status, TransferStatus::Ok) << privacy.message;
        EXPECT_EQ(privacy.property_report.omitted, 0U);

        // The same limit applies whether an alias has an owner or a
        // synthetic block. Stop before the final mirror can be appended.
        MetaStore limited;
        options.limits.max_total_entries = 8U;
        const auto capped = decode_exif_tiff(tiff, limited, ifds, options);
        EXPECT_EQ(capped.status, ExifDecodeStatus::LimitExceeded);
        EXPECT_EQ(capped.entries_decoded, 8U);
        EXPECT_EQ(limited.entries().size(), 8U);
    }

    TEST(ExifTiffDecodeTest, LaterDirectoriesDoNotRepeatNikonPreviewAliases)
    {
        for (const bool callback : { false, true }) {
            for (const bool mpf : { false, true }) {
                SCOPED_TRACE(callback);
                SCOPED_TRACE(mpf);
                // A single store can receive both an APP1 TIFF and a later
                // APP2 MPF index. A fresh TIFF can also use the same tokens.
                MetaStore store;
                Entry previous;
                previous.key   = make_exif_tag_key(store.arena(), "mk_nikon_0",
                                                   1U);
                previous.value = make_u16(1U);
                ASSERT_NE(store.add_entry(previous), kInvalidEntryId);
                previous.key   = make_exif_tag_key(store.arena(), "ifd1",
                                                   0x0103U);
                previous.value = make_u16(6U);
                ASSERT_NE(store.add_entry(previous), kInvalidEntryId);

                std::vector<std::byte> tiff;
                append_bytes(&tiff, "II");
                append_u16le(&tiff, 42U);
                append_u32le(&tiff, 8U);
                append_u16le(&tiff, 1U);
                append_u16le(&tiff, mpf ? 0xB001U : 0x0213U);
                append_u16le(&tiff, mpf ? 4U : 3U);
                append_u32le(&tiff, 1U);
                append_u32le(&tiff, 1U);
                append_u32le(&tiff, 0U);

                ExifDecodeOptions options;
                if (mpf)
                    options.tokens.ifd_prefix = "mpf";
                ExifDecodeResult result;
                if (callback) {
                    TiffCallbackState state { tiff };
                    const auto source = make_callback_random_access_source(
                        tiff.size(), &state, tiff_read_at);
                    std::array<std::byte, 32> window {};
                    std::array<std::byte, 64> value {};
                    ExifRandomAccessScratch scratch;
                    scratch.read_window = window;
                    scratch.value       = value;
                    const auto decoded  = decode_exif_tiff_random_access(
                        make_random_access_source_range(source), store, {},
                        scratch, options);
                    ASSERT_TRUE(decoded.input.ok());
                    result = decoded.decode;
                } else {
                    result = decode_exif_tiff(tiff, store, {}, options);
                }
                ASSERT_EQ(result.status, ExifDecodeStatus::Ok);
                EXPECT_EQ(result.entries_decoded, 1U);
                EXPECT_EQ(store.entries().size(), 3U);
                store.finalize();
                EXPECT_EQ(store
                              .find_all(exif_key(mpf ? "mpf0" : "ifd0",
                                                 mpf ? 0xB001U : 0x0213U))
                              .size(),
                          1U);
            }
        }
    }

    // Three IFD0 entries, one child directory, then two ASCII values.
    static std::vector<std::byte> modification_tiff(bool big_endian, bool date,
                                                    bool link, bool duplicate)
    {
        const auto u16 = big_endian ? append_u16be : append_u16le;
        const auto u32 = big_endian ? append_u32be : append_u32le;
        std::vector<std::byte> bytes;
        append_bytes(&bytes, big_endian ? "MM" : "II");
        u16(&bytes, 42U);
        u32(&bytes, 8U);
        u16(&bytes, 3U);
        u16(&bytes, date ? 0x0132U : 0x013BU);
        u16(&bytes, 2U);
        u32(&bytes, 20U);
        u32(&bytes, 80U);
        for (unsigned n = 0U; n != 2U; ++n) {
            u16(&bytes, (n == 0U ? link : duplicate)
                            ? 0x8769U
                            : (n == 0U ? 0xC700U : 0xC701U));
            u16(&bytes, 4U);
            u32(&bytes, 1U);
            u32(&bytes, 50U);
        }
        u32(&bytes, 0U);
        u16(&bytes, 2U);
        u16(&bytes, 0x9010U);
        u16(&bytes, 2U);
        u32(&bytes, 7U);
        u32(&bytes, 100U);
        u16(&bytes, 0x9290U);
        u16(&bytes, 2U);
        u32(&bytes, 3U);
        append_bytes(&bytes, std::string_view("03\0\0", 4U));
        u32(&bytes, 0U);
        append_bytes(&bytes,
                     std::string_view("2026:12:31 01:02:03\0-04:30\0", 27U));
        return bytes;
    }


    TEST(ExifTiffDecodeTest, ProjectsOnlyLinkedModificationTimeCompanions)
    {
        enum class Source { Linked, DuplicatePointer, SeparatePayloads };
        for (const auto kind : { Source::Linked, Source::DuplicatePointer,
                                 Source::SeparatePayloads }) {
            for (const bool callback : { false, true }) {
                for (const bool big_endian : { false, true }) {
                    MetaStore store;
                    const bool split = kind == Source::SeparatePayloads;
                    ExifDecodeOptions options;
                    options.include_pointer_tags = big_endian;
                    for (unsigned n = 0U; n < (split ? 2U : 1U); ++n) {
                        const auto bytes = modification_tiff(
                            big_endian, n == 0U, !split || n == 1U,
                            kind == Source::DuplicatePointer);
                        if (callback) {
                            TiffCallbackState state { bytes };
                            const auto input
                                = make_callback_random_access_source(
                                    bytes.size(), &state, tiff_read_at);
                            std::array<std::byte, 32> window {}, value {};
                            ExifRandomAccessScratch scratch;
                            scratch.read_window = window;
                            scratch.value       = value;
                            const auto res = decode_exif_tiff_random_access(
                                make_random_access_source_range(input), store,
                                {}, scratch, options);
                            ASSERT_TRUE(res.complete());
                            ASSERT_EQ(res.decode.status, ExifDecodeStatus::Ok);
                        } else {
                            ASSERT_EQ(decode_exif_tiff(bytes, store, {}, options)
                                          .status,
                                      ExifDecodeStatus::Ok);
                        }
                    }
                    store.finalize();
                    ASSERT_EQ(
                        store.find_all(exif_key("exififd", 0x9010U)).size(),
                        1U);
                    ASSERT_EQ(
                        store.find_all(exif_key("exififd", 0x9290U)).size(),
                        1U);
                    XmpPortableOptions profile;
                    profile.profile = XmpPortableProfile::Standard;
                    std::array<std::byte, 4096> out {};
                    const auto result = dump_xmp_portable(store, out, profile);
                    ASSERT_EQ(result.status, XmpDumpStatus::Ok);
                    const std::string_view packet(
                        reinterpret_cast<const char*>(out.data()),
                        static_cast<size_t>(result.written));
                    const auto expected
                        = kind == Source::Linked
                              ? "<xmp:ModifyDate>2026-12-31T01:02:03.03-04:30</xmp:ModifyDate>"
                              : "<xmp:ModifyDate>2026-12-31T01:02:03</xmp:ModifyDate>";
                    EXPECT_NE(packet.find(expected), std::string_view::npos)
                        << packet;
                }
            }
        }
    }


    TEST(ExifTiffDecodeTest, SharedArenaBudgetStopsAliasedValueAmplification)
    {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, 8U);
        append_u16le(&tiff, 2U);
        for (uint16_t tag : { uint16_t { 0x010E }, uint16_t { 0x010F } }) {
            append_u16le(&tiff, tag);
            append_u16le(&tiff, 2U);  // ASCII
            append_u32le(&tiff, 8U);
            append_u32le(&tiff, 38U);  // Both entries alias one source value.
        }
        append_u32le(&tiff, 0U);
        append_bytes(&tiff, "1234567");
        tiff.push_back(std::byte { 0 });

        ExifDecodeOptions options;
        options.limits.max_arena_bytes = 20U;
        MetaStore store;
        const ExifDecodeResult result = decode_exif_tiff(tiff, store, {},
                                                         options);

        EXPECT_EQ(result.status, ExifDecodeStatus::LimitExceeded);
        EXPECT_TRUE(store.resource_limit_exceeded());
        EXPECT_LE(store.arena().bytes().size(), 20U);
        EXPECT_LT(store.entries().size(), 2U);
    }

    TEST(ExifTiffDecodeTest, SharedDecodeWorkBudgetStopsAliasedTextScans)
    {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, 8U);
        append_u16le(&tiff, 2U);
        for (uint16_t tag : { uint16_t { 0x010E }, uint16_t { 0x010F } }) {
            append_u16le(&tiff, tag);
            append_u16le(&tiff, 2U);
            append_u32le(&tiff, 20U);
            append_u32le(&tiff, 38U);
        }
        append_u32le(&tiff, 0U);
        append_bytes(&tiff, "12345678901234567890");

        ExifDecodeOptions options;
        options.limits.max_total_decode_work_bytes = 50U;
        MetaStore store;
        const ExifDecodeResult result = decode_exif_tiff(tiff, store, {},
                                                         options);

        EXPECT_EQ(result.status, ExifDecodeStatus::LimitExceeded);
        EXPECT_EQ(result.limit_reason,
                  ExifLimitReason::MaxTotalDecodeWorkBytes);
        EXPECT_EQ(result.decode_work_bytes, 44U);
        EXPECT_EQ(store.entries().size(), 1U);

        TiffCallbackState callback { tiff };
        const RandomAccessSource source
            = make_callback_random_access_source(tiff.size(), &callback,
                                                 tiff_read_at);
        std::array<std::byte, 32> read_window {};
        std::array<std::byte, 64> value_scratch {};
        ExifRandomAccessScratch scratch;
        scratch.read_window = read_window;
        scratch.value       = value_scratch;
        MetaStore callback_store;
        const ExifRandomAccessDecodeResult callback_result
            = decode_exif_tiff_random_access(make_random_access_source_range(
                                                 source),
                                             callback_store, {}, scratch,
                                             options);

        EXPECT_TRUE(callback_result.input.ok());
        EXPECT_EQ(callback_result.decode.status, result.status);
        EXPECT_EQ(callback_result.decode.limit_reason, result.limit_reason);
        EXPECT_EQ(callback_result.decode.decode_work_bytes,
                  result.decode_work_bytes);
        EXPECT_EQ(callback_store.entries().size(), store.entries().size());
    }

    struct X3fPropPair final {
        std::string_view key;
        std::string_view value;
    };

    static void write_fixed_ascii_at(std::vector<std::byte>* out, size_t off,
                                     size_t field_size, std::string_view text)
    {
        ASSERT_TRUE(out != nullptr);
        ASSERT_LE(off + field_size, out->size());
        ASSERT_LT(text.size(), field_size);
        for (size_t i = 0; i < text.size(); ++i) {
            (*out)[off + i] = std::byte { static_cast<uint8_t>(text[i]) };
        }
    }

    static uint32_t append_x3f_prop_text(std::vector<std::byte>* chars,
                                         std::string_view text)
    {
        const uint32_t pos = static_cast<uint32_t>(chars->size() / 2U);
        for (char c : text) {
            chars->push_back(std::byte { static_cast<uint8_t>(c) });
            chars->push_back(std::byte { 0 });
        }
        chars->push_back(std::byte { 0 });
        chars->push_back(std::byte { 0 });
        return pos;
    }

    static std::vector<std::byte>
    make_x3f_prop_section(std::span<const X3fPropPair> pairs)
    {
        std::array<uint32_t, 16> name_pos {};
        std::array<uint32_t, 16> value_pos {};
        EXPECT_LE(pairs.size(), name_pos.size());

        std::vector<std::byte> chars;
        const size_t count = (pairs.size() < name_pos.size()) ? pairs.size()
                                                              : name_pos.size();
        for (size_t i = 0; i < count; ++i) {
            name_pos[i]  = append_x3f_prop_text(&chars, pairs[i].key);
            value_pos[i] = append_x3f_prop_text(&chars, pairs[i].value);
        }

        std::vector<std::byte> prop;
        append_bytes(&prop, "SECp");
        append_u32le(&prop, 1U);
        append_u32le(&prop, static_cast<uint32_t>(count));
        append_u32le(&prop, 0U);
        append_u32le(&prop, 0U);
        append_u32le(&prop, static_cast<uint32_t>(chars.size() / 2U));
        for (size_t i = 0; i < count; ++i) {
            append_u32le(&prop, name_pos[i]);
            append_u32le(&prop, value_pos[i]);
        }
        prop.insert(prop.end(), chars.begin(), chars.end());
        return prop;
    }

    static MetaKeyView png_text_key(std::string_view keyword,
                                    std::string_view field)
    {
        MetaKeyView key;
        key.kind                  = MetaKeyKind::PngText;
        key.data.png_text.keyword = keyword;
        key.data.png_text.field   = field;
        return key;
    }

    static MetaKeyView comment_key() noexcept
    {
        MetaKeyView key;
        key.kind = MetaKeyKind::Comment;
        return key;
    }

    static void append_png_chunk(std::vector<std::byte>* out, uint32_t type,
                                 std::span<const std::byte> data)
    {
        append_u32be(out, static_cast<uint32_t>(data.size()));
        append_u32be(out, type);
        out->insert(out->end(), data.begin(), data.end());
        append_u32be(out, 0U);
    }

    TEST(ByteArena, AppendCopiesSelfAliasedSpanAcrossReallocation)
    {
        ByteArena arena;
        arena.reserve(4);

        const std::array<std::byte, 4> seed = {
            std::byte { 'A' },
            std::byte { 'B' },
            std::byte { 'C' },
            std::byte { 'D' },
        };
        const ByteSpan seed_span = arena.append(
            std::span<const std::byte>(seed.data(), seed.size()));
        const std::span<const std::byte> alias = arena.span(seed_span);
        ASSERT_EQ(alias.size(), 4U);

        const ByteSpan appended                = arena.append(alias);
        const std::span<const std::byte> bytes = arena.bytes();
        ASSERT_EQ(appended.offset, 4U);
        ASSERT_EQ(appended.size, 4U);
        ASSERT_EQ(bytes.size(), 8U);
        EXPECT_EQ(bytes[0], std::byte { 'A' });
        EXPECT_EQ(bytes[1], std::byte { 'B' });
        EXPECT_EQ(bytes[2], std::byte { 'C' });
        EXPECT_EQ(bytes[3], std::byte { 'D' });
        EXPECT_EQ(bytes[4], std::byte { 'A' });
        EXPECT_EQ(bytes[5], std::byte { 'B' });
        EXPECT_EQ(bytes[6], std::byte { 'C' });
        EXPECT_EQ(bytes[7], std::byte { 'D' });
    }

    TEST(ByteArena, AppendRejectsUnrepresentableSpan)
    {
        ByteArena arena;
        const std::array<std::byte, 1> seed = { std::byte { 0x11 } };
        const std::span<const std::byte> huge(seed.data(),
                                              static_cast<size_t>(UINT32_MAX)
                                                  + 1U);

        const ByteSpan span = arena.append(huge);
        EXPECT_EQ(span.offset, 0U);
        EXPECT_EQ(span.size, 0U);
        EXPECT_TRUE(arena.bytes().empty());
    }

    TEST(MetaValue, MakeBytesRejectsUnrepresentableSpan)
    {
        ByteArena arena;
        const std::array<std::byte, 1> seed = { std::byte { 0x22 } };
        const std::span<const std::byte> huge(seed.data(),
                                              static_cast<size_t>(UINT32_MAX)
                                                  + 1U);

        const MetaValue value = make_bytes(arena, huge);
        EXPECT_EQ(value.kind, MetaValueKind::Empty);
        EXPECT_TRUE(arena.bytes().empty());
    }

    TEST(MetaValue, MakeTextRejectsUnrepresentableView)
    {
        ByteArena arena;
        const char seed[1] = { 'A' };
        const std::string_view huge(seed, static_cast<size_t>(UINT32_MAX) + 1U);

        const MetaValue value = make_text(arena, huge, TextEncoding::Ascii);
        EXPECT_EQ(value.kind, MetaValueKind::Empty);
        EXPECT_TRUE(arena.bytes().empty());
    }

    TEST(MetaValue, MakeU16ArrayRejectsUnrepresentableByteSize)
    {
        ByteArena arena;
        const std::array<uint16_t, 1> seed = { 7U };
        const std::span<const uint16_t> huge(
            seed.data(), static_cast<size_t>(UINT32_MAX / 2U) + 1U);

        const MetaValue value = make_u16_array(arena, huge);
        EXPECT_EQ(value.kind, MetaValueKind::Empty);
        EXPECT_TRUE(arena.bytes().empty());
    }


    static std::vector<std::byte> make_test_tiff_le()
    {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        // IFD0 (offset 8).
        append_u16le(&tiff, 2);

        // Make (0x010F) ASCII "Canon\0" at offset 38.
        append_u16le(&tiff, 0x010F);
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 6);
        append_u32le(&tiff, 38);

        // ExifIFDPointer (0x8769) LONG offset 44.
        append_u16le(&tiff, 0x8769);
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, 44);

        // next IFD offset.
        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 38U);
        append_bytes(&tiff, "Canon");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 44U);

        // ExifIFD (offset 44).
        append_u16le(&tiff, 1);

        // DateTimeOriginal (0x9003) ASCII at offset 62.
        append_u16le(&tiff, 0x9003);
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 20);
        append_u32le(&tiff, 62);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 62U);
        append_bytes(&tiff, "2024:01:01 00:00:00");
        tiff.push_back(std::byte { 0 });
        return tiff;
    }


    static std::vector<std::byte> make_test_panasonic_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Panasonic");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });

        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0003);  // WhiteBalance
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 1);
        append_u16le(&mn, 4);  // cloudy
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);  // next IFD
        return mn;
    }


    static std::vector<std::byte> make_test_panasonic_tiff_le()
    {
        const std::vector<std::byte> mn = make_test_panasonic_makernote();

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        // IFD0: Make + ExifIFDPointer.
        append_u16le(&tiff, 2);

        append_u16le(&tiff, 0x010F);  // Make
        append_u16le(&tiff, 2);       // ASCII
        append_u32le(&tiff, 10);      // "Panasonic\0"
        append_u32le(&tiff, 38);

        append_u16le(&tiff, 0x8769);  // ExifIFDPointer
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, 48);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 38U);
        append_bytes(&tiff, "Panasonic");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 48U);

        // ExifIFD: DateTimeOriginal + MakerNote.
        append_u16le(&tiff, 2);

        append_u16le(&tiff, 0x9003);  // DateTimeOriginal
        append_u16le(&tiff, 2);       // ASCII
        append_u32le(&tiff, 20);
        append_u32le(&tiff, 78);

        append_u16le(&tiff, 0x927C);  // MakerNote
        append_u16le(&tiff, 7);       // UNDEFINED
        append_u32le(&tiff, static_cast<uint32_t>(mn.size()));
        append_u32le(&tiff, 98);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 78U);
        append_bytes(&tiff, "2024:01:01 00:00:00");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 98U);
        tiff.insert(tiff.end(), mn.begin(), mn.end());
        return tiff;
    }


    static std::vector<std::byte> make_test_pentax_dng_private_data()
    {
        std::vector<std::byte> data;
        append_bytes(&data, "PENTAX ");
        data.push_back(std::byte { 0 });
        append_bytes(&data, "II");

        append_u16le(&data, 1);       // entry count
        append_u16le(&data, 0x000C);  // FlashMode
        append_u16le(&data, 3);       // SHORT
        append_u32le(&data, 1);
        append_u16le(&data, 2);  // off, did not fire
        append_u16le(&data, 0);
        append_u32le(&data, 0);  // next IFD
        return data;
    }


    static std::vector<std::byte> make_test_pentax_dng_tiff_le()
    {
        const std::vector<std::byte> dng_private
            = make_test_pentax_dng_private_data();

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        append_u16le(&tiff, 3);

        append_u16le(&tiff, 0x010F);  // Make
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 7);  // "PENTAX\0"
        append_u32le(&tiff, 50);

        append_u16le(&tiff, 0x0110);  // Model
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 11);  // "PENTAX K-1\0"
        append_u32le(&tiff, 57);

        append_u16le(&tiff, 0xC634);  // DNGPrivateData
        append_u16le(&tiff, 1);       // BYTE
        append_u32le(&tiff, static_cast<uint32_t>(dng_private.size()));
        append_u32le(&tiff, 68);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 50U);
        append_bytes(&tiff, "PENTAX");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 57U);
        append_bytes(&tiff, "PENTAX K-1");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 68U);
        tiff.insert(tiff.end(), dng_private.begin(), dng_private.end());
        return tiff;
    }


    static std::vector<std::byte> make_test_nikon_nefinfo_tiff_le()
    {
        std::vector<std::byte> nefinfo;
        append_bytes(&nefinfo, "Nikon");
        nefinfo.push_back(std::byte { 0 });
        nefinfo.push_back(std::byte { 1 });
        nefinfo.push_back(std::byte { 1 });
        nefinfo.push_back(std::byte { 0 });
        nefinfo.push_back(std::byte { 0 });
        append_bytes(&nefinfo, "II");
        append_u16le(&nefinfo, 42);
        append_u32le(&nefinfo, 8);

        append_u16le(&nefinfo, 2);       // entry count
        append_u16le(&nefinfo, 0x0005);  // DistortionInfo
        append_u16le(&nefinfo, 7);       // UNDEFINED
        append_u32le(&nefinfo, 44);
        append_u32le(&nefinfo, 38);
        append_u16le(&nefinfo, 0x000B);  // Unknown NEFInfo block
        append_u16le(&nefinfo, 7);       // UNDEFINED
        append_u32le(&nefinfo, 14);
        append_u32le(&nefinfo, 82);
        append_u32le(&nefinfo, 0);
        EXPECT_EQ(nefinfo.size(), 48U);

        std::vector<std::byte> distortion(44U, std::byte { 0 });
        std::memcpy(distortion.data(), "0100", 4U);
        distortion[4] = std::byte { 1 };
        write_i32le_at(&distortion, 0x14U, -1429);
        write_u32le_at(&distortion, 0x18U, 100000U);
        write_i32le_at(&distortion, 0x1cU, 1221);
        write_u32le_at(&distortion, 0x20U, 100000U);
        write_i32le_at(&distortion, 0x24U, -615);
        write_u32le_at(&distortion, 0x28U, 100000U);
        nefinfo.insert(nefinfo.end(), distortion.begin(), distortion.end());

        const std::byte raw_nefinfo_unknown[] = {
            std::byte { '0' },  std::byte { '1' },  std::byte { '0' },
            std::byte { '0' },  std::byte { 0x0c }, std::byte { 0x00 },
            std::byte { 0x08 }, std::byte { 0x00 }, std::byte { 0x40 },
            std::byte { 0x20 }, std::byte { 0x80 }, std::byte { 0x15 },
            std::byte { 0x3d }, std::byte { 0x0e },
        };
        nefinfo.insert(nefinfo.end(), std::begin(raw_nefinfo_unknown),
                       std::end(raw_nefinfo_unknown));

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        append_u16le(&tiff, 3);

        append_u16le(&tiff, 0x010F);  // Make
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 6);
        append_u32le(&tiff, 50);

        append_u16le(&tiff, 0x0110);  // Model
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 10);
        append_u32le(&tiff, 56);

        append_u16le(&tiff, 0x014A);  // SubIFDs
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, 66);

        append_u32le(&tiff, 0);
        EXPECT_EQ(tiff.size(), 50U);

        append_bytes(&tiff, "Nikon");
        tiff.push_back(std::byte { 0 });
        EXPECT_EQ(tiff.size(), 56U);

        append_bytes(&tiff, "NIKON Z 5");
        tiff.push_back(std::byte { 0 });
        EXPECT_EQ(tiff.size(), 66U);

        append_u16le(&tiff, 1);
        append_u16le(&tiff, 0xC7D5);
        append_u16le(&tiff, 7);
        append_u32le(&tiff, static_cast<uint32_t>(nefinfo.size()));
        append_u32le(&tiff, 84);
        append_u32le(&tiff, 0);
        EXPECT_EQ(tiff.size(), 84U);

        tiff.insert(tiff.end(), nefinfo.begin(), nefinfo.end());
        return tiff;
    }


    static std::vector<std::byte> make_test_sigma_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "SIGMA");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });

        append_u16be(&mn, 2);  // MakerNote version 2
        append_u16be(&mn, 2);  // entry count

        append_u16be(&mn, 0x0002);  // SerialNumber
        append_u16be(&mn, 2);       // ASCII
        append_u32be(&mn, 9);
        append_u32be(&mn, 62U + 40U);

        append_u16be(&mn, 0x0003);  // DriveMode
        append_u16be(&mn, 2);       // ASCII
        append_u32be(&mn, 6);
        append_u32be(&mn, 62U + 49U);

        append_u32be(&mn, 0);  // next IFD

        EXPECT_EQ(mn.size(), 40U);
        append_bytes(&mn, "90301541");
        mn.push_back(std::byte { 0 });

        EXPECT_EQ(mn.size(), 49U);
        append_bytes(&mn, "2 Sec");
        mn.push_back(std::byte { 0 });
        return mn;
    }


    static std::vector<std::byte> make_test_sigma_tiff_le()
    {
        const std::vector<std::byte> mn = make_test_sigma_makernote();

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        append_u16le(&tiff, 2);

        append_u16le(&tiff, 0x010F);  // Make
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 6);
        append_u32le(&tiff, 38);

        append_u16le(&tiff, 0x8769);  // ExifIFD
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, 44);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 38U);
        append_bytes(&tiff, "SIGMA");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 44U);
        append_u16le(&tiff, 1);

        append_u16le(&tiff, 0x927C);  // MakerNote
        append_u16le(&tiff, 7);       // UNDEFINED
        append_u32le(&tiff, static_cast<uint32_t>(mn.size()));
        append_u32le(&tiff, 62);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 62U);
        tiff.insert(tiff.end(), mn.begin(), mn.end());
        return tiff;
    }


    static std::vector<std::byte> make_test_sigma_wb_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "SIGMA");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });

        append_u16be(&mn, 2);       // MakerNote version 2
        append_u16be(&mn, 1);       // entry count
        append_u16be(&mn, 0x0120);  // WBSettings
        append_u16be(&mn, 11);      // FLOAT
        append_u32be(&mn, 30);
        append_u32be(&mn, 62U + 28U);
        append_u32be(&mn, 0);  // next IFD

        EXPECT_EQ(mn.size(), 28U);
        for (uint32_t i = 0; i < 30U; ++i) {
            append_u32be(&mn, f32_bits(static_cast<float>(i + 1U)));
        }
        return mn;
    }


    static std::vector<std::byte> make_test_sigma_wb_tiff_le()
    {
        const std::vector<std::byte> mn = make_test_sigma_wb_makernote();

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, 8);

        append_u16le(&tiff, 2);

        append_u16le(&tiff, 0x010F);  // Make
        append_u16le(&tiff, 2);
        append_u32le(&tiff, 6);
        append_u32le(&tiff, 38);

        append_u16le(&tiff, 0x8769);  // ExifIFD
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, 44);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 38U);
        append_bytes(&tiff, "SIGMA");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 44U);
        append_u16le(&tiff, 1);

        append_u16le(&tiff, 0x927C);  // MakerNote
        append_u16le(&tiff, 7);       // UNDEFINED
        append_u32le(&tiff, static_cast<uint32_t>(mn.size()));
        append_u32le(&tiff, 62);

        append_u32le(&tiff, 0);

        EXPECT_EQ(tiff.size(), 62U);
        tiff.insert(tiff.end(), mn.begin(), mn.end());
        return tiff;
    }


    static std::vector<std::byte> make_test_tiff_be()
    {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "MM");
        append_u16be(&tiff, 42);
        append_u32be(&tiff, 8);

        // IFD0 (offset 8).
        append_u16be(&tiff, 2);

        // Make (0x010F) ASCII "Canon\0" at offset 38.
        append_u16be(&tiff, 0x010F);
        append_u16be(&tiff, 2);
        append_u32be(&tiff, 6);
        append_u32be(&tiff, 38);

        // ExifIFDPointer (0x8769) LONG offset 44.
        append_u16be(&tiff, 0x8769);
        append_u16be(&tiff, 4);
        append_u32be(&tiff, 1);
        append_u32be(&tiff, 44);

        // next IFD offset.
        append_u32be(&tiff, 0);

        EXPECT_EQ(tiff.size(), 38U);
        append_bytes(&tiff, "Canon");
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), 44U);

        // ExifIFD (offset 44).
        append_u16be(&tiff, 1);

        // DateTimeOriginal (0x9003) ASCII at offset 62.
        append_u16be(&tiff, 0x9003);
        append_u16be(&tiff, 2);
        append_u32be(&tiff, 20);
        append_u32be(&tiff, 62);

        append_u32be(&tiff, 0);

        EXPECT_EQ(tiff.size(), 62U);
        append_bytes(&tiff, "2024:01:01 00:00:00");
        tiff.push_back(std::byte { 0 });
        return tiff;
    }

}  // namespace

TEST(ExifTiffDecode, DecodesIfd0AndExifIfd_LittleEndian)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.include_pointer_tags = true;
    const ExifDecodeResult res   = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(res.ifds_written, 2U);
    EXPECT_EQ(res.entries_decoded, 3U);

    store.finalize();

    const std::span<const EntryId> make_ids = store.find_all(
        exif_key("ifd0", 0x010F));
    ASSERT_EQ(make_ids.size(), 1U);
    const Entry& make = store.entry(make_ids[0]);
    EXPECT_EQ(make.origin.wire_type.family, WireFamily::Tiff);
    EXPECT_EQ(make.origin.wire_type.code, 2U);
    EXPECT_EQ(make.origin.wire_count, 6U);
    EXPECT_EQ(make.value.kind, MetaValueKind::Text);
    EXPECT_EQ(make.value.text_encoding, TextEncoding::Ascii);
    EXPECT_EQ(arena_string(store.arena(), make.value), "Canon");

    const std::span<const EntryId> ptr_ids = store.find_all(
        exif_key("ifd0", 0x8769));
    ASSERT_EQ(ptr_ids.size(), 1U);
    const Entry& ptr = store.entry(ptr_ids[0]);
    EXPECT_EQ(ptr.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(ptr.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(ptr.value.data.u64, 44U);

    const std::span<const EntryId> dt_ids = store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(dt_ids.size(), 1U);
    const Entry& dt = store.entry(dt_ids[0]);
    EXPECT_EQ(dt.origin.wire_count, 20U);
    EXPECT_EQ(dt.value.kind, MetaValueKind::Text);
    EXPECT_EQ(arena_string(store.arena(), dt.value), "2024:01:01 00:00:00");
}


TEST(ExifTiffDecodeTest, CachedAsciiValueSurvivesArenaGrowth)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();
    MetaStore store;
    const ExifDecodeResult decoded = decode_exif_tiff(tiff, store, {}, {});
    ASSERT_EQ(decoded.status, ExifDecodeStatus::Ok);

    exif_internal::ExifContext context(store);
    std::string_view before;
    ASSERT_TRUE(context.find_first_ascii("ifd0", 0x010FU, &before));
    ASSERT_EQ(before, "Canon");

    std::array<char, 4096> growth {};
    growth.fill('x');
    const ByteSpan appended = store.arena().append_string(
        std::string_view(growth.data(), growth.size()));
    ASSERT_EQ(appended.size, growth.size());

    std::string_view after;
    ASSERT_TRUE(context.find_first_ascii("ifd0", 0x010FU, &after));
    EXPECT_EQ(after, "Canon");
}


TEST(ExifTiffDecode, RandomAccessCallbackMatchesSpanThroughSourceSubrange)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();
    std::vector<std::byte> backing(11U, std::byte { 0xA5 });
    backing.insert(backing.end(), tiff.begin(), tiff.end());

    MetaStore span_store;
    std::array<ExifIfdRef, 8> span_ifds {};
    ExifDecodeOptions options;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store,
                                                          span_ifds, options);

    TiffCallbackState callback { backing };
    const RandomAccessSource source
        = make_callback_random_access_source(backing.size(), &callback,
                                             tiff_read_at);
    const RandomAccessSourceRange range
        = make_random_access_source_range(source, 11U,
                                          static_cast<uint64_t>(tiff.size()));
    std::array<std::byte, 24> read_window {};
    std::array<std::byte, 64> value_scratch {};
    ExifRandomAccessScratch scratch;
    scratch.read_window                       = read_window;
    scratch.value                             = value_scratch;
    scratch.window_options.minimum_read_bytes = read_window.size();

    MetaStore callback_store;
    std::array<ExifIfdRef, 8> callback_ifds {};
    const ExifRandomAccessDecodeResult callback_result
        = decode_exif_tiff_random_access(range, callback_store, callback_ifds,
                                         scratch, options);

    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.ifds_written, span_result.ifds_written);
    EXPECT_EQ(callback_result.decode.ifds_needed, span_result.ifds_needed);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);
    ASSERT_EQ(callback_result.decode.ifds_written, 2U);
    for (uint32_t i = 0U; i < callback_result.decode.ifds_written; ++i) {
        EXPECT_EQ(callback_ifds[i].kind, span_ifds[i].kind);
        EXPECT_EQ(callback_ifds[i].index, span_ifds[i].index);
        EXPECT_EQ(callback_ifds[i].offset, span_ifds[i].offset);
    }
    EXPECT_GT(callback.calls, 0U);
    EXPECT_LE(callback.max_request, read_window.size());
    EXPECT_LT(callback_result.input.bytes_requested, tiff.size() * 2U);

    callback_store.finalize();
    const std::span<const EntryId> make_ids = callback_store.find_all(
        exif_key("ifd0", 0x010F));
    ASSERT_EQ(make_ids.size(), 1U);
    EXPECT_EQ(arena_string(callback_store.arena(),
                           callback_store.entry(make_ids[0]).value),
              "Canon");
    const std::span<const EntryId> date_ids = callback_store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(date_ids.size(), 1U);
    EXPECT_EQ(arena_string(callback_store.arena(),
                           callback_store.entry(date_ids[0]).value),
              "2024:01:01 00:00:00");
}

TEST(ExifTiffDecode, CallbackRequiresSeparateValueScratchEvenWithLargeWindow)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();
    TiffCallbackState callback { tiff };
    const RandomAccessSource source = make_callback_random_access_source(
        tiff.size(), &callback, tiff_read_at);
    std::array<std::byte, 128> window {};
    std::array<std::byte, 8> value {};
    ExifRandomAccessScratch scratch;
    scratch.read_window = window;
    scratch.value = value;
    MetaStore store;
    const ExifRandomAccessDecodeResult result = decode_exif_tiff_random_access(
        make_random_access_source_range(source), store, {}, scratch,
        ExifDecodeOptions {});
    EXPECT_TRUE(result.input.ok());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::OutputTruncated);
    EXPECT_EQ(result.value_scratch_needed, 20U);
    EXPECT_FALSE(result.complete());
}

TEST(ExifTiffDecode, CallbackRejectsOverlappingScratchBuffers)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();
    TiffCallbackState callback { tiff };
    const RandomAccessSource source = make_callback_random_access_source(
        tiff.size(), &callback, tiff_read_at);
    std::array<std::byte, 128> storage {};
    ExifRandomAccessScratch scratch;
    scratch.read_window = std::span<std::byte>(storage).first(64U);
    scratch.value = std::span<std::byte>(storage).subspan(32U);
    MetaStore store;
    const ExifRandomAccessDecodeResult result = decode_exif_tiff_random_access(
        make_random_access_source_range(source), store, {}, scratch,
        ExifDecodeOptions {});
    EXPECT_EQ(result.input.code, RandomAccessReadCode::InvalidArgument);
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Malformed);
    EXPECT_EQ(callback.calls, 0U);
}


TEST(ExifTiffDecode, MinoltaMakerNoteValuesUseParentTiffOffsetBase)
{
    const std::vector<std::byte> tiff = make_minolta_parent_tiff(160U);
    ExifDecodeOptions options;
    options.decode_makernote = true;

    MetaStore span_store;
    std::array<ExifIfdRef, 8> span_ifds {};
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, span_ifds, options);
    EXPECT_EQ(span_result.status, ExifDecodeStatus::Ok);
    span_store.finalize();
    expect_minolta_parent_tiff_values(span_store);

    TiffCallbackState callback { tiff };
    const RandomAccessSource source
        = make_callback_random_access_source(tiff.size(), &callback,
                                             tiff_read_at);
    std::array<std::byte, 64> read_window {};
    std::array<std::byte, 128> value_scratch {};
    ExifRandomAccessScratch scratch;
    scratch.read_window                       = read_window;
    scratch.value                             = value_scratch;
    scratch.window_options.minimum_read_bytes = read_window.size();

    MetaStore callback_store;
    std::array<ExifIfdRef, 8> callback_ifds {};
    const ExifRandomAccessDecodeResult callback_result
        = decode_exif_tiff_random_access(make_random_access_source_range(source),
                                         callback_store, callback_ifds, scratch,
                                         options);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_GT(callback.calls, 0U);
    EXPECT_LT(callback.max_request, tiff.size());
    callback_store.finalize();
    expect_minolta_parent_tiff_values(callback_store);
}

namespace {
    static void read_for_maker_note_transfer(std::span<const std::byte> tiff,
                                             bool positional, MetaStore* out)
    {
        MetaStore& store = *out;
        ExifDecodeOptions options;
        options.decode_makernote = true;
        std::array<ExifIfdRef, 8> ifds {};
        if (positional) {
            TiffCallbackState callback { tiff };
            const auto source
                = make_callback_random_access_source(tiff.size(), &callback,
                                                     tiff_read_at);
            std::array<std::byte, 64> window {};
            std::array<std::byte, 128> value {};
            ExifRandomAccessScratch scratch;
            scratch.read_window = window;
            scratch.value       = value;
            const auto read     = decode_exif_tiff_random_access(
                make_random_access_source_range(source), store, ifds, scratch,
                options);
            ASSERT_TRUE(read.complete());
            ASSERT_EQ(read.decode.status, ExifDecodeStatus::Ok);
        } else {
            ASSERT_EQ(decode_exif_tiff(tiff, store, ifds, options).status,
                      ExifDecodeStatus::Ok);
        }
        store.finalize();
    }
}  // namespace

TEST(ExifTiffDecode, JpegKeepRetainsParentRelativeValuesWithoutOldPadding)
{
    auto tiff  = make_minolta_parent_tiff(160U);
    tiff[150U] = std::byte { 0xD1U };
    ExifDecodeOptions options;
    options.decode_makernote = true;
    for (const bool split_record : { false, true }) {
        // The older Nikon layout uses the parent TIFF for the entire
        // directory. Place the end of its declared note inside the last row.
        if (split_record) {
            std::memcpy(tiff.data() + 38U, "NIKON\0\0", 8U);
            write_u32le_at(&tiff, 52U, 60U);
        }
        SCOPED_TRACE(split_record);
        const auto check = [&](const MetaStore& decoded) {
            if (split_record)
                ASSERT_EQ(
                    decoded.find_all(exif_key("mk_nikon0", 0x0114U)).size(),
                    1U);
            else
                expect_minolta_parent_tiff_values(decoded);
        };
        for (const bool positional : { false, true }) {
            SCOPED_TRACE(positional);
            MetaStore store;
            std::array<ExifIfdRef, 8> ifds {};
            ASSERT_NO_FATAL_FAILURE(
                read_for_maker_note_transfer(tiff, positional, &store));
            ASSERT_NO_FATAL_FAILURE(check(store));
            PrepareTransferRequest request;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok);
            EXPECT_EQ(result.message.find("earlier TIFF values"),
                      std::string::npos);
            ASSERT_EQ(bundle.blocks.size(), 1U);
            const auto& payload = bundle.blocks[0].payload;
            ASSERT_GE(payload.size(), 6U + 166U);
            const auto packed = std::span(payload).subspan(6U);
            EXPECT_EQ(packed[150U], std::byte {});
            EXPECT_LT(packed.size(), 224U);
            EXPECT_EQ(std::memcmp(packed.data() + 64U, tiff.data() + 64U, 66U),
                      0);
            EXPECT_EQ(std::memcmp(packed.data() + 160U, tiff.data() + 160U, 6U),
                      0);
            MetaStore readback;
            ASSERT_EQ(decode_exif_tiff(packed, readback, ifds, options).status,
                      ExifDecodeStatus::Ok);
            readback.finalize();
            ASSERT_NO_FATAL_FAILURE(check(readback));
        }
    }
}

TEST(ExifTiffDecode, JpegKeepReportsEarlierMakerNoteValuesWithoutCopyingThem)
{
    auto tiff = make_minolta_parent_tiff(80U);
    tiff.insert(tiff.begin() + 64U, 64U, std::byte {});
    write_u32le_at(&tiff, 56U, 128U);
    std::memcpy(tiff.data() + 80U, "BEFORE", 6U);
    for (const bool positional : { false, true }) {
        SCOPED_TRACE(positional);
        MetaStore store;
        ASSERT_NO_FATAL_FAILURE(
            read_for_maker_note_transfer(tiff, positional, &store));
        const auto values = store.find_all(exif_key("mk_minolta0", 0x0114U));
        ASSERT_EQ(values.size(), 1U);
        ASSERT_EQ(store.entry(values.front()).origin.maker_note_offset, 80U);
        PrepareTransferRequest request;
        request.include_xmp_app1 = false;
        PreparedTransferBundle bundle;
        const auto prepared = prepare_metadata_for_target(store, request,
                                                          &bundle);
        ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
        EXPECT_GT(prepared.warnings, 0U);
        EXPECT_NE(prepared.message.find("earlier TIFF values"),
                  std::string::npos)
            << prepared.message;
        bool warned = false;
        for (const auto& decision : bundle.policy_decisions) {
            if (decision.subject == TransferPolicySubject::MakerNote) {
                warned = decision.message.find("earlier TIFF values")
                         != std::string::npos;
            }
        }
        EXPECT_TRUE(warned);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        const auto& payload = bundle.blocks.front().payload;
        ASSERT_GE(payload.size(), 6U + 128U + 66U);
        EXPECT_EQ(std::memcmp(payload.data() + 6U + 128U, tiff.data() + 128U,
                              66U),
                  0);
        const std::string_view bytes(reinterpret_cast<const char*>(
                                         payload.data()),
                                     payload.size());
        EXPECT_EQ(bytes.find("BEFORE"), std::string_view::npos);
    }
}

TEST(ExifTiffDecode, DeletedMakerNoteCannotRestorePrivateSettings)
{
    const auto tiff = make_minolta_parent_tiff(160U);
    MetaStore decoded;
    ASSERT_NO_FATAL_FAILURE(
        read_for_maker_note_transfer(tiff, false, &decoded));
    const auto ids = decoded.find_all(exif_key("exififd", 0x927CU));
    ASSERT_EQ(ids.size(), 1U);
    MetaEdit edit;
    edit.tombstone(ids.front());
    const MetaStore edited = commit(decoded,
                                    std::span<const MetaEdit>(&edit, 1U));
    ASSERT_FALSE(edited.find_all(exif_key("mk_minolta0", 0x0114U)).empty());
    PrepareTransferRequest request;
    request.include_xmp_app1 = false;
    PreparedTransferBundle bundle;
    ASSERT_EQ(prepare_metadata_for_target(edited, request, &bundle).status,
              TransferStatus::Ok);
    ASSERT_EQ(bundle.blocks.size(), 1U);
    const auto& payload = bundle.blocks.front().payload;
    ASSERT_GE(payload.size(), 14U);
    EXPECT_LT(payload.size(), 6U + 64U);
    MetaStore result;
    ASSERT_NO_FATAL_FAILURE(
        read_for_maker_note_transfer(std::span(payload).subspan(6U), false,
                                     &result));
    EXPECT_TRUE(result.find_all(exif_key("exififd", 0x927CU)).empty());
    EXPECT_TRUE(result.find_all(exif_key("mk_minolta0", 0x0114U)).empty());
}

TEST(ExifTiffDecode, JpegKeepPreservesValueAcrossEmbeddedTiffBoundary)
{
    auto tiff = make_minolta_parent_tiff(160U);
    std::memcpy(tiff.data() + 38U, "NIKON\0\0", 8U);
    write_u32le_at(&tiff, 52U, 40U);
    tiff.resize(64U);
    append_bytes(&tiff, std::string_view("Nikon\0\2\0\0\0", 10U));
    append_bytes(&tiff, "MM");
    append_u16be(&tiff, 42U);
    append_u32be(&tiff, 8U);
    append_u16be(&tiff, 1U);
    append_u16be(&tiff, 0x0E22U);
    append_u16be(&tiff, 3U);
    append_u32be(&tiff, 4U);
    append_u32be(&tiff, 26U);
    append_u32be(&tiff, 0U);
    for (uint16_t v : std::array<uint16_t, 4> { 1U, 2U, 512U, 0x9876U })
        append_u16be(&tiff, v);
    ASSERT_EQ(tiff.size(), 108U);
    tiff.resize(160U, std::byte { 0xDE });
    for (const bool positional : { false, true }) {
        SCOPED_TRACE(positional);
        MetaStore store;
        ASSERT_NO_FATAL_FAILURE(
            read_for_maker_note_transfer(tiff, positional, &store));
        const auto values = store.find_all(exif_key("mk_nikon0", 0x0E22U));
        ASSERT_EQ(values.size(), 1U);
        const auto& value = store.entry(values.front());
        EXPECT_EQ(value.origin.maker_note_offset, 100U);
        EXPECT_TRUE(any(value.flags, EntryFlags::ValueBigEndian));
        PrepareTransferRequest request;
        request.include_xmp_app1 = false;
        PreparedTransferBundle bundle;
        ASSERT_EQ(prepare_metadata_for_target(store, request, &bundle).status,
                  TransferStatus::Ok);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        const auto& payload = bundle.blocks[0].payload;
        ASSERT_GE(payload.size(), 6U + 108U);
        EXPECT_LT(payload.size(), 6U + tiff.size());
        EXPECT_EQ(std::memcmp(payload.data() + 6U + 64U, tiff.data() + 64U, 44U),
                  0);
        MetaStore result;
        ASSERT_NO_FATAL_FAILURE(
            read_for_maker_note_transfer(std::span(payload).subspan(6U),
                                         positional, &result));
        const auto fields = result.find_all(exif_key("mk_nikon0", 0x0E22U));
        ASSERT_EQ(fields.size(), 1U);
        EXPECT_EQ(result.entry(fields.front()).value.count, 4U);
    }
}

TEST(ExifTiffDecode, JpegKeepPreservesBigEndianNotesBeforeDirectories)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "MM");
    append_u16be(&tiff, 42U);
    append_u32be(&tiff, 20U);
    append_bytes(&tiff, "opaque");
    for (uint16_t word : std::array<uint16_t, 3> { 256U, 512U, 0xABCDU })
        append_u16be(&tiff, word);
    const auto field = [&](uint16_t tag, uint16_t type, uint32_t count,
                           uint32_t value) {
        append_u16be(&tiff, tag);
        append_u16be(&tiff, type);
        append_u32be(&tiff, count);
        append_u32be(&tiff, value);
    };
    append_u16be(&tiff, 3U);
    field(0x0112U, 3U, 1U, 6U << 16U);
    field(0x8769U, 4U, 1U, 62U);
    field(0x927CU, 7U, 6U, 8U);
    append_u32be(&tiff, 0U);
    append_u16be(&tiff, 2U);
    field(0x927CU, 3U, 3U, 14U);
    field(0xA001U, 3U, 1U, 1U << 16U);
    append_u32be(&tiff, 0U);
    MetaStore input;
    ASSERT_EQ(decode_exif_tiff(tiff, input, {}, {}).status,
              ExifDecodeStatus::Ok);
    input.finalize();
    for (const bool privacy : { false, true }) {
        PrepareTransferRequest request;
        request.omit_personal                          = privacy;
        request.include_xmp_app1                       = false;
        request.target_image_spec.has_orientation      = true;
        request.target_image_spec.orientation          = 6U;
        request.target_image_spec.has_exif_color_space = true;
        request.target_image_spec.exif_color_space     = 1U;
        PreparedTransferBundle bundle;
        ASSERT_EQ(prepare_metadata_for_target(input, request, &bundle).status,
                  TransferStatus::Ok);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        const auto& payload = bundle.blocks[0].payload;
        ASSERT_GE(payload.size(), 6U + 20U);
        const auto packed = std::span(payload).subspan(6U);
        if (!privacy) {
            EXPECT_EQ(packed[0U], std::byte { 'M' });
            EXPECT_EQ(std::memcmp(packed.data() + 8U, tiff.data() + 8U, 12U),
                      0);
        }
        MetaStore decoded;
        ASSERT_EQ(decode_exif_tiff(packed, decoded, {}, {}).status,
                  ExifDecodeStatus::Ok);
        decoded.finalize();
        const auto orientation = decoded.find_all(exif_key("ifd0", 0x0112U));
        ASSERT_EQ(orientation.size(), 1U);
        EXPECT_EQ(decoded.entry(orientation.front()).value.data.u64, 6U);
        const auto color = decoded.find_all(exif_key("exififd", 0xA001U));
        ASSERT_EQ(color.size(), 1U);
        EXPECT_EQ(decoded.entry(color.front()).value.data.u64, 1U);
        for (const auto ifd : { "ifd0", "exififd" }) {
            const auto notes = decoded.find_all(exif_key(ifd, 0x927CU));
            ASSERT_EQ(notes.size(), privacy ? 0U : 1U);
            if (!privacy) {
                const auto& note = decoded.entry(notes.front());
                EXPECT_TRUE(any(note.flags, EntryFlags::ValueBigEndian));
                EXPECT_EQ(note.origin.maker_note_offset,
                          std::string_view(ifd) == "ifd0" ? 8U : 14U);
            }
        }
    }
    // The second source value now overlaps the first note. A layout
    // conflict must not silently move either note or publish a partial edit.
    tiff[75U] = std::byte { 12U };
    MetaStore conflict;
    ASSERT_EQ(decode_exif_tiff(tiff, conflict, {}, {}).status,
              ExifDecodeStatus::Ok);
    conflict.finalize();
    PrepareTransferRequest request;
    request.include_xmp_app1 = false;
    PreparedTransferBundle failed;
    const auto prepared = prepare_metadata_for_target(conflict, request,
                                                      &failed);
    EXPECT_EQ(prepared.status, TransferStatus::Unsupported);
    EXPECT_EQ(prepared.code, PrepareTransferCode::ExifPackFailed);
    EXPECT_TRUE(failed.blocks.empty());
}

TEST(ExifTiffDecode, CallbackReportsNestedMakerNoteScratchRequirement)
{
    const std::vector<std::byte> tiff = make_minolta_parent_tiff(160U);
    TiffCallbackState callback { tiff };
    const RandomAccessSource source = make_callback_random_access_source(
        tiff.size(), &callback, tiff_read_at);
    std::array<std::byte, 64> window {};
    std::array<std::byte, 66> value {};
    ExifRandomAccessScratch scratch;
    scratch.read_window = window;
    scratch.value = value;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore store;
    const ExifRandomAccessDecodeResult result = decode_exif_tiff_random_access(
        make_random_access_source_range(source), store, {}, scratch, options);
    EXPECT_TRUE(result.input.ok());
    EXPECT_FALSE(result.complete());
    EXPECT_GT(result.value_scratch_needed, value.size());
}


TEST(ExifTiffDecode, MinoltaMakerNoteParentOutOfRangeValueStaysUnreadable)
{
    const std::vector<std::byte> tiff
        = make_minolta_parent_tiff(UINT32_MAX - 7U);
    ExifDecodeOptions options;
    options.decode_makernote = true;

    MetaStore span_store;
    std::array<ExifIfdRef, 8> span_ifds {};
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, span_ifds, options);
    EXPECT_EQ(span_result.status, ExifDecodeStatus::Malformed);
    span_store.finalize();
    expect_minolta_settings_unreadable(span_store);

    TiffCallbackState callback { tiff };
    const RandomAccessSource source
        = make_callback_random_access_source(tiff.size(), &callback,
                                             tiff_read_at);
    std::array<std::byte, 64> read_window {};
    std::array<std::byte, 128> value_scratch {};
    ExifRandomAccessScratch scratch;
    scratch.read_window                       = read_window;
    scratch.value                             = value_scratch;
    scratch.window_options.minimum_read_bytes = read_window.size();

    MetaStore callback_store;
    std::array<ExifIfdRef, 8> callback_ifds {};
    const ExifRandomAccessDecodeResult callback_result
        = decode_exif_tiff_random_access(make_random_access_source_range(source),
                                         callback_store, callback_ifds, scratch,
                                         options);
    EXPECT_TRUE(callback_result.input.ok());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    callback_store.finalize();
    expect_minolta_settings_unreadable(callback_store);
}


TEST(ExifTiffDecode, RandomAccessCallbackDecodesBigTiffAndRawHeaders)
{
    std::vector<std::byte> bigtiff;
    append_bytes(&bigtiff, "II");
    append_u16le(&bigtiff, 43U);
    append_u16le(&bigtiff, 8U);
    append_u16le(&bigtiff, 0U);
    append_u64le(&bigtiff, 16U);
    append_u64le(&bigtiff, 1U);
    append_u16le(&bigtiff, 0x0100U);
    append_u16le(&bigtiff, 4U);
    append_u64le(&bigtiff, 1U);
    append_u64le(&bigtiff, 123U);
    append_u64le(&bigtiff, 0U);

    auto decode_callback = [&](std::span<const std::byte> bytes) {
        TiffCallbackState callback { bytes };
        const RandomAccessSource source
            = make_callback_random_access_source(bytes.size(), &callback,
                                                 tiff_read_at);
        std::array<std::byte, 20> read_window {};
        std::array<std::byte, 64> value_scratch {};
        ExifRandomAccessScratch scratch;
        scratch.read_window                       = read_window;
        scratch.value                             = value_scratch;
        scratch.window_options.minimum_read_bytes = read_window.size();
        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        const ExifRandomAccessDecodeResult result
            = decode_exif_tiff_random_access(make_random_access_source_range(
                                                 source),
                                             store, ifds, scratch,
                                             ExifDecodeOptions {});
        EXPECT_TRUE(result.complete());
        EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);
        return result.decode.entries_decoded;
    };

    EXPECT_EQ(decode_callback(bigtiff), 1U);

    for (const uint16_t version :
         { uint16_t { 0x0055U }, uint16_t { 0x4F52U },
           uint16_t { 0x5352U } }) {
        std::vector<std::byte> raw;
        append_bytes(&raw, "II");
        append_u16le(&raw, version);
        append_u32le(&raw, 8U);
        append_u16le(&raw, 1U);
        append_u16le(&raw, 0x0100U);
        append_u16le(&raw, 4U);
        append_u32le(&raw, 1U);
        append_u32le(&raw, 321U);
        append_u32le(&raw, 0U);
        EXPECT_EQ(decode_callback(raw), 1U);
    }
}


TEST(ExifTiffDecode, RandomAccessCallbackReportsScratchAndSourceFailures)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();

    auto make_source = [](TiffCallbackState* callback) {
        return make_callback_random_access_source(callback->bytes.size(),
                                                  callback, tiff_read_at);
    };

    TiffCallbackState short_callback { tiff };
    short_callback.max_bytes = 4U;
    std::array<std::byte, 24> window {};
    std::array<std::byte, 64> value {};
    ExifRandomAccessScratch scratch;
    scratch.read_window = window;
    scratch.value       = value;
    MetaStore short_store;
    const ExifRandomAccessDecodeResult short_result
        = decode_exif_tiff_random_access(make_random_access_source_range(
                                             make_source(&short_callback)),
                                         short_store, {}, scratch,
                                         ExifDecodeOptions {});
    EXPECT_EQ(short_result.input.code, RandomAccessReadCode::ShortRead);
    EXPECT_EQ(short_result.decode.status, ExifDecodeStatus::OutputTruncated);
    EXPECT_FALSE(short_result.complete());

    TiffCallbackState budget_callback { tiff };
    RandomAccessReadLimits limits;
    limits.max_requests                       = 16U;
    limits.max_total_bytes                    = 8U;
    limits.max_single_read_bytes              = window.size();
    scratch.window_options.minimum_read_bytes = 8U;
    MetaStore budget_store;
    const ExifRandomAccessDecodeResult budget_result
        = decode_exif_tiff_random_access(make_random_access_source_range(
                                             make_source(&budget_callback)),
                                         budget_store, {}, scratch,
                                         ExifDecodeOptions {}, limits);
    EXPECT_EQ(budget_result.input.code,
              RandomAccessReadCode::ByteLimitExceeded);
    EXPECT_EQ(budget_result.decode.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_FALSE(budget_result.complete());

    std::vector<std::byte> malformed;
    append_bytes(&malformed, "II");
    append_u16le(&malformed, 42U);
    append_u32le(&malformed, 8U);
    append_u16le(&malformed, 1U);
    append_u16le(&malformed, 0x010FU);
    append_u16le(&malformed, 2U);
    append_u32le(&malformed, 16U);
    append_u32le(&malformed, UINT32_MAX - 7U);
    append_u32le(&malformed, 0U);
    TiffCallbackState malformed_callback { malformed };
    scratch.window_options.minimum_read_bytes = window.size();
    MetaStore malformed_store;
    const ExifRandomAccessDecodeResult malformed_result
        = decode_exif_tiff_random_access(make_random_access_source_range(
                                             make_source(&malformed_callback)),
                                         malformed_store, {}, scratch,
                                         ExifDecodeOptions {});
    EXPECT_TRUE(malformed_result.input.ok());
    EXPECT_TRUE(malformed_result.complete());
    EXPECT_EQ(malformed_result.decode.status, ExifDecodeStatus::Malformed);

    std::vector<std::byte> bigtiff;
    append_bytes(&bigtiff, "II");
    append_u16le(&bigtiff, 43U);
    append_u16le(&bigtiff, 8U);
    append_u16le(&bigtiff, 0U);
    append_u64le(&bigtiff, 16U);
    append_u64le(&bigtiff, 1U);
    append_u16le(&bigtiff, 0x0100U);
    append_u16le(&bigtiff, 4U);
    append_u64le(&bigtiff, 1U);
    append_u64le(&bigtiff, 123U);
    append_u64le(&bigtiff, 0U);
    TiffCallbackState scratch_callback { bigtiff };
    std::array<std::byte, 19> small_window {};
    scratch.read_window                       = small_window;
    scratch.window_options.minimum_read_bytes = small_window.size();
    MetaStore scratch_store;
    const ExifRandomAccessDecodeResult scratch_result
        = decode_exif_tiff_random_access(make_random_access_source_range(
                                             make_source(&scratch_callback)),
                                         scratch_store, {}, scratch,
                                         ExifDecodeOptions {});
    EXPECT_EQ(scratch_result.input.code, RandomAccessReadCode::ScratchTooSmall);
    EXPECT_EQ(scratch_result.decode.status, ExifDecodeStatus::LimitExceeded);
}


TEST(ExifTiffDecode, RandomAccessCallbackReportsValueScratchAndCompletesVendors)
{
    const std::vector<std::byte> pentax = make_test_pentax_dng_tiff_le();
    auto decode                         = [](std::span<const std::byte> bytes,
                     std::span<std::byte> value_scratch) {
        TiffCallbackState callback { bytes };
        const RandomAccessSource source
            = make_callback_random_access_source(bytes.size(), &callback,
                                                                         tiff_read_at);
        std::array<std::byte, 20> read_window {};
        ExifRandomAccessScratch scratch;
        scratch.read_window                       = read_window;
        scratch.value                             = value_scratch;
        scratch.window_options.minimum_read_bytes = read_window.size();
        ExifDecodeOptions options;
        options.decode_makernote = true;
        MetaStore store;
        const ExifRandomAccessDecodeResult result
            = decode_exif_tiff_random_access(make_random_access_source_range(
                                                 source),
                                                                     store, {}, scratch, options);
        return result;
    };

    std::array<std::byte, 8> too_small {};
    const ExifRandomAccessDecodeResult small_result = decode(pentax, too_small);
    EXPECT_TRUE(small_result.input.ok());
    EXPECT_GT(small_result.value_scratch_needed, too_small.size());
    EXPECT_FALSE(small_result.complete());

    std::array<std::byte, 128> enough {};
    const ExifRandomAccessDecodeResult complete_result = decode(pentax, enough);
    EXPECT_EQ(complete_result.decode.status, ExifDecodeStatus::Ok);
    EXPECT_TRUE(complete_result.complete());

    const std::vector<std::byte> sigma              = make_test_sigma_tiff_le();
    const ExifRandomAccessDecodeResult sigma_result = decode(sigma, enough);
    EXPECT_EQ(sigma_result.decode.status, ExifDecodeStatus::Ok);
    EXPECT_TRUE(sigma_result.complete());

    const std::vector<std::byte> panasonic = make_test_panasonic_tiff_le();
    const ExifRandomAccessDecodeResult panasonic_result = decode(panasonic,
                                                                 enough);
    EXPECT_EQ(panasonic_result.decode.status, ExifDecodeStatus::Ok);
    EXPECT_TRUE(panasonic_result.complete());
}


TEST(ExifTiffDecode, DecodesIfd0AndExifIfd_BigEndian)
{
    const std::vector<std::byte> tiff = make_test_tiff_be();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.include_pointer_tags = true;
    const ExifDecodeResult res   = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(res.ifds_written, 2U);
    EXPECT_EQ(res.entries_decoded, 3U);

    store.finalize();

    const std::span<const EntryId> make_ids = store.find_all(
        exif_key("ifd0", 0x010F));
    ASSERT_EQ(make_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(make_ids[0]).value),
              "Canon");

    const std::span<const EntryId> dt_ids = store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(dt_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(dt_ids[0]).value),
              "2024:01:01 00:00:00");
}

TEST(ExifTiffDecode, EstimateMatchesDecodeCounters)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();
    ExifDecodeOptions options;
    options.include_pointer_tags = true;

    const ExifDecodeResult estimate = measure_exif_tiff(tiff, options);
    EXPECT_EQ(estimate.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(estimate.ifds_needed, 2U);
    EXPECT_EQ(estimate.entries_decoded, 3U);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    const ExifDecodeResult decoded = decode_exif_tiff(tiff, store, ifds,
                                                      options);
    EXPECT_EQ(decoded.status, estimate.status);
    EXPECT_EQ(decoded.ifds_needed, estimate.ifds_needed);
    EXPECT_EQ(decoded.entries_decoded, estimate.entries_decoded);
}

TEST(ExifTiffDecode, EstimateRespectsEntryLimitOverrides)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();
    ExifDecodeOptions options;
    options.include_pointer_tags     = true;
    options.limits.max_total_entries = 2U;

    const ExifDecodeResult estimate = measure_exif_tiff(tiff, options);
    EXPECT_EQ(estimate.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(estimate.limit_reason, ExifLimitReason::MaxTotalEntries);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    const ExifDecodeResult decoded = decode_exif_tiff(tiff, store, ifds,
                                                      options);
    EXPECT_EQ(decoded.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(decoded.limit_reason, ExifLimitReason::MaxTotalEntries);
}

TEST(ExifTiffDecode, AcceptsTiffRawVariantHeaders)
{
    auto make_min = [&](uint16_t version_le) {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, version_le);
        append_u32le(&tiff, 8);

        // IFD0 at offset 8 with a single Make tag.
        append_u16le(&tiff, 1);
        append_u16le(&tiff, 0x010F);  // Make
        append_u16le(&tiff, 2);       // ASCII
        append_u32le(&tiff, 6);       // "Canon\0"
        append_u32le(&tiff, 26);      // value offset
        append_u32le(&tiff, 0);       // next IFD

        EXPECT_EQ(tiff.size(), 26U);
        append_bytes(&tiff, "Canon");
        tiff.push_back(std::byte { 0 });
        return tiff;
    };

    // Panasonic RW2 and both Olympus ORF classic-IFD headers.
    const std::array<uint16_t, 3> versions = { 0x0055, 0x4F52, 0x5352 };

    for (const uint16_t v : versions) {
        const std::vector<std::byte> tiff = make_min(v);

        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds,
                                                      options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

        store.finalize();
        const std::span<const EntryId> make_ids = store.find_all(
            exif_key("ifd0", 0x010F));
        ASSERT_EQ(make_ids.size(), 1U);
        EXPECT_EQ(arena_string(store.arena(), store.entry(make_ids[0]).value),
                  "Canon");
    }
}


TEST(ExifTiffDecode, PreservesUtf8Type129)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);

    // IFD0 with a single UTF-8 tag (type 129) stored inline.
    append_u16le(&tiff, 1);
    append_u16le(&tiff, 0x010E);  // ImageDescription
    append_u16le(&tiff, 129);     // UTF-8
    append_u32le(&tiff, 3);       // "Hi\0"
    append_bytes(&tiff, "Hi");
    tiff.push_back(std::byte { 0 });
    tiff.push_back(std::byte { 0 });  // pad to 4
    append_u32le(&tiff, 0);

    MetaStore store;
    std::array<ExifIfdRef, 4> ifds {};
    ExifDecodeOptions options;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("ifd0", 0x010E));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.origin.wire_type.code, 129U);
    EXPECT_EQ(e.value.kind, MetaValueKind::Text);
    EXPECT_EQ(e.value.text_encoding, TextEncoding::Utf8);
    EXPECT_EQ(arena_string(store.arena(), e.value), "Hi");
}


TEST(ExifTiffDecode, AsciiWithEmbeddedNulIsStoredAsBytes)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);

    // IFD0 (offset 8).
    append_u16le(&tiff, 1);

    // ImageDescription (0x010E) ASCII count=4 stored inline: "A\0B\0".
    append_u16le(&tiff, 0x010E);
    append_u16le(&tiff, 2);
    append_u32le(&tiff, 4);
    tiff.push_back(std::byte { 'A' });
    tiff.push_back(std::byte { 0 });
    tiff.push_back(std::byte { 'B' });
    tiff.push_back(std::byte { 0 });

    // next IFD offset.
    append_u32le(&tiff, 0);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.include_pointer_tags = true;
    const ExifDecodeResult res   = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> ids = store.find_all(
        exif_key("ifd0", 0x010E));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
    const std::span<const std::byte> bytes = store.arena().span(
        e.value.data.span);
    ASSERT_EQ(bytes.size(), 4U);
    EXPECT_EQ(bytes[0], std::byte { 'A' });
    EXPECT_EQ(bytes[1], std::byte { 0 });
    EXPECT_EQ(bytes[2], std::byte { 'B' });
    EXPECT_EQ(bytes[3], std::byte { 0 });
}


TEST(ExifTiffDecode, RootIfdBoundsMatchForSpanAndCallback)
{
    for (bool bigtiff : { false, true }) {
        for (uint64_t offset : { uint64_t(0), uint64_t(16), uint64_t(0xfffffff0) }) {
            SCOPED_TRACE(bigtiff);
            SCOPED_TRACE(offset);
            std::vector<std::byte> tiff;
            append_bytes(&tiff, "II");
            append_u16le(&tiff, bigtiff ? 43 : 42);
            if (bigtiff) {
                append_u16le(&tiff, 8);
                append_u16le(&tiff, 0);
                append_u64le(&tiff, offset);
            } else {
                append_u32le(&tiff, static_cast<uint32_t>(offset));
                tiff.resize(16);
            }
            const ExifDecodeStatus expected = offset == 0
                ? ExifDecodeStatus::Ok : ExifDecodeStatus::Malformed;
            MetaStore span_store;
            std::array<ExifIfdRef, 4> ifds {};
            const auto span_result = decode_exif_tiff(tiff, span_store, ifds, {});
            EXPECT_EQ(span_result.status, expected);
            EXPECT_EQ(span_result.entries_decoded, 0U);
            TiffCallbackState callback { tiff };
            const auto source = make_callback_random_access_source(
                tiff.size(), &callback, tiff_read_at);
            const auto range = make_random_access_source_range(source, 0, tiff.size());
            std::array<std::byte, 32> window {}, value {};
            ExifRandomAccessScratch scratch;
            scratch.read_window = window;
            scratch.value = value;
            MetaStore callback_store;
            const auto callback_result = decode_exif_tiff_random_access(
                range, callback_store, ifds, scratch, {});
            EXPECT_TRUE(callback_result.input.ok());
            EXPECT_EQ(callback_result.decode.status, expected);
            EXPECT_EQ(callback_result.decode.entries_decoded, 0U);
        }
    }
}

TEST(ExifTiffDecode, OutOfBoundsValueIsRejected)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);

    // IFD0 (offset 8).
    append_u16le(&tiff, 1);

    // Make (0x010F) ASCII count=6 requires an offset; point it out-of-bounds.
    append_u16le(&tiff, 0x010F);
    append_u16le(&tiff, 2);
    append_u32le(&tiff, 6);
    append_u32le(&tiff, 0x1000);

    // next IFD offset.
    append_u32le(&tiff, 0);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.include_pointer_tags = true;
    const ExifDecodeResult res   = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Malformed);

    store.finalize();
    EXPECT_TRUE(store.entries().empty());
}

TEST(ExifTiffDecode, OversizedValueIsTruncatedWithoutLimitExceeded)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);

    // IFD0 (offset 8), one UNDEFINED entry with 16 bytes at offset 26.
    append_u16le(&tiff, 1);
    append_u16le(&tiff, 0x9286);  // UserComment
    append_u16le(&tiff, 7);       // UNDEFINED
    append_u32le(&tiff, 16);
    append_u32le(&tiff, 26);
    append_u32le(&tiff, 0);

    for (uint32_t i = 0; i < 16; ++i) {
        tiff.push_back(std::byte { static_cast<uint8_t>(i) });
    }

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.limits.max_value_bytes = 8;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(res.limit_reason, ExifLimitReason::None);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("ifd0", 0x9286));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::Truncated));
    EXPECT_EQ(e.value.kind, MetaValueKind::Empty);
}

TEST(ExifTiffDecode, ReportsLimitReasonForMaxEntriesPerIfd)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);

    // IFD0 with two inline SHORT entries.
    append_u16le(&tiff, 2);
    append_u16le(&tiff, 0x0100);
    append_u16le(&tiff, 3);
    append_u32le(&tiff, 1);
    append_u16le(&tiff, 600);
    append_u16le(&tiff, 0);
    append_u16le(&tiff, 0x0101);
    append_u16le(&tiff, 3);
    append_u32le(&tiff, 1);
    append_u16le(&tiff, 400);
    append_u16le(&tiff, 0);
    append_u32le(&tiff, 0);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.limits.max_entries_per_ifd = 1;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(res.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
    EXPECT_EQ(res.limit_ifd_offset, 8U);
    EXPECT_EQ(res.limit_tag, 0U);
}

TEST(ExifTiffDecode, BigTiffReportsLimitReasonForMaxEntriesPerIfd)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 43);
    append_u16le(&tiff, 8);
    append_u16le(&tiff, 0);
    append_u64le(&tiff, 16);
    append_u64le(&tiff, std::numeric_limits<uint64_t>::max());

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.limits.max_entries_per_ifd = 4096U;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(res.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
    EXPECT_EQ(res.limit_ifd_offset, 16U);
    EXPECT_EQ(res.limit_tag, 0U);
}

TEST(ExifTiffDecode, PointerIntoTextSkipsOnlyThatDirectory)
{
    // Some Epson, Kodak and Samsung cameras leave an Interop pointer that leads
    // into text. Two spaces read as an entry count of 8224.
    constexpr uint32_t kText = 86U;
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42U);
    append_u32le(&tiff, 8U);
    append_u16le(&tiff, 2U);
    append_u16le(&tiff, 0x8769U);
    append_u16le(&tiff, 4U);
    append_u32le(&tiff, 1U);
    append_u32le(&tiff, 38U);
    append_u16le(&tiff, 0x8825U);
    append_u16le(&tiff, 4U);
    append_u32le(&tiff, 1U);
    append_u32le(&tiff, 68U);
    append_u32le(&tiff, 0U);
    append_u16le(&tiff, 2U);
    append_u16le(&tiff, 0x8827U);
    append_u16le(&tiff, 3U);
    append_u32le(&tiff, 1U);
    append_u32le(&tiff, 100U);
    append_u16le(&tiff, 0xA005U);
    append_u16le(&tiff, 4U);
    append_u32le(&tiff, 1U);
    append_u32le(&tiff, kText);
    append_u32le(&tiff, 0U);
    append_u16le(&tiff, 1U);
    append_u16le(&tiff, 0x0000U);
    append_u16le(&tiff, 1U);
    append_u32le(&tiff, 4U);
    append_u32le(&tiff, 0x00000302U);
    append_u32le(&tiff, 0U);
    ASSERT_EQ(tiff.size(), kText);

    // The table does not fit the short text and fits the long one.
    for (const size_t text_bytes : { size_t(64), size_t(2 + 8224 * 12) }) {
        std::vector<std::byte> bytes = tiff;
        bytes.resize(kText + text_bytes, std::byte { ' ' });
        const ExifDecodeStatus expected = text_bytes == 64U
                                              ? ExifDecodeStatus::Malformed
                                              : ExifDecodeStatus::Ok;
        for (const bool callback : { false, true }) {
            SCOPED_TRACE(testing::Message() << text_bytes << callback);
            TiffCallbackState state { bytes };
            const RandomAccessSource source
                = callback
                      ? make_callback_random_access_source(bytes.size(), &state,
                                                           tiff_read_at)
                      : make_memory_random_access_source(bytes);
            std::array<std::byte, 128> window {};
            std::array<std::byte, 64> value {};
            ExifRandomAccessScratch scratch;
            scratch.read_window = window;
            scratch.value       = value;

            MetaStore store;
            const ExifDecodeResult result
                = decode_exif_tiff_random_access(
                      make_random_access_source_range(source), store, {},
                      scratch, ExifDecodeOptions {})
                      .decode;
            EXPECT_EQ(result.status, expected);
            EXPECT_EQ(result.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
            EXPECT_EQ(result.limit_ifd_offset, kText);
            EXPECT_EQ(result.entries_decoded, 5U);
            store.finalize();
            EXPECT_EQ(store.find_all(exif_key("exififd", 0x8827U)).size(), 1U);
            EXPECT_EQ(store.find_all(exif_key("gpsifd", 0x0000U)).size(), 1U);

            // A limit on the whole read still ends it, and names itself.
            ExifDecodeOptions limited;
            limited.limits.max_total_entries = 4U;
            MetaStore limited_store;
            const ExifDecodeResult stopped
                = decode_exif_tiff_random_access(
                      make_random_access_source_range(source), limited_store,
                      {}, scratch, limited)
                      .decode;
            EXPECT_EQ(stopped.status, ExifDecodeStatus::LimitExceeded);
            EXPECT_EQ(stopped.limit_reason, ExifLimitReason::MaxTotalEntries);
        }
    }
}

TEST(ExifTiffDecode, BigTiffOutOfBoundsValueOffsetIsMalformed)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 43);
    append_u16le(&tiff, 8);
    append_u16le(&tiff, 0);
    append_u64le(&tiff, 16);

    append_u64le(&tiff, 1);
    append_u16le(&tiff, 0x010F);
    append_u16le(&tiff, 2);
    append_u64le(&tiff, 16);
    append_u64le(&tiff, std::numeric_limits<uint64_t>::max() - 7ULL);
    append_u64le(&tiff, 0);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.include_pointer_tags = true;
    const ExifDecodeResult res   = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Malformed);

    store.finalize();
    EXPECT_TRUE(store.entries().empty());
}


TEST(SimpleMetaRead, ScansAndDecodesJpegApp1Exif)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();

    std::vector<std::byte> jpeg;
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD8 });

    std::vector<std::byte> payload;
    append_bytes(&payload, "Exif");
    payload.push_back(std::byte { 0 });
    payload.push_back(std::byte { 0 });
    payload.insert(payload.end(), tiff.begin(), tiff.end());

    const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2U);
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xE1 });
    jpeg.push_back(std::byte { static_cast<uint8_t>((seg_len >> 8) & 0xFF) });
    jpeg.push_back(std::byte { static_cast<uint8_t>((seg_len >> 0) & 0xFF) });
    jpeg.insert(jpeg.end(), payload.begin(), payload.end());

    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD9 });

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(jpeg, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
              "2024:01:01 00:00:00");
}


TEST(SimpleMetaRead, DecodesEmbeddedJpegFromRawTag002E)
{
    // Build an embedded JPEG preview containing a minimal APP1 Exif segment.
    const std::vector<std::byte> tiff = make_test_tiff_le();

    std::vector<std::byte> jpeg;
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD8 });

    std::vector<std::byte> payload;
    append_bytes(&payload, "Exif");
    payload.push_back(std::byte { 0 });
    payload.push_back(std::byte { 0 });
    payload.insert(payload.end(), tiff.begin(), tiff.end());

    const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2U);
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xE1 });
    jpeg.push_back(std::byte { static_cast<uint8_t>((seg_len >> 8) & 0xFF) });
    jpeg.push_back(std::byte { static_cast<uint8_t>((seg_len >> 0) & 0xFF) });
    jpeg.insert(jpeg.end(), payload.begin(), payload.end());

    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD9 });

    // Build an outer TIFF that stores the embedded JPEG as tag 0x002E.
    std::vector<std::byte> outer;
    append_bytes(&outer, "II");
    append_u16le(&outer, 42);
    append_u32le(&outer, 8);

    // IFD0 at offset 8: one entry, then next IFD offset.
    append_u16le(&outer, 1);
    append_u16le(&outer, 0x002E);  // JpgFromRaw
    append_u16le(&outer, 7);       // UNDEFINED
    append_u32le(&outer, static_cast<uint32_t>(jpeg.size()));
    append_u32le(&outer, 26);  // value offset (right after this IFD)
    append_u32le(&outer, 0);

    EXPECT_EQ(outer.size(), 26U);
    outer.insert(outer.end(), jpeg.begin(), jpeg.end());

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 16> ifds {};
    std::array<std::byte, 8192> payload_scratch {};
    std::array<uint32_t, 64> payload_parts {};
    ExifDecodeOptions exif_options;
    exif_options.decode_embedded_containers = true;
    PayloadOptions payload_options;

    const SimpleMetaResult res
        = simple_meta_read(outer, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
              "2024:01:01 00:00:00");
}


TEST(SimpleMetaRead, DecodesEmbeddedJpegMakerNoteFromRawTag002E)
{
    const std::vector<std::byte> tiff = make_test_panasonic_tiff_le();

    std::vector<std::byte> jpeg;
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD8 });

    std::vector<std::byte> payload;
    append_bytes(&payload, "Exif");
    payload.push_back(std::byte { 0 });
    payload.push_back(std::byte { 0 });
    payload.insert(payload.end(), tiff.begin(), tiff.end());

    const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2U);
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xE1 });
    jpeg.push_back(std::byte { static_cast<uint8_t>((seg_len >> 8) & 0xFF) });
    jpeg.push_back(std::byte { static_cast<uint8_t>((seg_len >> 0) & 0xFF) });
    jpeg.insert(jpeg.end(), payload.begin(), payload.end());

    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD9 });

    std::vector<std::byte> outer;
    append_bytes(&outer, "II");
    append_u16le(&outer, 42);
    append_u32le(&outer, 8);

    append_u16le(&outer, 1);
    append_u16le(&outer, 0x002E);  // JpgFromRaw
    append_u16le(&outer, 7);       // UNDEFINED
    append_u32le(&outer, static_cast<uint32_t>(jpeg.size()));
    append_u32le(&outer, 26);
    append_u32le(&outer, 0);

    EXPECT_EQ(outer.size(), 26U);
    outer.insert(outer.end(), jpeg.begin(), jpeg.end());

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 16> ifds {};
    std::array<std::byte, 8192> payload_scratch {};
    std::array<uint32_t, 64> payload_parts {};
    ExifDecodeOptions exif_options;
    exif_options.decode_makernote           = true;
    exif_options.decode_embedded_containers = true;
    PayloadOptions payload_options;

    const SimpleMetaResult res
        = simple_meta_read(outer, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> dt_ids = store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(dt_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(dt_ids[0]).value),
              "2024:01:01 00:00:00");

    const std::span<const EntryId> wb_ids = store.find_all(
        exif_key("mk_panasonic0", 0x0003));
    ASSERT_EQ(wb_ids.size(), 1U);
    EXPECT_EQ(store.entry(wb_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(wb_ids[0]).value.elem_type, MetaElementType::U16);
    EXPECT_EQ(store.entry(wb_ids[0]).value.data.u64, 4U);
}


TEST(ExifTiffDecode, DecodesPentaxMakerNoteFromDngPrivateData)
{
    const std::vector<std::byte> tiff = make_test_pentax_dng_tiff_le();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_pentax0", 0x000C));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U16);
    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 2U);
}


TEST(ExifTiffDecode, DecodesNikonNefInfoDistortionInfoAsMakerNoteFields)
{
    const std::vector<std::byte> tiff = make_test_nikon_nefinfo_tiff_le();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> version_ids = store.find_all(
        exif_key("mk_nikon_distortioninfo_0", 0x0000));
    ASSERT_EQ(version_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(version_ids[0]).value),
              "0100");

    const std::span<const EntryId> nefinfo_dist_ids = store.find_all(
        exif_key("mk_nikon_nefinfo_0", 0x0005));
    ASSERT_EQ(nefinfo_dist_ids.size(), 1U);
    EXPECT_EQ(store.entry(nefinfo_dist_ids[0]).value.kind,
              MetaValueKind::Bytes);

    const std::span<const EntryId> nefinfo_unknown_ids = store.find_all(
        exif_key("mk_nikon_nefinfo_0", 0x000B));
    ASSERT_EQ(nefinfo_unknown_ids.size(), 1U);
    EXPECT_EQ(store.entry(nefinfo_unknown_ids[0]).value.kind,
              MetaValueKind::Bytes);
    EXPECT_EQ(store.entry(nefinfo_unknown_ids[0]).value.count, 14U);

    const std::span<const EntryId> enabled_ids = store.find_all(
        exif_key("mk_nikon_distortioninfo_0", 0x0004));
    ASSERT_EQ(enabled_ids.size(), 1U);
    EXPECT_EQ(store.entry(enabled_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(enabled_ids[0]).value.elem_type, MetaElementType::U8);
    EXPECT_EQ(store.entry(enabled_ids[0]).value.data.u64, 1U);

    const std::span<const EntryId> coeff1_ids = store.find_all(
        exif_key("mk_nikon_distortioninfo_0", 0x0014));
    ASSERT_EQ(coeff1_ids.size(), 1U);
    EXPECT_EQ(store.entry(coeff1_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(coeff1_ids[0]).value.elem_type,
              MetaElementType::SRational);
    EXPECT_EQ(store.entry(coeff1_ids[0]).value.data.sr.numer, -1429);
    EXPECT_EQ(store.entry(coeff1_ids[0]).value.data.sr.denom, 100000);

    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_distortioninfo_0", 0x001C)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_distortioninfo_0", 0x0024)).size(),
        1U);
}


TEST(ExifTiffDecode, DecodesSigmaMakerNoteUnderSigmaIfd)
{
    const std::vector<std::byte> tiff = make_test_sigma_tiff_le();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> serial_ids = store.find_all(
        exif_key("mk_sigma0", 0x0002));
    ASSERT_EQ(serial_ids.size(), 1U);
    EXPECT_EQ(store.entry(serial_ids[0]).value.kind, MetaValueKind::Text);
    EXPECT_EQ(arena_string(store.arena(), store.entry(serial_ids[0]).value),
              "90301541");

    const std::span<const EntryId> drive_mode_ids = store.find_all(
        exif_key("mk_sigma0", 0x0003));
    ASSERT_EQ(drive_mode_ids.size(), 1U);

    EXPECT_TRUE(store.find_all(exif_key("mkifd0", 0x0002)).empty());
}


TEST(ExifTiffDecode, DecodesSigmaWbSettingsSubtables)
{
    const std::vector<std::byte> tiff = make_test_sigma_wb_tiff_le();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> auto_ids = store.find_all(
        exif_key("mk_sigma_wbsettings_0", 0x0000));
    ASSERT_EQ(auto_ids.size(), 1U);
    const Entry& auto_entry = store.entry(auto_ids[0]);
    EXPECT_EQ(auto_entry.value.kind, MetaValueKind::Array);
    EXPECT_EQ(auto_entry.value.elem_type, MetaElementType::F32);
    EXPECT_EQ(auto_entry.value.count, 3U);

    const std::span<const std::byte> auto_raw = store.arena().span(
        auto_entry.value.data.span);
    ASSERT_EQ(auto_raw.size(), 12U);
    uint32_t first_bits = 0U;
    uint32_t last_bits  = 0U;
    std::memcpy(&first_bits, auto_raw.data() + 0, sizeof(first_bits));
    std::memcpy(&last_bits, auto_raw.data() + 8, sizeof(last_bits));
    EXPECT_EQ(first_bits, f32_bits(1.0f));
    EXPECT_EQ(last_bits, f32_bits(3.0f));

    const std::span<const EntryId> custom3_ids = store.find_all(
        exif_key("mk_sigma_wbsettings_0", 0x001B));
    ASSERT_EQ(custom3_ids.size(), 1U);
    const Entry& custom3_entry = store.entry(custom3_ids[0]);
    EXPECT_EQ(custom3_entry.value.kind, MetaValueKind::Array);
    EXPECT_EQ(custom3_entry.value.elem_type, MetaElementType::F32);
    EXPECT_EQ(custom3_entry.value.count, 3U);

    const std::span<const std::byte> custom3_raw = store.arena().span(
        custom3_entry.value.data.span);
    ASSERT_EQ(custom3_raw.size(), 12U);
    std::memcpy(&first_bits, custom3_raw.data() + 0, sizeof(first_bits));
    std::memcpy(&last_bits, custom3_raw.data() + 8, sizeof(last_bits));
    EXPECT_EQ(first_bits, f32_bits(28.0f));
    EXPECT_EQ(last_bits, f32_bits(30.0f));
}


TEST(SimpleMetaRead, DecodesRafEmbeddedTiff)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();

    std::vector<std::byte> raf;
    append_bytes(&raf, "FUJIFILMCCD-RAW ");
    raf.resize(160, std::byte { 0 });
    raf.insert(raf.end(), tiff.begin(), tiff.end());

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(raf, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);
    ASSERT_GE(res.scan.written, 1U);
    EXPECT_EQ(blocks[0].format, ContainerFormat::Raf);
    EXPECT_EQ(blocks[0].kind, ContainerBlockKind::Exif);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("ifd0", 0x010F));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value), "Canon");
}

TEST(SimpleMetaRead, DecodesRafPreviewJpegExif)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();

    std::vector<std::byte> jpeg;
    jpeg.push_back(std::byte { 0xff });
    jpeg.push_back(std::byte { 0xd8 });
    std::vector<std::byte> exif_payload;
    append_bytes(&exif_payload, "Exif");
    exif_payload.push_back(std::byte { 0 });
    exif_payload.push_back(std::byte { 0 });
    exif_payload.insert(exif_payload.end(), tiff.begin(), tiff.end());
    append_jpeg_segment(&jpeg, 0xffe1, exif_payload);
    jpeg.push_back(std::byte { 0xff });
    jpeg.push_back(std::byte { 0xd9 });

    const uint32_t preview_off = 128U;
    const uint32_t tiff_off    = 512U;

    std::vector<std::byte> raf;
    append_bytes(&raf, "FUJIFILMCCD-RAW ");
    raf.resize(0x54U, std::byte { 0x00 });
    append_u32be(&raf, preview_off);
    append_u32be(&raf, static_cast<uint32_t>(jpeg.size()));
    raf.resize(0x64U, std::byte { 0x00 });
    append_u32be(&raf, tiff_off);
    append_u32be(&raf, 14U);
    raf.resize(preview_off, std::byte { 0x00 });
    raf.insert(raf.end(), jpeg.begin(), jpeg.end());
    raf.resize(tiff_off, std::byte { 0x00 });
    append_bytes(&raf, "II");
    append_u16le(&raf, 42);
    append_u32le(&raf, 8);
    append_u16le(&raf, 0);
    append_u32le(&raf, 0);

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(raf, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);
    ASSERT_GE(res.scan.written, 2U);
    EXPECT_EQ(blocks[0].format, ContainerFormat::Raf);
    EXPECT_EQ(blocks[0].kind, ContainerBlockKind::Exif);

    store.finalize();
    const std::span<const EntryId> make_ids = store.find_all(
        exif_key("ifd0", 0x010F));
    ASSERT_EQ(make_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(make_ids[0]).value),
              "Canon");

    const std::span<const EntryId> date_ids = store.find_all(
        exif_key("exififd", 0x9003));
    ASSERT_EQ(date_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(date_ids[0]).value),
              "2024:01:01 00:00:00");
}

#if !defined(OPENMETA_TEST_SHARED)
TEST(SimpleMetaRead, LegacyRafHeaderStopsAtDeclaredPreview)
{
    std::vector<std::byte> raf;
    append_bytes(&raf, "FUJIFILMCCD-RAW ");
    raf.resize(0x3cU, std::byte { 0 });
    append_bytes(&raf, "0100");
    raf.resize(0x54U, std::byte { 0 });
    append_u32be(&raf, 0x6cU);
    append_u32be(&raf, 0x20U);
    append_u32be(&raf, 0x100U);
    append_u32be(&raf, 12U);
    raf.resize(0x78U, std::byte { 0 });
    append_u32be(&raf, 0xffff0000U);
    append_u32be(&raf, 0xffffffffU);
    raf.resize(0x100U, std::byte { 0 });
    append_u32be(&raf, 1U);
    append_u16be(&raf, 0x0100U);
    append_u16be(&raf, 4U);
    append_u16be(&raf, 6048U);
    append_u16be(&raf, 4032U);
    MetaStore span_store;
    const ExifDecodeResult span_result
        = raf_internal::decode_raf_native(raf, span_store, ExifDecodeLimits {});
    ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);
    TiffCallbackState callback { raf };
    const RandomAccessSource source
        = make_callback_random_access_source(raf.size(), &callback,
                                             tiff_read_at);
    std::array<std::byte, 256> values {};
    ExifRandomAccessScratch scratch;
    scratch.value = values;
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = raf_internal::decode_raf_native_random_access(
            make_random_access_source_range(source), callback_store, scratch,
            ExifDecodeLimits {}, RandomAccessReadLimits {});
    ASSERT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);
    ASSERT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);
    std::array<MetaStore*, 2> stores = { &span_store, &callback_store };
    for (MetaStore* store : stores) {
        store->finalize();
        EXPECT_TRUE(store->find_all(exif_key("raf_header", 0x0078U)).empty());
        EXPECT_TRUE(store->find_all(exif_key("raf_header", 0x007cU)).empty());
        ASSERT_EQ(store->find_all(exif_key("raf_0", 0x0100U)).size(), 1U);
    }
}
#endif

TEST(SimpleMetaRead, DecodesRafNativeDirectory)
{
    const std::vector<std::byte> tiff = make_test_tiff_le();

    std::vector<std::byte> dir;
    append_u32be(&dir, 3U);
    append_u16be(&dir, 0x0100U);
    append_u16be(&dir, 4U);
    append_u16be(&dir, 6048U);
    append_u16be(&dir, 4032U);
    append_u16be(&dir, 0x0110U);
    append_u16be(&dir, 4U);
    append_u16be(&dir, 12U);
    append_u16be(&dir, 8U);
    append_u16be(&dir, 0xc000U);
    append_u16be(&dir, 16U);
    append_u32be(&dir, 6048U);
    append_u32be(&dir, 6048U);
    append_u32be(&dir, 4032U);
    append_u32be(&dir, 4032U);

    const uint32_t dir_off  = 192U;
    const uint32_t tiff_off = 320U;

    std::vector<std::byte> raf;
    append_bytes(&raf, "FUJIFILMCCD-RAW ");
    raf.resize(0x3cU, std::byte { 0x00 });
    append_bytes(&raf, "0200");
    raf.resize(0x5cU, std::byte { 0x00 });
    append_u32be(&raf, dir_off);
    append_u32be(&raf, static_cast<uint32_t>(dir.size()));
    append_u32be(&raf, tiff_off);
    append_u32be(&raf, static_cast<uint32_t>(tiff.size()));
    raf.resize(dir_off, std::byte { 0x00 });
    raf.insert(raf.end(), dir.begin(), dir.end());
    raf.resize(tiff_off, std::byte { 0x00 });
    raf.insert(raf.end(), tiff.begin(), tiff.end());

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(raf, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);
    EXPECT_GT(res.exif.entries_decoded, 0U);

    store.finalize();

    const std::span<const EntryId> version_ids = store.find_all(
        exif_key("raf_header", 0x003c));
    ASSERT_EQ(version_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(version_ids[0]).value),
              "0200");

    const std::span<const EntryId> size_ids = store.find_all(
        exif_key("raf_0", 0x0100));
    ASSERT_EQ(size_ids.size(), 1U);
    const Entry& size_entry = store.entry(size_ids[0]);
    EXPECT_EQ(size_entry.value.kind, MetaValueKind::Array);
    EXPECT_EQ(size_entry.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(size_entry.value.count, 2U);

    const std::span<const EntryId> left_ids = store.find_all(
        exif_key("raf_0", 0x0110));
    ASSERT_EQ(left_ids.size(), 1U);
    const Entry& left_entry = store.entry(left_ids[0]);
    EXPECT_EQ(left_entry.value.kind, MetaValueKind::Array);
    EXPECT_EQ(left_entry.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(left_entry.value.count, 2U);

    const std::span<const EntryId> width_ids = store.find_all(
        exif_key("mk_fuji_rafdata_0", 0x0000));
    ASSERT_EQ(width_ids.size(), 1U);
    EXPECT_EQ(store.entry(width_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(width_ids[0]).value.elem_type, MetaElementType::U32);
    EXPECT_EQ(store.entry(width_ids[0]).value.data.u64, 6048U);

    const VendorRawProcessingSummary summary
        = vendor_raw_processing_from_store(store,
                                           VendorRawProcessingFamily::Fujifilm);
    EXPECT_GE(summary.fields_seen, 1U);
    EXPECT_GE(summary.geometry_fields, 1U);
    EXPECT_GE(summary.raw_data_fields, 1U);
}


TEST(SimpleMetaRead, DecodesX3fEmbeddedExifTiff)
{
    const std::vector<std::byte> tiff = make_test_tiff_be();

    std::vector<std::byte> x3f;
    append_bytes(&x3f, "FOVb");
    x3f.resize(128, std::byte { 0 });
    append_bytes(&x3f, "Exif");
    x3f.push_back(std::byte { 0 });
    x3f.push_back(std::byte { 0 });
    x3f.insert(x3f.end(), tiff.begin(), tiff.end());

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(x3f, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);
    ASSERT_GE(res.scan.written, 1U);
    EXPECT_EQ(blocks[0].format, ContainerFormat::X3f);
    EXPECT_EQ(blocks[0].kind, ContainerBlockKind::Exif);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("ifd0", 0x010F));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value), "Canon");
}

TEST(SimpleMetaRead, DecodesX3fNativeHeaderAndProperties)
{
    std::vector<std::byte> x3f;
    append_bytes(&x3f, "FOVb");
    append_u32le(&x3f, (2U << 16U) | 3U);
    append_bytes(&x3f, "0123456789abcdef");
    append_u32le(&x3f, 0U);
    append_u32le(&x3f, 2640U);
    append_u32le(&x3f, 1760U);
    append_u32le(&x3f, 0U);
    x3f.resize(104U, std::byte { 0 });
    write_fixed_ascii_at(&x3f, 40U, 32U, "Auto");
    write_fixed_ascii_at(&x3f, 72U, 32U, "Standard");

    x3f.resize(264U, std::byte { 0 });
    x3f[104U] = std::byte { 1U };
    write_u32le_at(&x3f, 136U, f32_bits(0.5F));

    const std::array<X3fPropPair, 6> props
        = { { { "CAMMANUF", "SIGMA" },
              { "CAMMODEL", "SIGMA DP2" },
              { "ISO", "100" },
              { "IMAGERTEMP", "20" },
              { "WB_DESC", "Auto" },
              { "TIME", "2026:05:09 10:20:30" } } };
    const std::vector<std::byte> prop = make_x3f_prop_section(props);
    const uint32_t prop_off           = static_cast<uint32_t>(x3f.size());
    x3f.insert(x3f.end(), prop.begin(), prop.end());

    const uint32_t dir_off = static_cast<uint32_t>(x3f.size());
    append_bytes(&x3f, "SECd");
    append_u32le(&x3f, 1U);
    append_u32le(&x3f, 1U);
    append_u32le(&x3f, prop_off);
    append_u32le(&x3f, static_cast<uint32_t>(prop.size()));
    append_bytes(&x3f, "PROP");
    append_u32le(&x3f, dir_off);

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(x3f, store, blocks, ifds, payload_scratch,
                           payload_parts, exif_options, payload_options);
    EXPECT_EQ(res.exif.status, ExifDecodeStatus::Ok);
    EXPECT_GT(res.exif.entries_decoded, 0U);

    store.finalize();

    const std::span<const EntryId> width_ids = store.find_all(
        exif_key("x3f_header", 0x0007));
    ASSERT_EQ(width_ids.size(), 1U);
    EXPECT_EQ(store.entry(width_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(width_ids[0]).value.elem_type, MetaElementType::U32);
    EXPECT_EQ(store.entry(width_ids[0]).value.data.u64, 2640U);

    const std::span<const EntryId> wb_ids = store.find_all(
        exif_key("x3f_header", 0x000a));
    ASSERT_EQ(wb_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(wb_ids[0]).value),
              "Auto");

    const std::span<const EntryId> scene_ids = store.find_all(
        exif_key("x3f_header", 0x0012));
    ASSERT_EQ(scene_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(scene_ids[0]).value),
              "Standard");

    const std::span<const EntryId> exposure_ids = store.find_all(
        exif_key("x3f_header_ext", 0x0001));
    ASSERT_EQ(exposure_ids.size(), 1U);
    EXPECT_EQ(store.entry(exposure_ids[0]).value.elem_type,
              MetaElementType::F32);
    EXPECT_EQ(store.entry(exposure_ids[0]).value.data.f32_bits, f32_bits(0.5F));

    const std::span<const EntryId> make_ids = store.find_all(
        exif_key("x3f_prop", 0x0007));
    ASSERT_EQ(make_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(make_ids[0]).value),
              "SIGMA");

    const std::span<const EntryId> model_ids = store.find_all(
        exif_key("x3f_prop", 0x0008));
    ASSERT_EQ(model_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(model_ids[0]).value),
              "SIGMA DP2");

    const VendorRawProcessingSummary summary
        = vendor_raw_processing_from_store(store,
                                           VendorRawProcessingFamily::Sigma);
    EXPECT_GE(summary.fields_seen, 1U);
    EXPECT_GE(summary.color_fields, 1U);
    EXPECT_GE(summary.white_balance_fields, 1U);
    EXPECT_GE(summary.geometry_fields, 1U);
    EXPECT_GE(summary.sensor_fields, 1U);
    EXPECT_GE(summary.private_table_fields, 1U);
}


TEST(SimpleMetaRead, PromotesPngTextChunksIntoStructuredEntries)
{
    std::vector<std::byte> png = {
        std::byte { 0x89 }, std::byte { 0x50 }, std::byte { 0x4E },
        std::byte { 0x47 }, std::byte { 0x0D }, std::byte { 0x0A },
        std::byte { 0x1A }, std::byte { 0x0A },
    };

    std::vector<std::byte> text_chunk;
    append_bytes(&text_chunk, "Author");
    text_chunk.push_back(std::byte { 0x00 });
    append_bytes(&text_chunk, "Alice");
    append_png_chunk(&png, fourcc('t', 'E', 'X', 't'), text_chunk);

    std::vector<std::byte> itxt;
    append_bytes(&itxt, "Description");
    itxt.push_back(std::byte { 0x00 });
    itxt.push_back(std::byte { 0x00 });
    itxt.push_back(std::byte { 0x00 });
    append_bytes(&itxt, "en");
    itxt.push_back(std::byte { 0x00 });
    append_bytes(&itxt, "Beschreibung");
    itxt.push_back(std::byte { 0x00 });
    append_bytes(&itxt, "OpenMeta PNG");
    append_png_chunk(&png, fourcc('i', 'T', 'X', 't'), itxt);

#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
    const std::string_view comment_text = "Shot A";
    uLongf comp_cap = compressBound(static_cast<uLong>(comment_text.size()));
    std::vector<std::byte> comp(static_cast<size_t>(comp_cap));
    const int zres
        = compress2(reinterpret_cast<Bytef*>(comp.data()), &comp_cap,
                    reinterpret_cast<const Bytef*>(comment_text.data()),
                    static_cast<uLong>(comment_text.size()),
                    Z_BEST_COMPRESSION);
    ASSERT_EQ(zres, Z_OK);
    comp.resize(static_cast<size_t>(comp_cap));

    std::vector<std::byte> ztxt;
    append_bytes(&ztxt, "Comment");
    ztxt.push_back(std::byte { 0x00 });
    ztxt.push_back(std::byte { 0x00 });
    ztxt.insert(ztxt.end(), comp.begin(), comp.end());
    append_png_chunk(&png, fourcc('z', 'T', 'X', 't'), ztxt);
#endif

    append_png_chunk(&png, fourcc('I', 'E', 'N', 'D'), {});

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 4096> payload_scratch {};
    std::array<uint32_t, 16> payload_parts {};
    SimpleMetaDecodeOptions options;
    options.payload.decompress = true;
    const SimpleMetaResult res = simple_meta_read(png, store, blocks, ifds,
                                                  payload_scratch,
                                                  payload_parts, options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);

    store.finalize();

    const std::span<const EntryId> author_ids = store.find_all(
        png_text_key("Author", "text"));
    ASSERT_EQ(author_ids.size(), 1U);
    EXPECT_EQ(store.entry(author_ids[0]).value.kind, MetaValueKind::Text);
    EXPECT_EQ(store.entry(author_ids[0]).value.text_encoding,
              TextEncoding::Unknown);
    EXPECT_EQ(arena_string(store.arena(), store.entry(author_ids[0]).value),
              "Alice");

    const std::span<const EntryId> description_text_ids = store.find_all(
        png_text_key("Description", "text"));
    ASSERT_EQ(description_text_ids.size(), 1U);
    EXPECT_EQ(store.entry(description_text_ids[0]).value.text_encoding,
              TextEncoding::Utf8);
    EXPECT_EQ(arena_string(store.arena(),
                           store.entry(description_text_ids[0]).value),
              "OpenMeta PNG");

    const std::span<const EntryId> description_lang_ids = store.find_all(
        png_text_key("Description", "language"));
    ASSERT_EQ(description_lang_ids.size(), 1U);
    EXPECT_EQ(store.entry(description_lang_ids[0]).value.text_encoding,
              TextEncoding::Ascii);
    EXPECT_EQ(arena_string(store.arena(),
                           store.entry(description_lang_ids[0]).value),
              "en");

    const std::span<const EntryId> description_translated_ids = store.find_all(
        png_text_key("Description", "translated_keyword"));
    ASSERT_EQ(description_translated_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(),
                           store.entry(description_translated_ids[0]).value),
              "Beschreibung");

#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
    const std::span<const EntryId> comment_ids = store.find_all(
        png_text_key("Comment", "text"));
    ASSERT_EQ(comment_ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(comment_ids[0]).value),
              "Shot A");
#endif
}


TEST(SimpleMetaRead, DecodesJpegCommentBlock)
{
    std::vector<std::byte> jpeg;
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD8 });

    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xFE });
    append_u16be(&jpeg, 23U);
    append_bytes(&jpeg, "OpenMeta JPEG comment");

    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD9 });

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 256> payload_scratch {};
    std::array<uint32_t, 8> payload_parts {};
    const SimpleMetaDecodeOptions options {};
    const SimpleMetaResult res = simple_meta_read(jpeg, store, blocks, ifds,
                                                  payload_scratch,
                                                  payload_parts, options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(comment_key());
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Text);
    EXPECT_EQ(store.entry(ids[0]).value.text_encoding, TextEncoding::Ascii);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
              "OpenMeta JPEG comment");
}


TEST(SimpleMetaRead, DecodesGifCommentExtension)
{
    std::vector<std::byte> gif;
    append_bytes(&gif, "GIF89a");
    gif.push_back(std::byte { 0x01 });
    gif.push_back(std::byte { 0x00 });
    gif.push_back(std::byte { 0x01 });
    gif.push_back(std::byte { 0x00 });
    gif.push_back(std::byte { 0x00 });
    gif.push_back(std::byte { 0x00 });
    gif.push_back(std::byte { 0x00 });

    gif.push_back(std::byte { 0x21 });
    gif.push_back(std::byte { 0xFE });
    gif.push_back(std::byte { 0x08 });
    append_bytes(&gif, "gif text");
    gif.push_back(std::byte { 0x00 });
    gif.push_back(std::byte { 0x3B });

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 256> payload_scratch {};
    std::array<uint32_t, 8> payload_parts {};
    const SimpleMetaDecodeOptions options {};
    const SimpleMetaResult res = simple_meta_read(gif, store, blocks, ifds,
                                                  payload_scratch,
                                                  payload_parts, options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(comment_key());
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Text);
    EXPECT_EQ(store.entry(ids[0]).value.text_encoding, TextEncoding::Ascii);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
              "gif text");
}

}  // namespace openmeta
