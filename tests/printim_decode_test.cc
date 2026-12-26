// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exif_tiff_decode.h"
#include "openmeta/printim_decode.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static void append_bytes(std::vector<std::byte>* out, std::string_view s)
    {
        out->insert(out->end(), reinterpret_cast<const std::byte*>(s.data()),
                    reinterpret_cast<const std::byte*>(s.data() + s.size()));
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


    static void append_u16(std::vector<std::byte>* out, uint16_t v, bool le)
    {
        const std::byte low { static_cast<uint8_t>(v & 0xFF) };
        const std::byte high { static_cast<uint8_t>(v >> 8) };
        out->push_back(le ? low : high);
        out->push_back(le ? high : low);
    }


    static void append_u32(std::vector<std::byte>* out, uint32_t v, bool le)
    {
        const uint16_t low  = static_cast<uint16_t>(v & 0xFFFF);
        const uint16_t high = static_cast<uint16_t>(v >> 16);
        append_u16(out, le ? low : high, le);
        append_u16(out, le ? high : low, le);
    }


    // IFD0 holds PrintIM and then the pointer to an EXIF IFD with one ISO tag.
    static std::vector<std::byte> make_tiff_with_printim(bool tiff_le,
                                                         bool printim_le,
                                                         uint16_t entry_count,
                                                         uint32_t padding = 0U)
    {
        constexpr uint32_t kExifIfd = 8U + 2U + 2U * 12U + 4U;
        constexpr uint32_t kPrintIm = kExifIfd + 2U + 12U + 4U;
        const uint32_t bytes = 16U + uint32_t(entry_count) * 6U + padding;
        std::vector<std::byte> tiff;
        append_bytes(&tiff, tiff_le ? "II" : "MM");
        append_u16(&tiff, 42U, tiff_le);
        append_u32(&tiff, 8U, tiff_le);
        append_u16(&tiff, 2U, tiff_le);
        append_u16(&tiff, 0xC4A5U, tiff_le);
        append_u16(&tiff, 7U, tiff_le);
        append_u32(&tiff, bytes, tiff_le);
        append_u32(&tiff, kPrintIm, tiff_le);
        append_u16(&tiff, 0x8769U, tiff_le);
        append_u16(&tiff, 4U, tiff_le);
        append_u32(&tiff, 1U, tiff_le);
        append_u32(&tiff, kExifIfd, tiff_le);
        append_u32(&tiff, 0U, tiff_le);
        append_u16(&tiff, 1U, tiff_le);
        append_u16(&tiff, 0x8827U, tiff_le);
        append_u16(&tiff, 3U, tiff_le);
        append_u32(&tiff, 1U, tiff_le);
        append_u16(&tiff, 100U, tiff_le);
        append_u16(&tiff, 0U, tiff_le);
        append_u32(&tiff, 0U, tiff_le);
        append_bytes(&tiff, "PrintIM");
        tiff.push_back(std::byte { 0 });
        append_bytes(&tiff, "0300");
        append_u16(&tiff, 0U, printim_le);
        append_u16(&tiff, entry_count, printim_le);
        for (uint16_t i = 0U; i < entry_count; ++i) {
            append_u16(&tiff, static_cast<uint16_t>(i + 1U), printim_le);
            append_u32(&tiff, 0x01020300U + i, printim_le);
        }
        tiff.resize(tiff.size() + padding, std::byte { 0 });
        return tiff;
    }


    static MetaKeyView printim_key(std::string_view field)
    {
        MetaKeyView key;
        key.kind                     = MetaKeyKind::PrintImField;
        key.data.printim_field.field = field;
        return key;
    }


    static std::string_view arena_string(const ByteArena& arena,
                                         const MetaValue& v)
    {
        const std::span<const std::byte> bytes = arena.span(v.data.span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }


    struct CallbackState final {
        std::span<const std::byte> bytes;
    };


    static RandomAccessIoResult
    read_at(void* context, uint64_t offset,
            std::span<std::byte> destination) noexcept
    {
        const CallbackState* state = static_cast<const CallbackState*>(context);
        if (offset > state->bytes.size()
            || destination.size() > state->bytes.size() - offset) {
            return RandomAccessIoResult { RandomAccessIoCode::Ok, 0U };
        }
        std::memcpy(destination.data(),
                    state->bytes.data() + static_cast<size_t>(offset),
                    destination.size());
        return RandomAccessIoResult { RandomAccessIoCode::Ok,
                                      destination.size() };
    }


    static bool has_iso(const MetaStore& store)
    {
        MetaKeyView key;
        key.kind              = MetaKeyKind::ExifTag;
        key.data.exif_tag.ifd = "exififd";
        key.data.exif_tag.tag = 0x8827U;
        return store.find_all(key).size() == 1U;
    }


    static ExifDecodeResult decode(std::span<const std::byte> tiff,
                                   MetaStore& store, bool callback,
                                   const ExifDecodeOptions& options)
    {
        if (!callback) {
            return decode_exif_tiff(tiff, store, {}, options);
        }
        CallbackState state { tiff };
        std::array<std::byte, 64> window {};
        std::array<std::byte, 4096> value {};
        ExifRandomAccessScratch scratch;
        scratch.read_window                       = window;
        scratch.value                             = value;
        scratch.window_options.minimum_read_bytes = window.size();
        const RandomAccessSource source
            = make_callback_random_access_source(tiff.size(), &state, read_at);
        return decode_exif_tiff_random_access(make_random_access_source_range(
                                                  source),
                                              store, {}, scratch, options)
            .decode;
    }

}  // namespace

TEST(PrintImDecode, DecodesPrintImTagIntoFields)
{
    // Minimal TIFF with a single PrintIM tag (0xC4A5) in IFD0.
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);

    // IFD0 at offset 8: 1 entry.
    append_u16le(&tiff, 1);

    // PrintIM tag: UNDEFINED bytes at offset payload_off.
    const uint32_t payload_off = 26;
    const uint16_t entry_count = 2;
    const uint32_t payload_len = 16 + static_cast<uint32_t>(entry_count) * 6;

    append_u16le(&tiff, 0xC4A5);
    append_u16le(&tiff, 7);
    append_u32le(&tiff, payload_len);
    append_u32le(&tiff, payload_off);

    append_u32le(&tiff, 0);  // next IFD

    ASSERT_EQ(tiff.size(), payload_off);

    // PrintIM payload:
    // "PrintIM\0" + "0300" + reserved(u16=0) + count(u16) + entries(tag,value)
    append_bytes(&tiff, "PrintIM");
    tiff.push_back(std::byte { 0 });
    append_bytes(&tiff, "0300");
    append_u16le(&tiff, 0);
    append_u16le(&tiff, entry_count);
    append_u16le(&tiff, 0x0001);
    append_u32le(&tiff, 0x00160016);
    append_u16le(&tiff, 0x0002);
    append_u32le(&tiff, 0x00000001);

    ASSERT_EQ(tiff.size(), payload_off + payload_len);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_printim = true;

    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const std::span<const EntryId> version_ids = store.find_all(
        printim_key("version"));
    ASSERT_EQ(version_ids.size(), 1U);
    const Entry& version = store.entry(version_ids[0]);
    EXPECT_EQ(version.value.kind, MetaValueKind::Text);
    EXPECT_EQ(arena_string(store.arena(), version.value), "0300");

    const std::span<const EntryId> id1 = store.find_all(printim_key("0x0001"));
    ASSERT_EQ(id1.size(), 1U);
    const Entry& e1 = store.entry(id1[0]);
    EXPECT_EQ(e1.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e1.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e1.value.data.u64, 0x00160016U);

    CallbackState callback { tiff };
    const RandomAccessSource source
        = make_callback_random_access_source(tiff.size(), &callback, read_at);
    std::array<std::byte, 20> read_window {};
    std::array<std::byte, 64> value_scratch {};
    ExifRandomAccessScratch scratch;
    scratch.read_window                       = read_window;
    scratch.value                             = value_scratch;
    scratch.window_options.minimum_read_bytes = read_window.size();
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_exif_tiff_random_access(make_random_access_source_range(source),
                                         callback_store, {}, scratch, options);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);
    callback_store.finalize();
    const std::span<const EntryId> callback_ids = callback_store.find_all(
        printim_key("0x0001"));
    ASSERT_EQ(callback_ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(callback_ids[0]).value.data.u64,
              0x00160016U);
}


TEST(PrintImDecode, SharesParentEntryBudget)
{
    std::vector<std::byte> tiff;
    append_bytes(&tiff, "II");
    append_u16le(&tiff, 42);
    append_u32le(&tiff, 8);
    append_u16le(&tiff, 1);

    const uint32_t payload_off = 26;
    const uint16_t entry_count = 3;
    const uint32_t payload_len = 16 + static_cast<uint32_t>(entry_count) * 6;
    append_u16le(&tiff, 0xC4A5);
    append_u16le(&tiff, 7);
    append_u32le(&tiff, payload_len);
    append_u32le(&tiff, payload_off);
    append_u32le(&tiff, 0);

    append_bytes(&tiff, "PrintIM");
    tiff.push_back(std::byte { 0 });
    append_bytes(&tiff, "0300");
    append_u16le(&tiff, 0);
    append_u16le(&tiff, entry_count);
    for (uint16_t i = 0; i < entry_count; ++i) {
        append_u16le(&tiff, static_cast<uint16_t>(i + 1U));
        append_u32le(&tiff, i + 10U);
    }

    ExifDecodeOptions options;
    options.decode_printim             = true;
    options.limits.max_total_entries   = 2U;
    options.limits.max_entries_per_ifd = 8U;
    MetaStore store;
    const ExifDecodeResult result = decode_exif_tiff(tiff, store, {}, options);

    EXPECT_EQ(result.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(store.entries().size(), 2U);
    EXPECT_TRUE(store.resource_limit_exceeded());
}


TEST(PrintImDecode, ReadsEntriesInTheByteOrderThatFitsTheBlock)
{
    // Pentax and Ricoh cameras write 33 entries in big-endian order. Read as
    // little-endian, that count is 8448.
    for (const bool tiff_le : { false, true }) {
        for (const bool printim_le : { false, true }) {
            for (const bool callback : { false, true }) {
                SCOPED_TRACE(testing::Message()
                             << tiff_le << printim_le << callback);
                const std::vector<std::byte> tiff
                    = make_tiff_with_printim(tiff_le, printim_le, 33U, 8U);
                MetaStore store;
                const ExifDecodeResult result = decode(tiff, store, callback,
                                                       {});
                EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
                EXPECT_EQ(result.limit_reason, ExifLimitReason::None);
                store.finalize();
                EXPECT_TRUE(has_iso(store));
                for (const uint32_t i : { 0U, 32U }) {
                    char field[8];
                    std::snprintf(field, sizeof(field), "0x%04X",
                                  static_cast<unsigned>(i + 1U));
                    const std::span<const EntryId> ids = store.find_all(
                        printim_key(field));
                    ASSERT_EQ(ids.size(), 1U);
                    EXPECT_EQ(store.entry(ids[0]).value.data.u64,
                              0x01020300U + i);
                }
            }
        }
    }
}


TEST(PrintImDecode, CountOutsideTheBlockIsMalformedInBothByteOrders)
{
    std::vector<std::byte> block;
    append_bytes(&block, "PrintIM");
    block.push_back(std::byte { 0 });
    append_bytes(&block, "0300");
    append_u16le(&block, 0U);
    append_u16le(&block, 0x0202U);
    append_u16le(&block, 1U);
    append_u32le(&block, 2U);

    MetaStore store;
    EXPECT_EQ(decode_printim(block, store, PrintImDecodeLimits {}).status,
              PrintImDecodeStatus::Malformed);
    EXPECT_TRUE(store.entries().empty());
}


TEST(PrintImDecode, OversizedBlockDoesNotEndTheRead)
{
    const std::vector<std::byte> tiff = make_tiff_with_printim(true, true, 9U);
    ExifDecodeOptions options;
    options.limits.max_entries_per_ifd = 8U;
    for (const bool callback : { false, true }) {
        SCOPED_TRACE(callback ? "callback" : "memory");
        MetaStore store;
        const ExifDecodeResult result = decode(tiff, store, callback, options);
        EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
        EXPECT_EQ(result.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
        EXPECT_EQ(result.limit_ifd_offset, 8U);
        EXPECT_EQ(result.limit_tag, 0xC4A5U);
        store.finalize();
        EXPECT_TRUE(store.find_all(printim_key("version")).empty());
        EXPECT_TRUE(has_iso(store));
    }
}

}  // namespace openmeta
