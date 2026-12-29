// SPDX-License-Identifier: Apache-2.0

#include "openmeta/iptc_iim_decode.h"
#include "openmeta/iptc_iim_serialize.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/metadata_translation.h"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    static PrepareTransferRequest iptc_request(TransferTargetFormat target)
    {
        PrepareTransferRequest request;
        request.target_format      = target;
        request.include_exif_app1  = false;
        request.include_xmp_app1   = false;
        request.include_icc_app2   = false;
        request.include_iptc_app13 = true;
        return request;
    }

    static void expect_carriers(const MetaStore& store,
                                std::span<const std::byte> expected,
                                uint32_t warnings = 0U)
    {
        for (const TransferTargetFormat target :
             { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff }) {
            PreparedTransferBundle bundle;
            const PrepareTransferResult prepared
                = prepare_metadata_for_target(store, iptc_request(target),
                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok);
            EXPECT_EQ(prepared.warnings, warnings);
            ASSERT_EQ(bundle.blocks.size(), 1U);
            EXPECT_EQ(bundle.blocks[0].kind, TransferBlockKind::IptcIim);
            const std::span<const std::byte> payload(bundle.blocks[0].payload);
            if (target == TransferTargetFormat::Tiff) {
                ASSERT_EQ(payload.size(), expected.size());
                EXPECT_EQ(std::memcmp(payload.data(), expected.data(),
                                      expected.size()),
                          0);
            } else {
                ASSERT_EQ(payload.size(),
                          26U + expected.size() + (expected.size() & 1U));
                EXPECT_EQ(std::memcmp(payload.data(), "Photoshop 3.0\0", 14U),
                          0);
                EXPECT_EQ(std::memcmp(payload.data() + 14U, "8BIM\4\4\0\0", 8U),
                          0);
                uint32_t length = 0U;
                for (size_t index = 22U; index < 26U; ++index) {
                    length = (length << 8U)
                             | std::to_integer<uint8_t>(payload[index]);
                }
                EXPECT_EQ(length, expected.size());
                EXPECT_EQ(std::memcmp(payload.data() + 26U, expected.data(),
                                      expected.size()),
                          0);
                if ((expected.size() & 1U) != 0U) {
                    EXPECT_EQ(payload.back(), std::byte { 0 });
                }
            }
        }
    }

    static std::vector<std::byte> canonical(const MetaStore& store)
    {
        const IptcIimSerializeResult measured = serialize_iptc_iim(store, {});
        EXPECT_EQ(measured.status, IptcIimSerializeStatus::OutputTruncated);
        std::vector<std::byte> bytes(static_cast<size_t>(measured.needed));
        EXPECT_TRUE(serialize_iptc_iim(store, bytes).ok());
        return bytes;
    }

}  // namespace

TEST(IptcIimSerializeTransfer,
     GenericAuthoringAndUtf8TranslationMatchBothCarriers)
{
    std::array<MetadataAuthoringEntry, 3> entries;
    entries[0].key   = make_iptc_dataset_key_view(2U, 25U);
    entries[0].value = make_value_view_text("first", TextEncoding::Ascii);
    entries[1]       = entries[0];
    entries[2].key   = make_iptc_dataset_key_view(2U, 5U);
    entries[2].value = make_value_view_text("title", TextEncoding::Ascii);
    MetaStore authored;
    ASSERT_TRUE(create_metadata_store(entries, &authored).ok());
    expect_carriers(authored, canonical(authored));

    constexpr std::string_view dc = "http://purl.org/dc/elements/1.1/";
    entries[0].key                = make_xmp_property_key_view(dc,
                                                               "title[@xml:lang=x-default]");
    entries[0].value = make_value_view_text("Caf\xc3\xa9", TextEncoding::Utf8);
    entries[1].key   = make_xmp_property_key_view(dc, "subject[2]");
    entries[1].value = make_value_view_text("second", TextEncoding::Utf8);
    entries[2].key   = make_xmp_property_key_view(dc, "subject[1]");
    entries[2].value = make_value_view_text("first", TextEncoding::Utf8);
    MetaStore source;
    ASSERT_TRUE(create_metadata_store(entries, &source).ok());
    MetadataIptcTranslationOptions options;
    options.source_mode = MetadataDescriptiveTranslationSourceMode::All;
    MetaStore translated;
    ASSERT_EQ(translate_xmp_iptc_metadata(source, options, &translated).status,
              MetadataDescriptiveTranslationStatus::Ok);
    const std::vector<std::byte> bytes = canonical(translated);
    expect_carriers(translated, bytes);
    MetaStore decoded;
    ASSERT_EQ(decode_iptc_iim(bytes, decoded).status, IptcIimDecodeStatus::Ok);
    decoded.finalize();
    ASSERT_EQ(decoded.entries().size(), 4U);
    EXPECT_EQ(decoded.entry(0U).key.data.iptc_dataset.record, 1U);
    EXPECT_EQ(decoded.entry(0U).key.data.iptc_dataset.dataset, 90U);
    EXPECT_EQ(canonical(decoded), bytes);
}

TEST(IptcIimSerializeTransfer,
     UnsupportedAndDamagedEntriesAreSkippedOnlyByTransfer)
{
    MetaStore store;
    Entry entry;
    entry.key   = make_iptc_dataset_key(2U, 5U);
    entry.value = make_text(store.arena(), "ok", TextEncoding::Ascii);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    entry.key   = make_iptc_dataset_key(2U, 10U);
    entry.value = make_u8(5U);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    entry.key   = make_iptc_dataset_key(2U, 25U);
    entry.value = make_text(store.arena(), "damaged", TextEncoding::Ascii);
    entry.flags = EntryFlags::Truncated;
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    entry.flags                  = EntryFlags::None;
    entry.value.data.span.offset = UINT32_MAX;
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    store.finalize();
    EXPECT_EQ(serialize_iptc_iim(store, {}).status,
              IptcIimSerializeStatus::InvalidMetadata);
    constexpr std::array expected = { std::byte { 0x1c }, std::byte { 2 },
                                      std::byte { 5 },    std::byte { 0 },
                                      std::byte { 2 },    std::byte { 'o' },
                                      std::byte { 'k' } };
    expect_carriers(store, expected, 1U);
}

TEST(IptcIimSerializeTransfer, ExtendedLengthAndRawArrayRetainExactPayload)
{
    MetaStore store;
    std::vector<uint16_t> words(16384U, 0x1234U);
    Entry entry;
    entry.key   = make_iptc_dataset_key(9U, 255U);
    entry.value = make_u16_array(store.arena(), words);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    store.finalize();
    const std::vector<std::byte> bytes = canonical(store);
    ASSERT_EQ(bytes.size(), 32768U + 9U);
    EXPECT_EQ(bytes[3U], std::byte { 0x80 });
    EXPECT_EQ(bytes[4U], std::byte { 4 });
    EXPECT_EQ(bytes[7U], std::byte { 0x80 });
    EXPECT_EQ(std::memcmp(bytes.data() + 9U, words.data(), 32768U), 0);
    expect_carriers(store, bytes);
}

TEST(IptcIimSerializeTransfer, CopiedIimRequiresTheEntireDecodedSequence)
{
    // Charset, binary record version, and two occurrences of one unmapped
    // dataset. Use an extended length for the first occurrence.
    constexpr uint8_t bytes[] = { 0x1c, 1,    90, 0,   3,    0x1b, '%',
                                  'G',  0x1c, 2,  0,   0,    2,    0,
                                  4,    0x1c, 2,  221, 0x80, 1,    1,
                                  'a',  0x1c, 2,  221, 0,    1,    'b' };
    const auto original       = std::as_bytes(std::span(bytes));
    enum class Copy {
        Exact,
        Padded,
        Charset,
        Reordered,
        Short,
        Extra,
        Damaged,
        BadLength,
        Disabled
    };
    for (const auto variant :
         { Copy::Exact, Copy::Padded, Copy::Charset, Copy::Reordered,
           Copy::Short, Copy::Extra, Copy::Damaged, Copy::BadLength,
           Copy::Disabled }) {
        SCOPED_TRACE(static_cast<int>(variant));
        MetaStore store;
        auto decoded = decode_iptc_iim(original, store);
        ASSERT_EQ(decoded.status, IptcIimDecodeStatus::Ok);
        ASSERT_EQ(decoded.entries_decoded, 4U);
        std::vector<std::byte> resource(original.begin(), original.end());
        Entry irb;
        switch (variant) {
        case Copy::Padded: resource.resize(resource.size() + 3U); break;
        case Copy::Charset: resource[7] = std::byte { 'X' }; break;
        case Copy::Reordered: std::swap(resource[21], resource.back()); break;
        case Copy::Short: resource.resize(22U); break;
        case Copy::Extra: resource.push_back(std::byte { 0x1C }); break;
        case Copy::Damaged: irb.flags = EntryFlags::Truncated; break;
        case Copy::BadLength: resource[19] = std::byte { 5 }; break;
        case Copy::Exact:
        case Copy::Disabled: break;
        }
        irb.key   = make_photoshop_irb_key(0x0404U);
        irb.value = make_bytes(store.arena(), resource);
        ASSERT_NE(store.add_entry(irb), kInvalidEntryId);
        store.finalize();
        const bool matched = variant == Copy::Exact || variant == Copy::Padded;
        for (const auto target :
             { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff,
               TransferTargetFormat::Dng, TransferTargetFormat::Psd }) {
            SCOPED_TRACE(static_cast<int>(target));
            auto request               = iptc_request(target);
            request.include_xmp_app1   = true;
            request.include_iptc_app13 = variant != Copy::Disabled;
            request.loss_policy        = TransferLossPolicy::Preserve;
            PreparedTransferBundle bundle;
            auto result = prepare_metadata_for_target(store, request, &bundle);
            EXPECT_EQ(result.property_report.omitted, 4U);
            EXPECT_EQ(result.property_report.retained_elsewhere,
                      matched ? 4U : 0U);
            if (matched) {
                ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
                ASSERT_EQ(bundle.blocks.size(), 1U);
                const auto& block = bundle.blocks.front();
                ASSERT_EQ(block.kind, TransferBlockKind::IptcIim);
                const size_t offset = target == TransferTargetFormat::Jpeg ? 26U
                                                                           : 0U;
                ASSERT_GE(block.payload.size(), offset + resource.size());
                EXPECT_EQ(std::memcmp(block.payload.data() + offset,
                                      resource.data(), resource.size()),
                          0);
                request.loss_policy          = TransferLossPolicy::Strict;
                request.max_omission_details = 0U;
                result = prepare_metadata_for_target(store, request, &bundle);
                EXPECT_EQ(result.property_report.retained_elsewhere, 4U);
                EXPECT_TRUE(result.property_report.details.empty());
            }
            EXPECT_EQ(result.code, PrepareTransferCode::PropertyLoss)
                << result.message;
            EXPECT_TRUE(bundle.blocks.empty());
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        }
    }
}

TEST(IptcIimSerializeTransfer, PortableTextUsesOnlyItsOwnDeclaredCharset)
{
    using namespace std::string_view_literals;
    constexpr std::string_view marker      = "\x1c\x01\x5a\x00\x03\x1b%G"sv;
    constexpr std::string_view keyword     = "\x1c\x02\x19\x00\x03\xc3\xa9!"sv;
    constexpr std::string_view bad_keyword = "\x1c\x02\x19\x00\x02\xc3!"sv;
    enum class Charset { Utf8, Missing, Foreign, Repeated, InvalidText };
    for (const auto variant :
         { Charset::Utf8, Charset::Missing, Charset::Foreign, Charset::Repeated,
           Charset::InvalidText }) {
        SCOPED_TRACE(static_cast<int>(variant));
        MetaStore store;
        if (variant == Charset::Foreign) {
            ASSERT_EQ(
                decode_iptc_iim(std::as_bytes(std::span(marker)), store).status,
                IptcIimDecodeStatus::Ok);
        }
        std::string wire;
        if (variant != Charset::Foreign && variant != Charset::Missing)
            wire += marker;
        if (variant == Charset::Repeated)
            wire += marker;
        wire += variant == Charset::InvalidText ? bad_keyword : keyword;
        ASSERT_EQ(decode_iptc_iim(std::as_bytes(std::span(wire)), store).status,
                  IptcIimDecodeStatus::Ok);
        store.finalize();
        auto request             = iptc_request(TransferTargetFormat::Jpeg);
        request.include_xmp_app1 = true;
        request.loss_policy      = TransferLossPolicy::Preserve;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(store, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        const auto& report = result.property_report;
        EXPECT_EQ(report.retained_elsewhere, report.omitted);
        const auto& packet = bundle.generated_xmp_sidecar;
        if (variant == Charset::Utf8) {
            ASSERT_FALSE(packet.empty());
            const std::string_view xml(reinterpret_cast<const char*>(
                                           packet.data()),
                                       packet.size());
            EXPECT_NE(xml.find("<rdf:li>\xc3\xa9!</rdf:li>"),
                      std::string_view::npos);
            ASSERT_EQ(report.details.size(), 1U);
            EXPECT_EQ(report.details.front().key, "iptc/1/90");
            EXPECT_EQ(report.details.front().reason,
                      TransferOmissionReason::Unmapped);
        } else {
            EXPECT_TRUE(packet.empty());
            ASSERT_FALSE(report.details.empty());
            EXPECT_EQ(report.details.back().key, "iptc/2/25");
            EXPECT_EQ(report.details.back().reason,
                      TransferOmissionReason::Invalid);
        }
    }
}

TEST(IptcIimSerializeTransfer, EmptyPhotoshopSlotDoesNotRequestAReplacement)
{
    MetaStore store;
    Entry entry;
    entry.key   = make_photoshop_irb_key(0x0404U);
    entry.value = make_bytes(store.arena(), {});
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    entry.key   = make_exif_tag_key(store.arena(), "ifd0", 0x0131U);
    entry.value = make_text(store.arena(), "Editor", TextEncoding::Ascii);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    store.finalize();
    for (const TransferTargetFormat target :
         { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff }) {
        auto request              = iptc_request(target);
        request.include_exif_app1 = true;
        request.omit_gps          = true;
        PreparedTransferBundle bundle;
        const auto result = prepare_metadata_for_target(store, request,
                                                        &bundle);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        ASSERT_EQ(bundle.blocks.size(), 1U);
        EXPECT_EQ(bundle.blocks[0].kind, TransferBlockKind::Exif);
        EXPECT_FALSE(bundle.remove_existing_iptc);
    }
}

TEST(IptcIimSerializeTransfer,
     OversizeDirtyDatasetFailsWithoutUsingStaleCarrier)
{
    MetaStore store;
    Entry entry;
    entry.key                  = make_photoshop_irb_key(0x0404U);
    constexpr std::array stale = { std::byte { 0x1c }, std::byte { 2 },
                                   std::byte { 5 },    std::byte { 0 },
                                   std::byte { 1 },    std::byte { 'x' } };
    entry.value                = make_bytes(store.arena(), stale);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    const std::vector<std::byte> large(8U * 1024U * 1024U + 1U,
                                       std::byte { 'a' });
    entry.key   = make_iptc_dataset_key(2U, 120U);
    entry.value = make_bytes(store.arena(), large);
    entry.flags = EntryFlags::Dirty;
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    // A valid peer must not make an entire failed IPTC replacement look
    // successful or leave a partially prepared bundle available for edit.
    entry.key   = make_exif_tag_key(store.arena(), "ifd0", 0x0131U);
    entry.value = make_text(store.arena(), "Editor", TextEncoding::Ascii);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    store.finalize();
    EXPECT_EQ(serialize_iptc_iim(store, {}).status,
              IptcIimSerializeStatus::LimitExceeded);
    for (const TransferTargetFormat target :
         { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff }) {
        PreparedTransferBundle bundle;
        for (bool include_exif : { false, true }) {
            auto request              = iptc_request(target);
            request.include_exif_app1 = include_exif;
            const auto result = prepare_metadata_for_target(store, request,
                                                            &bundle);
            EXPECT_EQ(result.code, PrepareTransferCode::IptcPackFailed);
            EXPECT_NE(result.status, TransferStatus::Ok);
            EXPECT_GT(result.errors, 0U);
            EXPECT_TRUE(bundle.blocks.empty());
        }
    }
}

TEST(IptcIimSerializeTransfer,
     ExistingUnfinalizedAndOpaqueFallbackRemainSupported)
{
    MetaStore store;
    Entry entry;
    entry.key   = make_iptc_dataset_key(2U, 5U);
    entry.value = make_text(store.arena(), "ok", TextEncoding::Ascii);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    EXPECT_FALSE(store.is_finalized());
    EXPECT_EQ(serialize_iptc_iim(store, {}).status,
              IptcIimSerializeStatus::StoreNotFinalized);
    constexpr std::array expected = { std::byte { 0x1c }, std::byte { 2 },
                                      std::byte { 5 },    std::byte { 0 },
                                      std::byte { 2 },    std::byte { 'o' },
                                      std::byte { 'k' } };
    expect_carriers(store, expected);
    constexpr std::array opaque = { std::byte { 0x1c }, std::byte { 2 },
                                    std::byte { 5 },    std::byte { 0 },
                                    std::byte { 3 },    std::byte { 'o' },
                                    std::byte { 'l' },  std::byte { 'd' } };
    entry.key                   = make_photoshop_irb_key(0x0404U);
    entry.value                 = make_bytes(store.arena(), opaque);
    ASSERT_NE(store.add_entry(entry), kInvalidEntryId);
    store.finalize();
    expect_carriers(store, opaque);
    EXPECT_EQ(canonical(store),
              std::vector<std::byte>(expected.begin(), expected.end()));
}

}  // namespace openmeta
