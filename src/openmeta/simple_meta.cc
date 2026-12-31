// SPDX-License-Identifier: Apache-2.0

#include "openmeta/simple_meta.h"

#include "bmff_fields_decode_internal.h"
#include "crw_ciff_decode_internal.h"
#include "decode_budget_internal.h"
#include "exif_tiff_decode_internal.h"
#include "mrw_decode_internal.h"
#include "raf_decode_internal.h"
#include "signature_search_internal.h"
#include "x3f_decode_internal.h"
#include "xmp_packet_read_internal.h"
#include "xmp_probe_internal.h"

#include "jpeg_xmp_read_internal.h"

#include "openmeta/exr_decode.h"
#include "openmeta/icc_decode.h"
#include "openmeta/iptc_iim_decode.h"
#include "openmeta/photoshop_irb_decode.h"
#include "openmeta/xmp_decode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>

namespace openmeta {
namespace {

    static uint8_t u8(std::byte b) noexcept { return static_cast<uint8_t>(b); }


    static void merge_payload_result(PayloadResult* out,
                                     const PayloadResult& in) noexcept
    {
        if (in.status == PayloadStatus::Ok) {
            return;
        }
        if (in.needed > out->needed) {
            out->needed = in.needed;
        }

        // Prefer actionable outcomes:
        // LimitExceeded > OutputTruncated > Unsupported > Malformed.
        if (out->status == PayloadStatus::LimitExceeded) {
            return;
        }
        if (in.status == PayloadStatus::LimitExceeded) {
            out->status = in.status;
            return;
        }
        if (out->status == PayloadStatus::OutputTruncated) {
            return;
        }
        if (in.status == PayloadStatus::OutputTruncated) {
            out->status = in.status;
            return;
        }
        if (out->status == PayloadStatus::Unsupported) {
            return;
        }
        if (in.status == PayloadStatus::Unsupported) {
            out->status = in.status;
            return;
        }
        if (out->status == PayloadStatus::Malformed) {
            return;
        }
        if (in.status == PayloadStatus::Malformed) {
            out->status = in.status;
            return;
        }
    }


    static bool read_u32be(std::span<const std::byte> bytes, uint64_t offset,
                           uint32_t* out) noexcept
    {
        if (!out || offset + 4 > bytes.size()) {
            return false;
        }
        uint32_t v = 0;
        v |= static_cast<uint32_t>(u8(bytes[offset + 0])) << 24;
        v |= static_cast<uint32_t>(u8(bytes[offset + 1])) << 16;
        v |= static_cast<uint32_t>(u8(bytes[offset + 2])) << 8;
        v |= static_cast<uint32_t>(u8(bytes[offset + 3])) << 0;
        *out = v;
        return true;
    }

    static bool read_u64be(std::span<const std::byte> bytes, uint64_t offset,
                           uint64_t* out) noexcept
    {
        if (!out || offset > static_cast<uint64_t>(bytes.size())
            || static_cast<uint64_t>(bytes.size()) - offset < 8U) {
            return false;
        }
        const size_t pos = static_cast<size_t>(offset);
        uint64_t value   = 0U;
        for (size_t i = 0U; i < 8U; ++i) {
            value = (value << 8U) | static_cast<uint64_t>(u8(bytes[pos + i]));
        }
        *out = value;
        return true;
    }

    static bool has_nul(std::span<const std::byte> bytes) noexcept
    {
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (bytes[i] == std::byte { 0 }) {
                return true;
            }
        }
        return false;
    }

    static bool bytes_ascii(std::span<const std::byte> bytes) noexcept
    {
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (u8(bytes[i]) > 0x7FU) {
                return false;
            }
        }
        return true;
    }

    static bool bytes_valid_utf8(std::span<const std::byte> bytes) noexcept
    {
        size_t i = 0;
        while (i < bytes.size()) {
            const uint8_t c0 = u8(bytes[i]);
            if ((c0 & 0x80U) == 0U) {
                i += 1U;
                continue;
            }

            uint32_t needed = 0;
            uint32_t min_cp = 0;
            uint32_t cp     = 0;

            if ((c0 & 0xE0U) == 0xC0U) {
                needed = 1U;
                min_cp = 0x80U;
                cp     = c0 & 0x1FU;
            } else if ((c0 & 0xF0U) == 0xE0U) {
                needed = 2U;
                min_cp = 0x800U;
                cp     = c0 & 0x0FU;
            } else if ((c0 & 0xF8U) == 0xF0U) {
                needed = 3U;
                min_cp = 0x10000U;
                cp     = c0 & 0x07U;
            } else {
                return false;
            }

            if (i + needed >= bytes.size()) {
                return false;
            }
            for (uint32_t j = 0; j < needed; ++j) {
                const uint8_t cx = u8(bytes[i + 1U + j]);
                if ((cx & 0xC0U) != 0x80U) {
                    return false;
                }
                cp = (cp << 6) | static_cast<uint32_t>(cx & 0x3FU);
            }

            if (cp < min_cp || cp > 0x10FFFFU) {
                return false;
            }
            if (cp >= 0xD800U && cp <= 0xDFFFU) {
                return false;
            }
            i += 1U + needed;
        }
        return true;
    }

    static bool comment_emit_entry(MetaStore& store,
                                   std::span<const std::byte> bytes) noexcept
    {
        const BlockId block_id = store.add_block(BlockInfo {});
        if (block_id == kInvalidBlockId) {
            return false;
        }

        Entry entry;
        entry.key                     = make_comment_key();
        entry.origin.block            = block_id;
        entry.origin.order_in_block   = 0U;
        entry.origin.wire_type.family = WireFamily::Other;

        const std::string_view text(reinterpret_cast<const char*>(bytes.data()),
                                    bytes.size());
        if (!has_nul(bytes) && bytes_ascii(bytes)) {
            entry.value = make_text(store.arena(), text, TextEncoding::Ascii);
        } else if (!has_nul(bytes) && bytes_valid_utf8(bytes)) {
            entry.value = make_text(store.arena(), text, TextEncoding::Utf8);
        } else {
            entry.value = make_bytes(store.arena(), bytes);
        }

        return store.add_entry(entry) != kInvalidEntryId;
    }

    static bool decode_comment_block(std::span<const std::byte> block_bytes,
                                     const ContainerBlockRef& block,
                                     MetaStore& store) noexcept
    {
        if (block.kind != ContainerBlockKind::Comment) {
            return false;
        }
        return comment_emit_entry(store, block_bytes);
    }

    static bool decode_cr3_compressor_version(std::span<const std::byte> bytes,
                                              MetaStore& store) noexcept
    {
        static constexpr std::string_view kPrefix = "CanonCR3_";
        if (bytes.size() <= kPrefix.size() || bytes.size() > 256U) {
            return false;
        }
        size_t length = bytes.size();
        while (length > 0U && bytes[length - 1U] == std::byte { 0 }) {
            --length;
        }
        if (length <= kPrefix.size()
            || std::memcmp(bytes.data(), kPrefix.data(), kPrefix.size()) != 0) {
            return false;
        }
        for (size_t i = 0U; i < length; ++i) {
            if (u8(bytes[i]) < 0x20U || u8(bytes[i]) > 0x7eU) {
                return false;
            }
        }
        const BlockId block = store.add_block(BlockInfo {});
        if (block == kInvalidBlockId) {
            return false;
        }
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()),
                                    length);
        Entry entry;
        entry.key   = make_bmff_field_key(store.arena(),
                                          "cr3.compressor_version");
        entry.value = make_text(store.arena(), text, TextEncoding::Ascii);
        entry.origin.block      = block;
        entry.origin.wire_type  = WireType { WireFamily::Other, 0U };
        entry.origin.wire_count = static_cast<uint32_t>(bytes.size());
        entry.flags             = EntryFlags::Derived;
        return store.add_entry(entry) != kInvalidEntryId;
    }

    struct Cr3CtboRow final {
        uint32_t id       = 0U;
        uint64_t offset   = 0U;
        uint64_t box_size = 0U;
    };

    static bool
    cr3_ctbo_target_matches(const RandomAccessSourceRange& source,
                            const Cr3CtboRow& row, RandomAccessReadState* input,
                            const RandomAccessReadLimits& limits) noexcept
    {
        const uint64_t file_size = source.size;
        if (row.offset > file_size || row.box_size > file_size - row.offset
            || row.box_size < 8U) {
            return false;
        }

        std::array<std::byte, 32U> header {};
        if (random_access_read_exact(source, row.offset,
                                     std::span<std::byte>(header).first(8U),
                                     input, limits)
            != RandomAccessReadCode::Ok) {
            return false;
        }
        uint32_t declared_size32 = 0U;
        uint32_t box_type        = 0U;
        (void)read_u32be(header, 0U, &declared_size32);
        (void)read_u32be(header, 4U, &box_type);
        uint64_t declared_size = declared_size32;
        uint64_t header_size   = 8U;
        if (declared_size32 == 0U) {
            return false;
        } else if (declared_size32 == 1U) {
            header_size = 16U;
            if (row.box_size < header_size
                || random_access_read_exact(
                       source, row.offset + 8U,
                       std::span<std::byte>(header).subspan(8U, 8U), input,
                       limits)
                       != RandomAccessReadCode::Ok
                || !read_u64be(header, 8U, &declared_size)) {
                return false;
            }
        }
        if (declared_size != row.box_size || declared_size < header_size) {
            return false;
        }

        if (row.id == 3U) {
            return box_type == fourcc('m', 'd', 'a', 't');
        }
        if (box_type != fourcc('u', 'u', 'i', 'd')
            || declared_size - header_size < 16U) {
            return false;
        }

        static constexpr std::array<std::byte, 16U> kXmpUuid = {
            std::byte { 0xBE }, std::byte { 0x7A }, std::byte { 0xCF },
            std::byte { 0xCB }, std::byte { 0x97 }, std::byte { 0xA9 },
            std::byte { 0x42 }, std::byte { 0xE8 }, std::byte { 0x9C },
            std::byte { 0x71 }, std::byte { 0x99 }, std::byte { 0x94 },
            std::byte { 0x91 }, std::byte { 0xE3 }, std::byte { 0xAF },
            std::byte { 0xAC },
        };
        static constexpr std::array<std::byte, 16U> kPreviewUuid = {
            std::byte { 0xEA }, std::byte { 0xF4 }, std::byte { 0x2B },
            std::byte { 0x5E }, std::byte { 0x1C }, std::byte { 0x98 },
            std::byte { 0x4B }, std::byte { 0x88 }, std::byte { 0xB9 },
            std::byte { 0xFB }, std::byte { 0xB7 }, std::byte { 0xDC },
            std::byte { 0x40 }, std::byte { 0x6E }, std::byte { 0x4D },
            std::byte { 0x16 },
        };
        const std::array<std::byte, 16U>* expected_uuid = row.id == 1U
                                                              ? &kXmpUuid
                                                              : &kPreviewUuid;
        if (random_access_read_exact(source, row.offset + header_size,
                                     std::span<std::byte>(header).subspan(
                                         static_cast<size_t>(header_size), 16U),
                                     input, limits)
            != RandomAccessReadCode::Ok) {
            return false;
        }
        const size_t uuid_offset = static_cast<size_t>(header_size);
        for (size_t i = 0U; i < expected_uuid->size(); ++i) {
            if (header[uuid_offset + i] != (*expected_uuid)[i]) {
                return false;
            }
        }
        return true;
    }

    static bool add_cr3_ctbo_value(MetaStore& store, BlockId block,
                                   uint32_t order, std::string_view field,
                                   uint64_t value) noexcept
    {
        Entry entry;
        entry.key                   = make_bmff_field_key(store.arena(), field);
        entry.value                 = make_u64(value);
        entry.origin.block          = block;
        entry.origin.order_in_block = order;
        entry.origin.wire_type      = WireType { WireFamily::Other, 0U };
        entry.origin.wire_count     = 8U;
        entry.flags                 = EntryFlags::Derived;
        return store.add_entry(entry) != kInvalidEntryId;
    }

    static bool decode_cr3_cmp1(std::span<const std::byte> payload,
                                const ContainerBlockRef& source_block,
                                MetaStore& store) noexcept
    {
        static constexpr std::array<std::byte, 8U> kPayloadPrefix = {
            std::byte { 0xff }, std::byte { 0x00 }, std::byte { 0x00 },
            std::byte { 0x30 }, std::byte { 0x01 }, std::byte { 0x00 },
            std::byte { 0x00 }, std::byte { 0x00 },
        };
        if (payload.size() != 52U || source_block.outer_size != 60U
            || source_block.data_size != 52U
            || source_block.aux_u32 != 0x00010001U) {
            return false;
        }
        for (size_t i = 0U; i < kPayloadPrefix.size(); ++i) {
            if (payload[i] != kPayloadPrefix[i]) {
                return false;
            }
        }

        uint32_t width  = 0U;
        uint32_t height = 0U;
        if (!read_u32be(payload, 16U, &width)
            || !read_u32be(payload, 20U, &height) || width == 0U
            || height == 0U) {
            return false;
        }

        BlockInfo info;
        info.format         = static_cast<uint32_t>(source_block.format);
        info.container      = static_cast<uint32_t>(source_block.kind);
        info.id             = source_block.id;
        const BlockId block = store.add_block(info);
        if (block == kInvalidBlockId) {
            return false;
        }

        Entry width_entry;
        width_entry.key = make_bmff_field_key(store.arena(), "cr3.cmp1.width");
        width_entry.value                 = make_u32(width);
        width_entry.origin.block          = block;
        width_entry.origin.order_in_block = 0U;
        width_entry.origin.wire_type      = WireType { WireFamily::Other, 0U };
        width_entry.origin.wire_count     = 4U;
        width_entry.flags                 = EntryFlags::Derived;
        if (store.add_entry(width_entry) == kInvalidEntryId) {
            return false;
        }

        Entry height_entry;
        height_entry.key                   = make_bmff_field_key(store.arena(),
                                                                 "cr3.cmp1.height");
        height_entry.value                 = make_u32(height);
        height_entry.origin.block          = block;
        height_entry.origin.order_in_block = 1U;
        height_entry.origin.wire_type      = WireType { WireFamily::Other, 0U };
        height_entry.origin.wire_count     = 4U;
        height_entry.flags                 = EntryFlags::Derived;
        if (store.add_entry(height_entry) == kInvalidEntryId) {
            return false;
        }

        Entry offset_entry;
        offset_entry.key          = make_bmff_field_key(store.arena(),
                                                        "cr3.cmp1.offset");
        offset_entry.value        = make_u64(source_block.outer_offset);
        offset_entry.origin.block = block;
        offset_entry.origin.order_in_block = 2U;
        offset_entry.origin.wire_type      = WireType { WireFamily::Other, 0U };
        offset_entry.origin.wire_count     = 8U;
        offset_entry.flags                 = EntryFlags::Derived;
        return store.add_entry(offset_entry) != kInvalidEntryId;
    }

    static bool decode_cr3_ctbo(const RandomAccessSourceRange& source,
                                std::span<const std::byte> payload,
                                MetaStore& store, RandomAccessReadState* input,
                                const RandomAccessReadLimits& limits) noexcept
    {
        static constexpr uint32_t kMaxRows = 64U;
        if (payload.size() < 4U) {
            return false;
        }
        uint32_t row_count = 0U;
        if (!read_u32be(payload, 0U, &row_count) || row_count == 0U
            || row_count > kMaxRows
            || static_cast<uint64_t>(payload.size() - 4U)
                   != static_cast<uint64_t>(row_count) * 20U) {
            return false;
        }

        std::array<Cr3CtboRow, kMaxRows> rows {};
        std::array<bool, 3U> seen_known_ids {};
        bool has_semantic_rows = false;
        for (uint32_t i = 0U; i < row_count; ++i) {
            const uint64_t row_offset = 4U + static_cast<uint64_t>(i) * 20U;
            Cr3CtboRow& row           = rows[i];
            if (!read_u32be(payload, row_offset, &row.id)
                || !read_u64be(payload, row_offset + 4U, &row.offset)
                || !read_u64be(payload, row_offset + 12U, &row.box_size)) {
                return false;
            }
            if (row.id >= 1U && row.id <= 3U) {
                const size_t known_slot = static_cast<size_t>(row.id - 1U);
                if (seen_known_ids[known_slot]) {
                    return false;
                }
                seen_known_ids[known_slot] = true;
                if (row.box_size != 0U) {
                    if (!cr3_ctbo_target_matches(source, row, input, limits)) {
                        return false;
                    }
                    has_semantic_rows = true;
                }
            }
        }

        if (!has_semantic_rows) {
            return true;
        }

        const BlockId output_block = store.add_block(BlockInfo {});
        if (output_block == kInvalidBlockId) {
            return false;
        }
        for (uint32_t i = 0U; i < row_count; ++i) {
            const Cr3CtboRow& row = rows[i];
            if (row.box_size == 0U) {
                continue;
            }
            const char* offset_field = nullptr;
            const char* size_field   = nullptr;
            switch (row.id) {
            case 1U:
                offset_field = "cr3.ctbo.xmp.offset";
                size_field   = "cr3.ctbo.xmp.size";
                break;
            case 2U:
                offset_field = "cr3.ctbo.preview.offset";
                size_field   = "cr3.ctbo.preview.size";
                break;
            case 3U:
                offset_field = "cr3.ctbo.media.offset";
                size_field   = "cr3.ctbo.media.size";
                break;
            default: continue;
            }
            if (!add_cr3_ctbo_value(store, output_block, i * 2U, offset_field,
                                    row.offset)
                || !add_cr3_ctbo_value(store, output_block, i * 2U + 1U,
                                       size_field, row.box_size)) {
                return false;
            }
        }
        return true;
    }

    static std::string_view
    make_string_view(std::span<const std::byte> bytes) noexcept
    {
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static bool
    png_text_emit_entry(MetaStore& store, BlockId block, uint32_t* io_order,
                        std::string_view keyword, std::string_view field,
                        std::string_view text, TextEncoding encoding) noexcept
    {
        if (!io_order) {
            return false;
        }
        Entry entry;
        entry.key          = make_png_text_key(store.arena(), keyword, field);
        entry.value        = make_text(store.arena(), text, encoding);
        entry.origin.block = block;
        entry.origin.order_in_block   = *io_order;
        entry.origin.wire_type.family = WireFamily::Other;
        if (store.add_entry(entry) == kInvalidEntryId) {
            return false;
        }
        *io_order += 1U;
        return true;
    }

    static bool decode_png_text_block(std::span<const std::byte> file_bytes,
                                      const ContainerBlockRef& block,
                                      std::span<const std::byte> block_bytes,
                                      bool payload_decompressed,
                                      MetaStore& store) noexcept
    {
        if (block.format != ContainerFormat::Png
            || block.kind != ContainerBlockKind::Text) {
            return false;
        }
        if (block.outer_offset > file_bytes.size()
            || block.outer_size > file_bytes.size() - block.outer_offset
            || block.outer_size < 12U) {
            return false;
        }

        const std::span<const std::byte> outer
            = file_bytes.subspan(static_cast<size_t>(block.outer_offset),
                                 static_cast<size_t>(block.outer_size));
        uint32_t data_size = 0;
        uint32_t type      = 0;
        if (!read_u32be(outer, 0, &data_size) || !read_u32be(outer, 4, &type)) {
            return false;
        }
        if (static_cast<uint64_t>(data_size) + 12U != block.outer_size) {
            return false;
        }

        const std::span<const std::byte> data
            = outer.subspan(8, static_cast<size_t>(data_size));
        if (type == fourcc('t', 'E', 'X', 't')) {
            size_t keyword_end = 0;
            while (keyword_end < data.size() && u8(data[keyword_end]) != 0U) {
                keyword_end += 1U;
            }
            if (keyword_end >= data.size()) {
                return false;
            }
            const std::string_view keyword = make_string_view(
                data.subspan(0, keyword_end));
            const std::string_view text = make_string_view(
                data.subspan(keyword_end + 1));
            const BlockId block_id = store.add_block(BlockInfo {});
            if (block_id == kInvalidBlockId) {
                return false;
            }
            uint32_t order = 0;
            return png_text_emit_entry(store, block_id, &order, keyword, "text",
                                       text, TextEncoding::Unknown);
        }

        if (type == fourcc('z', 'T', 'X', 't')) {
            if (!payload_decompressed) {
                return false;
            }
            size_t keyword_end = 0;
            while (keyword_end < data.size() && u8(data[keyword_end]) != 0U) {
                keyword_end += 1U;
            }
            if (keyword_end + 2U > data.size()) {
                return false;
            }
            const std::string_view keyword = make_string_view(
                data.subspan(0, keyword_end));
            const std::string_view text = make_string_view(block_bytes);
            const BlockId block_id      = store.add_block(BlockInfo {});
            if (block_id == kInvalidBlockId) {
                return false;
            }
            uint32_t order = 0;
            return png_text_emit_entry(store, block_id, &order, keyword, "text",
                                       text, TextEncoding::Unknown);
        }

        if (type == fourcc('i', 'T', 'X', 't')) {
            size_t p = 0;
            while (p < data.size() && u8(data[p]) != 0U) {
                p += 1U;
            }
            if (p + 3U > data.size()) {
                return false;
            }

            const std::string_view keyword = make_string_view(
                data.subspan(0, p));
            const bool compressed = (u8(data[p + 1]) != 0U);
            if (compressed && !payload_decompressed) {
                return false;
            }

            size_t lang = p + 3U;
            while (lang < data.size() && u8(data[lang]) != 0U) {
                lang += 1U;
            }
            if (lang >= data.size()) {
                return false;
            }

            const size_t translated_start = lang + 1U;
            size_t translated_end         = translated_start;
            while (translated_end < data.size()
                   && u8(data[translated_end]) != 0U) {
                translated_end += 1U;
            }
            if (translated_end >= data.size()) {
                return false;
            }

            const std::string_view language = make_string_view(
                data.subspan(p + 3U, lang - (p + 3U)));
            const std::string_view translated = make_string_view(
                data.subspan(translated_start,
                             translated_end - translated_start));
            const std::string_view text = make_string_view(block_bytes);
            const BlockId block_id      = store.add_block(BlockInfo {});
            if (block_id == kInvalidBlockId) {
                return false;
            }
            uint32_t order = 0;

            bool ok = true;
            if (!language.empty()) {
                ok = png_text_emit_entry(store, block_id, &order, keyword,
                                         "language", language,
                                         TextEncoding::Ascii)
                     && ok;
            }
            if (!translated.empty()) {
                ok = png_text_emit_entry(store, block_id, &order, keyword,
                                         "translated_keyword", translated,
                                         TextEncoding::Utf8)
                     && ok;
            }
            ok = png_text_emit_entry(store, block_id, &order, keyword, "text",
                                     text, TextEncoding::Utf8)
                 && ok;
            return ok;
        }

        return false;
    }

    static bool read_u16le(std::span<const std::byte> bytes, uint64_t offset,
                           uint16_t* out) noexcept
    {
        if (!out || offset + 2 > bytes.size()) {
            return false;
        }
        const uint16_t b0 = static_cast<uint16_t>(u8(bytes[offset + 0]));
        const uint16_t b1 = static_cast<uint16_t>(u8(bytes[offset + 1]));
        const uint16_t v  = static_cast<uint16_t>(b0 | (b1 << 8));
        *out              = v;
        return true;
    }

    static bool read_u32le(std::span<const std::byte> bytes, uint64_t offset,
                           uint32_t* out) noexcept
    {
        if (!out || offset + 4 > bytes.size()) {
            return false;
        }
        uint32_t v = 0;
        v |= static_cast<uint32_t>(u8(bytes[offset + 0])) << 0;
        v |= static_cast<uint32_t>(u8(bytes[offset + 1])) << 8;
        v |= static_cast<uint32_t>(u8(bytes[offset + 2])) << 16;
        v |= static_cast<uint32_t>(u8(bytes[offset + 3])) << 24;
        *out = v;
        return true;
    }

    static uint32_t f32_bits_from_float(float v) noexcept
    {
        uint32_t bits = 0;
        static_assert(sizeof(bits) == sizeof(v));
        std::memcpy(&bits, &v, sizeof(bits));
        return bits;
    }

    static float f32_from_bits(uint32_t bits) noexcept
    {
        float v = 0.0f;
        static_assert(sizeof(bits) == sizeof(v));
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }

    static bool float_plausible(float v, float lo, float hi) noexcept
    {
        return std::isfinite(v) && v >= lo && v <= hi;
    }

    static uint64_t find_magic_u32be(std::span<const std::byte> bytes,
                                     uint32_t magic) noexcept
    {
        if (bytes.size() < 4) {
            return UINT64_MAX;
        }
        for (uint64_t i = 0; i + 4U <= bytes.size(); ++i) {
            uint32_t v = 0;
            if (read_u32be(bytes, i, &v) && v == magic) {
                return i;
            }
        }
        return UINT64_MAX;
    }

    static bool parse_dji_thermal_params(std::span<const std::byte> app4,
                                         MetaStore& store,
                                         const ExifDecodeLimits& limits,
                                         ExifDecodeResult* status_out) noexcept
    {
        // ExifTool reference tables:
        // - ThermalParams:  magic 0xaa551206, u16 values at offsets 0x44..0x4c
        // - ThermalParams2: float values (ambient/dist/emiss/rh/refl) + IDString
        // - ThermalParams3: magic 0xaa553800, u16 values at offsets 0x04..0x0a
        //
        // Real files often store these blocks at offset 32 within APP4.

        bool any = false;

        // 1) ThermalParams3 (magic AA 55 38 00).
        const uint64_t m3 = find_magic_u32be(app4, 0xAA553800U);
        if (m3 != UINT64_MAX && m3 + 0x0cU <= app4.size()) {
            uint16_t rh_raw = 0;
            uint16_t od_raw = 0;
            uint16_t em_raw = 0;
            uint16_t rt_raw = 0;
            if (read_u16le(app4, m3 + 0x04U, &rh_raw)
                && read_u16le(app4, m3 + 0x06U, &od_raw)
                && read_u16le(app4, m3 + 0x08U, &em_raw)
                && read_u16le(app4, m3 + 0x0aU, &rt_raw)) {
                const float od = float(od_raw) / 10.0f;
                const float em = float(em_raw) / 100.0f;
                const float rt = float(rt_raw) / 10.0f;

                char scratch[64];
                const std::string_view ifd_name
                    = exif_internal::make_mk_subtable_ifd_token(
                        "mk_dji", "thermalparams3", 0,
                        std::span<char>(scratch));
                if (!ifd_name.empty()) {
                    const uint16_t tags_out[4] = { 0x0004, 0x0006, 0x0008,
                                                   0x000a };
                    const MetaValue vals_out[4]
                        = { make_u16(rh_raw),
                            make_f32_bits(f32_bits_from_float(od)),
                            make_f32_bits(f32_bits_from_float(em)),
                            make_f32_bits(f32_bits_from_float(rt)) };
                    exif_internal::emit_bin_dir_entries(
                        ifd_name, store, std::span<const uint16_t>(tags_out, 4),
                        std::span<const MetaValue>(vals_out, 4), limits,
                        status_out);
                    any = true;
                }
            }
        }

        // 2) ThermalParams (magic AA 55 12 06).
        const uint64_t m1 = find_magic_u32be(app4, 0xAA551206U);
        if (m1 != UINT64_MAX && m1 + 0x4eU <= app4.size()) {
            uint16_t od = 0;
            uint16_t rh = 0;
            uint16_t em = 0;
            uint16_t rf = 0;
            uint16_t at = 0;
            if (read_u16le(app4, m1 + 0x44U, &od)
                && read_u16le(app4, m1 + 0x46U, &rh)
                && read_u16le(app4, m1 + 0x48U, &em)
                && read_u16le(app4, m1 + 0x4aU, &rf)
                && read_u16le(app4, m1 + 0x4cU, &at)) {
                char scratch[64];
                const std::string_view ifd_name
                    = exif_internal::make_mk_subtable_ifd_token(
                        "mk_dji", "thermalparams", 0, std::span<char>(scratch));
                if (!ifd_name.empty()) {
                    const uint16_t tags_out[5]  = { 0x0044, 0x0046, 0x0048,
                                                    0x004a, 0x004c };
                    const MetaValue vals_out[5] = { make_u16(od), make_u16(rh),
                                                    make_u16(em), make_u16(rf),
                                                    make_u16(at) };
                    exif_internal::emit_bin_dir_entries(
                        ifd_name, store, std::span<const uint16_t>(tags_out, 5),
                        std::span<const MetaValue>(vals_out, 5), limits,
                        status_out);
                    any = true;
                }
            }
        }

        // 3) ThermalParams2 (float fields + IDString, no magic in observed files).
        // Try base offsets commonly seen in the wild.
        const uint64_t bases[2] = { 0U, 32U };
        for (uint32_t bi = 0; bi < 2; ++bi) {
            const uint64_t base = bases[bi];
            if (base + 0x14U > app4.size()) {
                continue;
            }

            uint32_t bits_at = 0;
            uint32_t bits_od = 0;
            uint32_t bits_em = 0;
            uint32_t bits_rh = 0;
            uint32_t bits_rt = 0;
            if (!read_u32le(app4, base + 0x00U, &bits_at)
                || !read_u32le(app4, base + 0x04U, &bits_od)
                || !read_u32le(app4, base + 0x08U, &bits_em)
                || !read_u32le(app4, base + 0x0cU, &bits_rh)
                || !read_u32le(app4, base + 0x10U, &bits_rt)) {
                continue;
            }

            const float at = f32_from_bits(bits_at);
            const float od = f32_from_bits(bits_od);
            const float em = f32_from_bits(bits_em);
            const float rh = f32_from_bits(bits_rh);
            const float rt = f32_from_bits(bits_rt);

            // Plausibility gates to avoid false positives on unrelated APP4 data.
            if (!float_plausible(at, -100.0f, 300.0f)
                || !float_plausible(rt, -100.0f, 300.0f)
                || !float_plausible(od, 0.0f, 10000.0f)
                || !float_plausible(em, 0.0f, 2.0f)
                || !float_plausible(rh, 0.0f, 1.0f)) {
                continue;
            }

            char scratch[64];
            const std::string_view ifd_name
                = exif_internal::make_mk_subtable_ifd_token(
                    "mk_dji", "thermalparams2", 0, std::span<char>(scratch));
            if (ifd_name.empty()) {
                break;
            }

            uint16_t tags_out[6] = { 0x0000, 0x0004, 0x0008,
                                     0x000c, 0x0010, 0x0065 };
            MetaValue vals_out[6]
                = { make_f32_bits(bits_at), make_f32_bits(bits_od),
                    make_f32_bits(bits_em), make_f32_bits(bits_rh),
                    make_f32_bits(bits_rt), MetaValue {} };

            if (base + 0x65U + 16U <= app4.size()) {
                const std::span<const std::byte> raw
                    = app4.subspan(static_cast<size_t>(base + 0x65U), 16U);
                size_t n = 0;
                while (n < raw.size() && raw[n] != std::byte { 0 }) {
                    n += 1;
                }
                const std::string_view s(reinterpret_cast<const char*>(
                                             raw.data()),
                                         n);
                vals_out[5] = make_text(store.arena(), s, TextEncoding::Ascii);
            }

            exif_internal::emit_bin_dir_entries(
                ifd_name, store, std::span<const uint16_t>(tags_out, 6),
                std::span<const MetaValue>(vals_out, 6), limits, status_out);
            any = true;
            break;
        }

        return any;
    }

    static void merge_exif_status(ExifDecodeStatus* out,
                                  ExifDecodeStatus in) noexcept
    {
        // Aggregate results across multiple EXIF blocks:
        // - Treat `Unsupported` as "no usable EXIF in this block".
        // - Promote to the worst non-Unsupported status seen.
        if (*out == ExifDecodeStatus::LimitExceeded) {
            return;
        }
        if (in == ExifDecodeStatus::LimitExceeded) {
            *out = in;
            return;
        }
        if (*out == ExifDecodeStatus::Malformed) {
            return;
        }
        if (in == ExifDecodeStatus::Malformed) {
            *out = in;
            return;
        }
        if (*out == ExifDecodeStatus::OutputTruncated) {
            return;
        }
        if (in == ExifDecodeStatus::OutputTruncated) {
            *out = in;
            return;
        }
        if (*out == ExifDecodeStatus::Ok) {
            return;
        }
        if (in == ExifDecodeStatus::Ok) {
            *out = in;
            return;
        }
    }


    using detail::merge_xmp_status;

    static void report_jpeg_xmp_malformed(XmpDecodeResult* result) noexcept
    {
        if (result && result->status == XmpDecodeStatus::Ok) {
            result->status = XmpDecodeStatus::Malformed;
        }
    }


    static void merge_jumbf_status(JumbfDecodeStatus* out,
                                   JumbfDecodeStatus in) noexcept
    {
        if (!out) {
            return;
        }
        if (*out == JumbfDecodeStatus::LimitExceeded) {
            return;
        }
        if (in == JumbfDecodeStatus::LimitExceeded) {
            *out = in;
            return;
        }
        if (*out == JumbfDecodeStatus::Malformed) {
            return;
        }
        if (in == JumbfDecodeStatus::Malformed) {
            *out = in;
            return;
        }
        // `Unsupported` means "no decodable JUMBF in this block".
        if (*out == JumbfDecodeStatus::Ok) {
            return;
        }
        if (in == JumbfDecodeStatus::Ok) {
            *out = in;
            return;
        }
        if (*out == JumbfDecodeStatus::Unsupported) {
            return;
        }
        if (in == JumbfDecodeStatus::Unsupported) {
            *out = in;
        }
    }


    static uint8_t c2pa_verify_status_priority(C2paVerifyStatus status) noexcept
    {
        switch (status) {
        case C2paVerifyStatus::InvalidSignature: return 80U;
        case C2paVerifyStatus::VerificationFailed: return 70U;
        case C2paVerifyStatus::BackendUnavailable: return 60U;
        case C2paVerifyStatus::DisabledByBuild: return 50U;
        case C2paVerifyStatus::NoSignatures: return 40U;
        case C2paVerifyStatus::NotImplemented: return 30U;
        case C2paVerifyStatus::SignatureVerifiedOnly: return 25U;
        case C2paVerifyStatus::Verified: return 20U;
        case C2paVerifyStatus::NotRequested: return 0U;
        }
        return 0U;
    }


    static void merge_jumbf_result(JumbfDecodeResult* out,
                                   const JumbfDecodeResult& in) noexcept
    {
        if (!out) {
            return;
        }

        merge_jumbf_status(&out->status, in.status);
        out->boxes_decoded += in.boxes_decoded;
        out->cbor_items += in.cbor_items;
        out->semantic_work_used += in.semantic_work_used;
        out->cbor_key_path_bytes_used += in.cbor_key_path_bytes_used;
        out->entries_decoded += in.entries_decoded;

        const uint8_t old_priority = c2pa_verify_status_priority(
            out->verify_status);
        const uint8_t new_priority = c2pa_verify_status_priority(
            in.verify_status);
        if (new_priority > old_priority
            || (new_priority == old_priority
                && out->verify_status == C2paVerifyStatus::NotRequested
                && in.verify_status != C2paVerifyStatus::NotRequested)) {
            out->verify_status           = in.verify_status;
            out->verify_backend_selected = in.verify_backend_selected;
        }
    }


    static PayloadResult
    get_block_bytes(std::span<const std::byte> file_bytes,
                    std::span<const ContainerBlockRef> blocks,
                    uint32_t block_index, std::span<std::byte> payload,
                    std::span<uint32_t> payload_scratch_indices,
                    const PayloadOptions& payload_options,
                    std::span<const std::byte>* out) noexcept
    {
        PayloadResult res;
        if (!out || block_index >= blocks.size()) {
            res.status = PayloadStatus::Malformed;
            return res;
        }
        const ContainerBlockRef& block = blocks[block_index];

        if (block.part_count <= 1U
            && block.compression == BlockCompression::None
            && block.chunking != BlockChunking::GifSubBlocks) {
            const uint64_t end = static_cast<uint64_t>(file_bytes.size());
            if (block.data_offset > end
                || block.data_size > end - block.data_offset) {
                res.status = PayloadStatus::Malformed;
                return res;
            }
            *out = file_bytes.subspan(static_cast<size_t>(block.data_offset),
                                      static_cast<size_t>(block.data_size));
            res.status  = PayloadStatus::Ok;
            res.written = block.data_size;
            res.needed  = block.data_size;
            return res;
        }

        const PayloadResult payload_res
            = extract_payload(file_bytes, blocks, block_index, payload,
                              payload_scratch_indices, payload_options);
        if (payload_res.status != PayloadStatus::Ok) {
            return payload_res;
        }
        *out = std::span<const std::byte>(payload.data(),
                                          static_cast<size_t>(
                                              payload_res.written));
        return payload_res;
    }


    static uint32_t
    find_jpeg_xmp_extension_seed(std::span<const std::byte> file_bytes,
                                 std::span<const ContainerBlockRef> blocks,
                                 const detail::JpegXmpGuid& guid) noexcept
    {
        const uint64_t group = detail::jpeg_xmp_guid_group(guid);
        for (size_t i = 0U; i < blocks.size(); ++i) {
            const ContainerBlockRef& block = blocks[i];
            if (block.format != ContainerFormat::Jpeg
                || block.kind != ContainerBlockKind::XmpExtended
                || block.chunking != BlockChunking::JpegXmpExtendedGuidOffset
                || block.group != group) {
                continue;
            }
            if (block.outer_size < 79U || block.outer_offset > file_bytes.size()
                || 79U > file_bytes.size() - block.outer_offset) {
                continue;
            }
            detail::JpegXmpGuid physical_guid {};
            uint32_t full_length  = 0U;
            uint32_t chunk_offset = 0U;
            const std::span<const std::byte> prefix
                = file_bytes.subspan(static_cast<size_t>(block.outer_offset),
                                     79U);
            const uint32_t segment_length
                = (static_cast<uint32_t>(u8(prefix[2])) << 8U)
                  | static_cast<uint32_t>(u8(prefix[3]));
            if (!detail::jpeg_xmp_extension_chunk_header(prefix, &physical_guid,
                                                         &full_length,
                                                         &chunk_offset)) {
                continue;
            }
            if (physical_guid != guid) {
                continue;
            }
            if (static_cast<uint64_t>(segment_length) + 2U != block.outer_size
                || !detail::jpeg_xmp_extension_chunk_fields_match(
                    block, guid, full_length, chunk_offset)) {
                continue;
            }
            if (i > UINT32_MAX) {
                return UINT32_MAX;
            }
            return static_cast<uint32_t>(i);
        }
        return UINT32_MAX;
    }


    static bool value_is_byte_payload(const MetaValue& value) noexcept
    {
        return value.kind == MetaValueKind::Bytes
               || (value.kind == MetaValueKind::Array
                   && value.elem_type == MetaElementType::U8);
    }


    static bool
    copy_arena_payload_to_scratch(const MetaStore& store, ByteSpan span,
                                  std::span<std::byte> scratch,
                                  std::span<const std::byte>* out) noexcept
    {
        if (!out) {
            return false;
        }
        const std::span<const std::byte> bytes = store.arena().span(span);
        if (bytes.empty() || bytes.size() > scratch.size()) {
            return false;
        }
        std::memcpy(scratch.data(), bytes.data(), bytes.size());
        *out = scratch.subspan(0U, bytes.size());
        return true;
    }


    static void record_exif_work(detail::DecodeBudget& budget,
                                 ExifDecodeResult& total,
                                 const ExifDecodeResult& one) noexcept
    {
        if (budget.charge(one.decode_work_bytes)) {
            total.decode_work_bytes += one.decode_work_bytes;
        }
        // Without LimitExceeded the reason names a skipped part. Keep the first.
        if (one.status == ExifDecodeStatus::LimitExceeded
            || total.limit_reason == ExifLimitReason::None) {
            total.limit_reason     = one.limit_reason;
            total.limit_ifd_offset = one.limit_ifd_offset;
            total.limit_tag        = one.limit_tag;
        }
    }

    static void record_xmp_work(detail::DecodeBudget& budget,
                                XmpDecodeResult& total,
                                const XmpDecodeResult& one) noexcept
    {
        if (budget.charge(one.decode_work_bytes)) {
            total.decode_work_bytes += one.decode_work_bytes;
        }
    }

    static bool read_stopped(const detail::DecodeBudget& budget,
                             const MetaStore& store,
                             const ExifDecodeResult& exif,
                             const XmpDecodeResult& xmp,
                             const JumbfDecodeResult& jumbf) noexcept
    {
        return budget.stopped || store.resource_limit_exceeded()
               || exif.status == ExifDecodeStatus::LimitExceeded
               || xmp.status == XmpDecodeStatus::LimitExceeded
               || jumbf.status == JumbfDecodeStatus::LimitExceeded;
    }


    // A standalone TIFF exposes IPTC and ICC tags in its EXIF directories
    // and as separate blocks. Identify each carrier by its owning IFD.
    // Equal values in distinct physical records remain legitimate repeats.
    struct ScannedTiffProfiles final {
        static constexpr size_t kMaxIfds = 256U;  // TIFF scan traversal bound
        std::array<BlockId, kMaxIfds> ids;
        size_t count = 0U;

        bool contains(BlockId id) const noexcept
        {
            return std::binary_search(ids.data(), ids.data() + count, id);
        }
    };

    static ExifDecodeResult
    decode_tiff_with_profiles(std::span<const std::byte> tiff, MetaStore& store,
                              std::span<ExifIfdRef> output,
                              const ExifDecodeOptions& options,
                              std::span<const ContainerBlockRef> blocks,
                              ScannedTiffProfiles& direct) noexcept
    {
        std::array<uint64_t, ScannedTiffProfiles::kMaxIfds> offsets;
        size_t count = 0U;
        // A scan visits each IFD once, emitting its fields consecutively.
        for (const auto& b : blocks) {
            if (b.format == ContainerFormat::Tiff
                && ((b.kind == ContainerBlockKind::IptcIim && b.id == 0x83BBU)
                    || (b.kind == ContainerBlockKind::Icc && b.id == 0x8773U))
                && b.group != 0U && count < offsets.size()
                && (!count || offsets[count - 1U] != b.group))
                offsets[count++] = b.group;
        }
        if (!count)
            return decode_exif_tiff(tiff, store, output, options);
        std::sort(offsets.data(), offsets.data() + count);

        // Callers may omit the public directory list or supply a short
        // span. Retain a bounded private list for the association only.
        std::array<ExifIfdRef, ScannedTiffProfiles::kMaxIfds> scratch;
        auto refs   = output.size() >= scratch.size()
                          ? output
                          : std::span<ExifIfdRef>(scratch);
        auto result = decode_exif_tiff(tiff, store, refs, options);
        for (const auto& ref : refs.first(result.ifds_written)) {
            if (direct.count < direct.ids.size()
                && std::binary_search(offsets.data(), offsets.data() + count,
                                      ref.offset))
                direct.ids[direct.count++] = ref.block;
        }
        std::sort(direct.ids.data(), direct.ids.data() + direct.count);
        if (refs.data() != output.data()) {
            const auto n = std::min<size_t>(output.size(), result.ifds_written);
            if (n)
                std::copy_n(refs.begin(), n, output.begin());
            if (!output.empty() && n < result.ifds_written
                && result.status == ExifDecodeStatus::Ok)
                result.status = ExifDecodeStatus::OutputTruncated;
            result.ifds_written = static_cast<uint32_t>(n);
        }
        return result;
    }

    static void
    decode_exif_carried_metadata(MetaStore& store, size_t entry_start,
                                 size_t entry_end, std::span<std::byte> payload,
                                 const ScannedTiffProfiles& direct,
                                 const SimpleMetaDecodeOptions& options,
                                 detail::DecodeBudget& budget) noexcept
    {
        std::array<ByteSpan, 8> icc_payloads {};
        std::array<ByteSpan, 8> iptc_payloads {};
        uint32_t icc_count  = 0;
        uint32_t iptc_count = 0;

        const std::span<const Entry> entries = store.entries();
        const size_t scan_end = (entry_end < entries.size()) ? entry_end
                                                             : entries.size();
        for (size_t ei = entry_start; ei < scan_end; ++ei) {
            const Entry& e = entries[ei];
            if (e.key.kind != MetaKeyKind::ExifTag
                || !value_is_byte_payload(e.value)
                || any(e.flags,
                       EntryFlags::Truncated | EntryFlags::Unreadable)) {
                continue;
            }
            if (direct.contains(e.origin.block))
                continue;
            if (e.key.data.exif_tag.tag == 0x8773U
                && icc_count < icc_payloads.size()) {
                icc_payloads[icc_count++] = e.value.data.span;
            } else if (e.key.data.exif_tag.tag == 0x83BBU
                       && iptc_count < iptc_payloads.size()) {
                iptc_payloads[iptc_count++] = e.value.data.span;
            }
        }

        for (uint32_t i = 0; i < icc_count; ++i) {
            std::span<const std::byte> bytes;
            if (!copy_arena_payload_to_scratch(store, icc_payloads[i], payload,
                                               &bytes)) {
                continue;
            }
            if (!budget.charge(bytes.size()))
                return;
            if (decode_icc_profile(bytes, store, options.icc).status
                == IccDecodeStatus::LimitExceeded) {
                budget.stopped = true;
                return;
            }
        }

        for (uint32_t i = 0; i < iptc_count; ++i) {
            std::span<const std::byte> bytes;
            if (!copy_arena_payload_to_scratch(store, iptc_payloads[i], payload,
                                               &bytes)) {
                continue;
            }
            if (!budget.charge(bytes.size()))
                return;
            if (decode_iptc_iim(bytes, store, EntryFlags::None, options.iptc)
                    .status
                == IptcIimDecodeStatus::LimitExceeded) {
                budget.stopped = true;
                return;
            }
        }
    }


    static bool decode_embedded_xmp_packet(
        std::span<const std::byte> bytes, MetaStore& store,
        const XmpDecodeOptions& options, XmpDecodeResult* xmp,
        detail::DecodeBudget& budget) noexcept
    {
        if (!xmp) {
            return false;
        }

        static constexpr char kXmpSig[] = "http://ns.adobe.com/xap/1.0/\0";
        const uint64_t max_search = (bytes.size() < (32ULL * 1024ULL * 1024ULL))
                                        ? bytes.size()
                                        : (32ULL * 1024ULL * 1024ULL);
        if (!budget.charge(max_search)) {
            xmp->status = XmpDecodeStatus::LimitExceeded;
            return true;
        }
        const size_t sig_off
            = detail::find_signature(
                bytes.first(static_cast<size_t>(max_search)),
                std::string_view(kXmpSig, sizeof(kXmpSig) - 1U));
        if (sig_off == std::string_view::npos) {
            return false;
        }

        const uint64_t data_off = sig_off + (sizeof(kXmpSig) - 1U);
        if (data_off >= bytes.size()) {
            return false;
        }

        uint64_t packet_end = data_off + (512ULL * 1024ULL);
        if (packet_end > bytes.size()) {
            packet_end = bytes.size();
        }
        const std::span<const std::byte> packet
            = bytes.subspan(static_cast<size_t>(data_off),
                            static_cast<size_t>(packet_end - data_off));

        XmpDecodeOptions local                   = options;
        local.limits.max_total_decode_work_bytes = budget.allowance(
            options.limits.max_total_decode_work_bytes);
        if (local.limits.max_total_decode_work_bytes == 0U) {
            xmp->status = XmpDecodeStatus::LimitExceeded;
            return true;
        }
        const XmpDecodeResult one = decode_xmp_packet(packet, store,
                                                      EntryFlags::None, local);
        record_xmp_work(budget, *xmp, one);
        merge_xmp_status(&xmp->status, one.status,
                         options.preserve_custom_structures);
        xmp->entries_decoded += one.entries_decoded;
        return one.entries_decoded > 0U
               || one.status == XmpDecodeStatus::LimitExceeded;
    }

}  // namespace

bool
bmff_internal::decode_cr3_metadata_block(
    const RandomAccessSourceRange& source, const ContainerBlockRef& block,
    std::span<const std::byte> payload, MetaStore& store,
    RandomAccessReadState* input, const RandomAccessReadLimits& limits) noexcept
{
    if (block.format != ContainerFormat::Cr3
        || block.kind != ContainerBlockKind::MakerNote) {
        return false;
    }
    switch (block.id) {
    case fourcc('C', 'N', 'C', 'V'):
        return decode_cr3_compressor_version(payload, store);
    case fourcc('C', 'M', 'P', '1'):
        return decode_cr3_cmp1(payload, block, store);
    case fourcc('C', 'T', 'B', 'O'):
        return decode_cr3_ctbo(source, payload, store, input, limits);
    default: return false;
    }
}

static SimpleMetaResult
decode_scanned_metadata(std::span<const std::byte> file_bytes, MetaStore& store,
                        std::span<ContainerBlockRef> out_blocks,
                        std::span<ExifIfdRef> out_ifds,
                        std::span<std::byte> payload,
                        std::span<uint32_t> payload_scratch_indices,
                        const SimpleMetaDecodeOptions& configured,
                        const ScanResult& scan, detail::DecodeBudget& budget,
                        detail::XmpPacketReadState* sidecars = nullptr) noexcept
{
    SimpleMetaDecodeOptions options = configured;
    SimpleMetaResult result;
    result.scan = scan;
    if (scan.status == ScanStatus::LimitExceeded
        || scan.needed > detail::block_limit(options.payload.limits)) {
        result.scan.status    = ScanStatus::LimitExceeded;
        result.payload.status = PayloadStatus::LimitExceeded;
        return result;
    }
    if (!budget.charge(static_cast<uint64_t>(scan.written)
                       * sizeof(ContainerBlockRef))) {
        result.payload.status = PayloadStatus::LimitExceeded;
        return result;
    }
    store.constrain_resources(options.max_total_entries,
                              options.max_arena_bytes);
    if (store.resource_limit_exceeded()) {
        result.exif.status       = ExifDecodeStatus::LimitExceeded;
        result.exif.limit_reason = store.arena().limit_exceeded()
                                       ? ExifLimitReason::MaxArenaBytes
                                       : ExifLimitReason::MaxTotalEntries;
        result.exr.status        = ExrDecodeStatus::LimitExceeded;
        result.jumbf.status      = JumbfDecodeStatus::LimitExceeded;
        result.xmp.status        = XmpDecodeStatus::LimitExceeded;
        return result;
    }
    result.payload.status  = PayloadStatus::Ok;
    result.payload.written = 0;
    result.payload.needed  = 0;

    // Container-derived fields (currently: ISO-BMFF/HEIF/AVIF/CR3).
    bmff_internal::decode_bmff_derived_fields(file_bytes, store);

    ExifDecodeResult exif;
    exif.status          = ExifDecodeStatus::Unsupported;
    exif.ifds_written    = 0;
    exif.ifds_needed     = 0;
    exif.entries_decoded = 0;

    XmpDecodeResult xmp;
    xmp.status          = XmpDecodeStatus::Unsupported;
    xmp.entries_decoded = 0;

    JumbfDecodeResult jumbf;
    jumbf.status          = JumbfDecodeStatus::Unsupported;
    jumbf.boxes_decoded   = 0;
    jumbf.cbor_items      = 0;
    jumbf.entries_decoded = 0;
    jumbf.semantic_work_used       = budget.semantic_work_used;
    jumbf.cbor_key_path_bytes_used = budget.cbor_key_path_bytes_used;

    ExrDecodeResult exr;
    exr.status          = ExrDecodeStatus::Unsupported;
    exr.parts_decoded   = 0;
    exr.entries_decoded = 0;

    uint32_t casio_qvci_index = 0;
    bool any_exif             = false;
    bool any_xmp              = false;
    detail::XmpPacketReadState local_packets;
    auto& xmp_packets = sidecars ? *sidecars : local_packets;
    options.exif.limits.max_total_decode_work_bytes = budget.allowance(
        configured.exif.limits.max_total_decode_work_bytes);
    if (raf_internal::looks_like_raf(file_bytes)) {
        const ExifDecodeResult raf
            = raf_internal::decode_raf_native(file_bytes, store,
                                              options.exif.limits);
        if (raf.status != ExifDecodeStatus::Unsupported
            || raf.entries_decoded > 0U) {
            any_exif = true;
            record_exif_work(budget, exif, raf);
            merge_exif_status(&exif.status, raf.status);
            exif.entries_decoded += raf.entries_decoded;
        }
    }
    if (!read_stopped(budget, store, exif, xmp, jumbf)
        && x3f_internal::looks_like_x3f(file_bytes)) {
        const ExifDecodeResult x3f
            = x3f_internal::decode_x3f_native(file_bytes, store,
                                              options.exif.limits);
        if (x3f.status != ExifDecodeStatus::Unsupported
            || x3f.entries_decoded > 0U) {
            any_exif = true;
            record_exif_work(budget, exif, x3f);
            merge_exif_status(&exif.status, x3f.status);
            exif.entries_decoded += x3f.entries_decoded;
        }
    }

    const uint32_t blocks_written = (result.scan.written < out_blocks.size())
                                        ? result.scan.written
                                        : static_cast<uint32_t>(
                                              out_blocks.size());
    const std::span<const ContainerBlockRef> blocks_view(out_blocks.data(),
                                                         static_cast<size_t>(
                                                             blocks_written));
    detail::RepeatedItems repeated;
    const bool multiple_xmp = detail::XmpPacketReadState::multiple_providers(
        blocks_view);
    if (!repeated.index(blocks_view, payload_scratch_indices)) {
        result.payload.status = PayloadStatus::LimitExceeded;
        return result;
    }
    detail::JpegXmpLink jpeg_xmp_link;
    exif_internal::CanonAfInfo2ModelClass cr3_model
        = exif_internal::CanonAfInfo2ModelClass::Unknown;
    uint32_t cr3_cmt1_blocks = 0U;
    for (const ContainerBlockRef& block : blocks_view) {
        if (block.format == ContainerFormat::Cr3
            && block.kind == ContainerBlockKind::Exif
            && block.id == fourcc('C', 'M', 'T', '1')
            && (block.part_count <= 1U || block.part_index == 0U)) {
            ++cr3_cmt1_blocks;
        }
    }
    for (uint32_t i = 0; i < blocks_written; ++i) {
        if (read_stopped(budget, store, exif, xmp, jumbf))
            break;
        if (repeated.contains(i))
            continue;
        ContainerBlockRef block = out_blocks[i];
        if (block.kind == ContainerBlockKind::CompressedMetadata
            && (!options.payload.decompress
                || !detail::consumed_brob(block.aux_u32))) {
            continue;
        }
        if (block.kind == ContainerBlockKind::Unknown
            || (block.kind == ContainerBlockKind::MakerNote
                && !options.exif.decode_makernote)) {
            continue;
        }
        if (block.format == ContainerFormat::Jpeg
            && block.kind == ContainerBlockKind::XmpExtended) {
            any_xmp = true;
            continue;
        }
        if (block.part_count > 1U && block.part_index != 0U) {
            continue;
        }

        PayloadOptions extraction = options.payload;
        if (!budget.prepare(block, blocks_view.size(), &extraction))
            break;
        std::span<const std::byte> block_bytes;
        const PayloadResult payload_one
            = get_block_bytes(file_bytes, blocks_view, i, payload,
                              payload_scratch_indices, extraction,
                              &block_bytes);
        merge_payload_result(&result.payload, payload_one);
        (void)budget.finish(block, extraction, payload_one);
        if (payload_one.status != PayloadStatus::Ok) {
            if (block.kind == ContainerBlockKind::Exif
                || (block.kind == ContainerBlockKind::CompressedMetadata
                    && block.compression == BlockCompression::Brotli
                    && block.aux_u32 == fourcc('E', 'x', 'i', 'f'))) {
                switch (payload_one.status) {
                case PayloadStatus::Ok: break;
                case PayloadStatus::OutputTruncated:
                    merge_exif_status(&exif.status,
                                      ExifDecodeStatus::OutputTruncated);
                    break;
                case PayloadStatus::Unsupported:
                    merge_exif_status(&exif.status,
                                      ExifDecodeStatus::Unsupported);
                    break;
                case PayloadStatus::Malformed:
                    merge_exif_status(&exif.status,
                                      ExifDecodeStatus::Malformed);
                    break;
                case PayloadStatus::LimitExceeded:
                    merge_exif_status(&exif.status,
                                      ExifDecodeStatus::LimitExceeded);
                    break;
                }
            }
            if (block.kind == ContainerBlockKind::Xmp
                || block.kind == ContainerBlockKind::XmpExtended
                || (block.kind == ContainerBlockKind::CompressedMetadata
                    && block.compression == BlockCompression::Brotli
                    && block.aux_u32 == fourcc('x', 'm', 'l', ' '))) {
                switch (payload_one.status) {
                case PayloadStatus::Ok: break;
                case PayloadStatus::OutputTruncated:
                    merge_xmp_status(&xmp.status,
                                     XmpDecodeStatus::OutputTruncated);
                    break;
                case PayloadStatus::Unsupported:
                    merge_xmp_status(&xmp.status, XmpDecodeStatus::Unsupported,
                                     options.xmp.preserve_custom_structures);
                    break;
                case PayloadStatus::Malformed:
                    merge_xmp_status(&xmp.status, XmpDecodeStatus::Malformed);
                    break;
                case PayloadStatus::LimitExceeded:
                    merge_xmp_status(&xmp.status,
                                     XmpDecodeStatus::LimitExceeded);
                    break;
                }
            }
            if (block.kind == ContainerBlockKind::Jumbf
                || (block.kind == ContainerBlockKind::CompressedMetadata
                    && block.compression == BlockCompression::Brotli
                    && (block.aux_u32 == fourcc('j', 'u', 'm', 'b')
                        || block.aux_u32 == fourcc('c', '2', 'p', 'a')))) {
                switch (payload_one.status) {
                case PayloadStatus::Ok: break;
                case PayloadStatus::OutputTruncated:
                    merge_jumbf_status(&jumbf.status,
                                       JumbfDecodeStatus::LimitExceeded);
                    break;
                case PayloadStatus::Unsupported:
                    merge_jumbf_status(&jumbf.status,
                                       JumbfDecodeStatus::Unsupported);
                    break;
                case PayloadStatus::Malformed:
                    merge_jumbf_status(&jumbf.status,
                                       JumbfDecodeStatus::Malformed);
                    break;
                case PayloadStatus::LimitExceeded:
                    merge_jumbf_status(&jumbf.status,
                                       JumbfDecodeStatus::LimitExceeded);
                    break;
                }
            }
            continue;
        }

        if (block.kind == ContainerBlockKind::CompressedMetadata
            && !detail::unpack_brob(&block, &block_bytes)) {
            if (block.kind == ContainerBlockKind::Exif) {
                any_exif = true;
                merge_exif_status(&exif.status, ExifDecodeStatus::Malformed);
            }
            continue;
        }
        // TIFF-like ranges may span the entire image. Those decoders
        // charge the actual metadata they traverse instead of image pixels.
        if (block.kind != ContainerBlockKind::Exif
            && block.kind != ContainerBlockKind::Ciff
            && block.kind != ContainerBlockKind::Xmp
            && block.kind != ContainerBlockKind::Mpf
            && !budget.charge(block_bytes.size()))
            break;
        if (budget.stopped || budget.work_left == 0U) {
            budget.stopped = true;
            break;
        }
        options.exif.limits.max_total_decode_work_bytes = budget.allowance(
            configured.exif.limits.max_total_decode_work_bytes);
        options.xmp.limits.max_total_decode_work_bytes = budget.allowance(
            configured.xmp.limits.max_total_decode_work_bytes);
        if (block.kind == ContainerBlockKind::Exif) {
            // CR3: some Canon metadata is stored in a dedicated TIFF stream
            // (`CMT3`) rather than in the standard MakerNote tag (0x927C).
            // When MakerNote decoding is enabled, decode that directory as a
            // Canon MakerNote block and expand known BinaryData subtables.
            if (block.format == ContainerFormat::Cr3
                && block.id == fourcc('C', 'M', 'T', '3')) {
                if (!options.exif.decode_makernote) {
                    continue;
                }

                any_exif = true;

                const std::span<ExifIfdRef> remaining
                    = exif.ifds_written < out_ifds.size()
                          ? out_ifds.subspan(exif.ifds_written)
                          : std::span<ExifIfdRef> {};
                const ExifDecodeResult one
                    = exif_internal::decode_canon_cr3_tiff(block_bytes, store,
                                                           remaining,
                                                           options.exif,
                                                           nullptr, cr3_model);
                record_exif_work(budget, exif, one);
                merge_exif_status(&exif.status, one.status);
                exif.entries_decoded += one.entries_decoded;
                exif_internal::merge_ifd_counts(exif, one, out_ifds.size());
                continue;
            }

            any_exif = true;

            std::span<ExifIfdRef> ifd_slice;
            if (exif.ifds_written < out_ifds.size()) {
                ifd_slice = out_ifds.subspan(exif.ifds_written);
            }

            const size_t entry_start = store.entries().size();
            ScannedTiffProfiles direct;
            const bool standalone_tiff
                = result.scan.status == ScanStatus::Ok
                  && block.format == ContainerFormat::Tiff && block.id == 0U
                  && block.data_offset == 0U && block.outer_offset == 0U
                  && block.data_size == block_bytes.size()
                  && block.outer_size == block.data_size;
            const ExifDecodeResult one
                = standalone_tiff
                      ? decode_tiff_with_profiles(block_bytes, store, ifd_slice,
                                                  options.exif, blocks_view,
                                                  direct)
                  : block.format == ContainerFormat::Cr3
                      ? exif_internal::decode_cr3_cmt_tiff(block_bytes,
                                                           block.id, store,
                                                           ifd_slice,
                                                           options.exif)
                      : decode_exif_tiff(block_bytes, store, ifd_slice,
                                         options.exif);
            const size_t entry_end = store.entries().size();
            if (block.format == ContainerFormat::Cr3
                && block.id == fourcc('C', 'M', 'T', '1')) {
                cr3_model
                    = cr3_cmt1_blocks == 1U
                              && result.scan.status == ScanStatus::Ok
                          ? exif_internal::classify_canon_afinfo2_model(
                                store,
                                store.entries().subspan(entry_start,
                                                        entry_end - entry_start))
                          : exif_internal::CanonAfInfo2ModelClass::Unknown;
            }
            record_exif_work(budget, exif, one);
            merge_exif_status(&exif.status, one.status);
            exif_internal::merge_ifd_counts(exif, one, out_ifds.size());
            exif.entries_decoded += one.entries_decoded;

            if (read_stopped(budget, store, exif, xmp, jumbf))
                break;
            // Reassembled EXIF can alias payload. Finish reading that view
            // before copying carried ICC, IPTC or preview data into scratch.
            if (options.exif.decode_embedded_containers
                && decode_embedded_xmp_packet(block_bytes, store, options.xmp,
                                              &xmp, budget)) {
                any_xmp = true;
            }
            if (read_stopped(budget, store, exif, xmp, jumbf))
                break;
            decode_exif_carried_metadata(store, entry_start, entry_end, payload,
                                         direct, options, budget);
            if (read_stopped(budget, store, exif, xmp, jumbf))
                break;

            // Some TIFF-based RAW formats store an embedded JPEG preview as a
            // byte blob within a TIFF tag (for example, Panasonic RW2
            // `JpgFromRaw` tag 0x002E). ExifTool reports many common EXIF tags
            // from this preview; decode best-effort when enabled.
            if (options.exif.decode_embedded_containers
                && entry_end > entry_start) {
                // Phase 1: collect candidate blobs without mutating the arena.
                std::array<ByteSpan, 8> candidates {};
                uint32_t cand_count                  = 0;
                const std::span<const Entry> entries = store.entries();
                const size_t scan_end = (entry_end < entries.size())
                                            ? entry_end
                                            : entries.size();
                for (size_t ei = entry_start;
                     ei < scan_end && cand_count < candidates.size(); ++ei) {
                    const Entry& e = entries[ei];
                    if (e.key.kind != MetaKeyKind::ExifTag) {
                        continue;
                    }
                    if (e.key.data.exif_tag.tag != 0x002EU) {
                        continue;
                    }
                    if (any(e.flags,
                            EntryFlags::Truncated | EntryFlags::Unreadable)) {
                        continue;
                    }
                    const bool ok_kind
                        = (e.value.kind == MetaValueKind::Bytes)
                          || (e.value.kind == MetaValueKind::Array
                              && e.value.elem_type == MetaElementType::U8);
                    if (!ok_kind || e.value.count < 2) {
                        continue;
                    }
                    candidates[cand_count++] = e.value.data.span;
                }

                // Phase 2: copy + decode each embedded JPEG.
                for (uint32_t ci = 0; ci < cand_count; ++ci) {
                    if (read_stopped(budget, store, exif, xmp, jumbf))
                        break;
                    const std::span<const std::byte> blob = store.arena().span(
                        candidates[ci]);
                    if (blob.size() < 2 || u8(blob[0]) != 0xFFU
                        || u8(blob[1]) != 0xD8U) {
                        continue;
                    }
                    if (blob.size() > payload.size()) {
                        merge_exif_status(&exif.status,
                                          ExifDecodeStatus::OutputTruncated);
                        merge_payload_result(&result.payload,
                                             { PayloadStatus::OutputTruncated,
                                               0U, blob.size() });
                        continue;
                    }
                    if (!budget.charge(blob.size()))
                        break;
                    std::memcpy(payload.data(), blob.data(), blob.size());
                    const std::span<const std::byte> jpeg_bytes(payload.data(),
                                                                blob.size());

                    std::array<ContainerBlockRef, 64> embed_blocks {};
                    const ScanResult scan_embed = scan_jpeg(jpeg_bytes,
                                                            embed_blocks);
                    if (scan_embed.status == ScanStatus::LimitExceeded
                        || scan_embed.status == ScanStatus::OutputTruncated) {
                        merge_exif_status(&exif.status,
                                          ExifDecodeStatus::LimitExceeded);
                        break;
                    }
                    if (scan_embed.status == ScanStatus::Malformed) {
                        merge_exif_status(&exif.status,
                                          ExifDecodeStatus::Malformed);
                        continue;
                    }
                    const uint32_t embed_written
                        = (scan_embed.written < embed_blocks.size())
                              ? scan_embed.written
                              : static_cast<uint32_t>(embed_blocks.size());
                    for (uint32_t bi = 0; bi < embed_written; ++bi) {
                        if (read_stopped(budget, store, exif, xmp, jumbf))
                            break;
                        if (budget.work_left == 0U) {
                            budget.stopped = true;
                            break;
                        }
                        options.exif.limits.max_total_decode_work_bytes
                            = budget.allowance(
                                configured.exif.limits
                                    .max_total_decode_work_bytes);
                        options.xmp.limits.max_total_decode_work_bytes
                            = budget.allowance(
                                configured.xmp.limits
                                    .max_total_decode_work_bytes);
                        const ContainerBlockRef& b = embed_blocks[bi];
                        if (b.part_count > 1U && b.part_index != 0U) {
                            continue;
                        }
                        if (b.data_offset > jpeg_bytes.size()
                            || b.data_size
                                   > jpeg_bytes.size() - b.data_offset) {
                            merge_exif_status(&exif.status,
                                              ExifDecodeStatus::Malformed);
                            continue;
                        }
                        const std::span<const std::byte> inner
                            = jpeg_bytes.subspan(
                                static_cast<size_t>(b.data_offset),
                                static_cast<size_t>(b.data_size));

                        if (b.kind == ContainerBlockKind::Exif) {
                            any_exif = true;

                            ExifDecodeOptions embed_opts = options.exif;
                            embed_opts.decode_printim    = false;
                            embed_opts.decode_embedded_containers = false;

                            std::span<ExifIfdRef> embed_ifds;
                            if (exif.ifds_written < out_ifds.size()) {
                                embed_ifds = out_ifds.subspan(exif.ifds_written);
                            }

                            const ExifDecodeResult inner_res
                                = decode_exif_tiff(inner, store, embed_ifds,
                                                   embed_opts);
                            record_exif_work(budget, exif, inner_res);
                            merge_exif_status(&exif.status, inner_res.status);
                            exif_internal::merge_ifd_counts(exif, inner_res,
                                                            out_ifds.size());
                            exif.entries_decoded += inner_res.entries_decoded;
                        } else if (b.kind == ContainerBlockKind::Xmp) {
                            any_xmp                  = true;
                            const XmpDecodeResult xr = decode_xmp_packet(
                                inner, store, EntryFlags::None, options.xmp);
                            merge_xmp_status(&xmp.status, xr.status,
                                             options.xmp.preserve_custom_structures);
                            record_xmp_work(budget, xmp, xr);
                            xmp.entries_decoded += xr.entries_decoded;
                        }
                    }
                }
            }
        } else if (block.kind == ContainerBlockKind::Mpf) {
            // JPEG APP2 MPF: TIFF-IFD stream used by MPO (multi-picture) files.
            // Decode as EXIF/TIFF tags into a separate IFD token namespace.
            std::array<ExifIfdRef, 64> mpf_ifds;
            ExifDecodeOptions mpf_options        = options.exif;
            mpf_options.tokens.ifd_prefix        = "mpf";
            mpf_options.tokens.subifd_prefix     = "mpf_subifd";
            mpf_options.tokens.exif_ifd_token    = "mpf_exififd";
            mpf_options.tokens.gps_ifd_token     = "mpf_gpsifd";
            mpf_options.tokens.interop_ifd_token = "mpf_interopifd";
            const ExifDecodeResult mpf
                = decode_exif_tiff(block_bytes, store,
                                   std::span<ExifIfdRef>(mpf_ifds.data(),
                                                         mpf_ifds.size()),
                                   mpf_options);
            record_exif_work(budget, exif, mpf);
            if (mpf.status == ExifDecodeStatus::LimitExceeded) {
                any_exif = true;
                merge_exif_status(&exif.status, mpf.status);
            }
        } else if (block.kind == ContainerBlockKind::Ciff) {
            any_exif = true;

            ExifDecodeResult one;
            one.status          = ExifDecodeStatus::Ok;
            one.ifds_written    = 0;
            one.ifds_needed     = 0;
            one.entries_decoded = 0;

            if (ciff_internal::decode_crw_ciff(block_bytes, store,
                                               options.exif.limits, &one,
                                               options.exif.decode_makernote)) {
                record_exif_work(budget, exif, one);
                merge_exif_status(&exif.status, one.status);
                exif.entries_decoded += one.entries_decoded;
            } else {
                record_exif_work(budget, exif, one);
                merge_exif_status(&exif.status, one.status);
            }
        } else if (block.kind == ContainerBlockKind::Xmp
                   || block.kind == ContainerBlockKind::XmpExtended) {
            any_xmp = true;
            // Duplicate Extended XMP links must still reach the link validator.
            const bool scratch_packet = block.data_offset > file_bytes.size()
                                        || block_bytes.data()
                                               != file_bytes.data()
                                                      + block.data_offset;
            if ((multiple_xmp || sidecars) && !jpeg_xmp_link.present
                && block.kind == ContainerBlockKind::Xmp) {
                const auto match
                    = detail::observe_xmp_packet(xmp_packets, store.arena(),
                                                 block_bytes, scratch_packet,
                                                 options.xmp, xmp, budget);
                if (match == detail::XmpPacketReadState::Match::Limit)
                    break;
                if (multiple_xmp
                    && match == detail::XmpPacketReadState::Match::Duplicate)
                    continue;
            }
            if (block.format != ContainerFormat::Jpeg
                || block.kind != ContainerBlockKind::Xmp) {
                const XmpDecodeResult one = decode_xmp_packet(
                    block_bytes, store, EntryFlags::None, options.xmp);
                merge_xmp_status(&xmp.status, one.status,
                                 options.xmp.preserve_custom_structures);
                record_xmp_work(budget, xmp, one);
                xmp.entries_decoded += one.entries_decoded;
                continue;
            }

            detail::JpegXmpLink current_link;
            const XmpDecodeResult main = detail::decode_jpeg_xmp_main_packet(
                block_bytes, store, EntryFlags::None, options.xmp,
                &current_link);
            merge_xmp_status(&xmp.status, main.status,
                             options.xmp.preserve_custom_structures);
            record_xmp_work(budget, xmp, main);
            xmp.entries_decoded += main.entries_decoded;
            if (current_link.present) {
                if (jpeg_xmp_link.present) {
                    jpeg_xmp_link.duplicate = true;
                    jpeg_xmp_link.valid    = false;
                } else {
                    jpeg_xmp_link = current_link;
                }
                if (main.status != XmpDecodeStatus::Ok) {
                    jpeg_xmp_link.valid = false;
                }
            }
        } else if (block.kind == ContainerBlockKind::Text) {
            const bool payload_decompressed = (block.compression
                                               == BlockCompression::None)
                                              || options.payload.decompress;
            (void)decode_png_text_block(file_bytes, block, block_bytes,
                                        payload_decompressed, store);
        } else if (block.kind == ContainerBlockKind::Comment) {
            (void)decode_comment_block(block_bytes, block, store);
        } else if (block.kind == ContainerBlockKind::Jumbf) {
            const auto one = detail::decode_jumbf_with_remaining(
                block_bytes, store, options.jumbf, budget.semantic_work_used,
                budget.cbor_key_path_bytes_used);
            merge_jumbf_result(&jumbf, one);
            budget.semantic_work_used       = jumbf.semantic_work_used;
            budget.cbor_key_path_bytes_used = jumbf.cbor_key_path_bytes_used;
        } else if (block.kind == ContainerBlockKind::Icc) {
            if (decode_icc_profile(block_bytes, store, options.icc).status
                == IccDecodeStatus::LimitExceeded) {
                budget.stopped = true;
                break;
            }
        } else if (block.kind == ContainerBlockKind::PhotoshopIrB) {
            auto irb_options = options.photoshop_irb;
            irb_options.xmp.preserve_custom_structures
                |= options.xmp.preserve_custom_structures;
            const auto one = detail::decode_irb_with_remaining(
                block_bytes, store, irb_options,
                options.xmp.limits.max_total_decode_work_bytes, &xmp_packets);
            any_xmp |= xmp_packets.saw_irb_packet;
            merge_xmp_status(&xmp.status, xmp_packets.irb_status);
            xmp.entries_decoded += one.xmp_entries_decoded;
            xmp.decode_work_bytes += one.xmp_decode_work_bytes;
            if (!budget.charge(one.xmp_decode_work_bytes)
                || one.status == PhotoshopIrbDecodeStatus::LimitExceeded) {
                budget.stopped = true;
                break;
            }
        } else if (block.kind == ContainerBlockKind::IptcIim) {
            if (decode_iptc_iim(block_bytes, store, EntryFlags::None,
                                options.iptc)
                    .status
                == IptcIimDecodeStatus::LimitExceeded) {
                budget.stopped = true;
                break;
            }
        } else if (block.kind == ContainerBlockKind::MakerNote) {
            if (!options.exif.decode_makernote) {
                continue;
            }

            if (block.format == ContainerFormat::Cr3) {
                store.constrain_resources(options.exif.limits.max_total_entries,
                                          options.exif.limits.max_arena_bytes);
                RandomAccessReadState input;
                const RandomAccessSourceRange source
                    = make_random_access_source_range(
                        make_memory_random_access_source(file_bytes));
                (void)bmff_internal::decode_cr3_metadata_block(source, block,
                                                               block_bytes,
                                                               store, &input);
                continue;
            }

            // JPEG APP4: DJI thermal parameter blocks (and potentially other
            // vendor-specific metadata). Decode best-effort when recognized.
            if (block.format == ContainerFormat::Jpeg && block.id == 0xFFE4U) {
                ExifDecodeResult one;
                one.status          = ExifDecodeStatus::Ok;
                one.ifds_written    = 0;
                one.ifds_needed     = 0;
                one.entries_decoded = 0;

                if (parse_dji_thermal_params(block_bytes, store,
                                             options.exif.limits, &one)) {
                    any_exif = true;
                    record_exif_work(budget, exif, one);
                    merge_exif_status(&exif.status, one.status);
                    exif.entries_decoded += one.entries_decoded;
                }
            }

            // JPEG APP1 "QVCI" block found in some Casio files (QV-7000SX).
            if (block.format == ContainerFormat::Jpeg
                && block.aux_u32 == fourcc('Q', 'V', 'C', 'I')) {
                any_exif = true;

                ExifDecodeResult one;
                one.status          = ExifDecodeStatus::Ok;
                one.ifds_written    = 0;
                one.ifds_needed     = 0;
                one.entries_decoded = 0;

                char scratch[64];
                const std::string_view ifd_name
                    = exif_internal::make_mk_subtable_ifd_token(
                        "mk_casio", "qvci", casio_qvci_index++,
                        std::span<char>(scratch));
                if (ifd_name.empty()) {
                    continue;
                }

                (void)exif_internal::decode_casio_qvci(block_bytes, ifd_name,
                                                       store,
                                                       options.exif.limits,
                                                       &one);
                record_exif_work(budget, exif, one);
                merge_exif_status(&exif.status, one.status);
                exif.entries_decoded += one.entries_decoded;
            }

            // JPEG APP1 "FLIR" multi-part stream containing an FFF/AFF payload.
            if (block.format == ContainerFormat::Jpeg
                && block.aux_u32 == fourcc('F', 'L', 'I', 'R')) {
                any_exif = true;

                ExifDecodeResult one;
                one.status          = ExifDecodeStatus::Ok;
                one.ifds_written    = 0;
                one.ifds_needed     = 0;
                one.entries_decoded = 0;

                if (exif_internal::decode_flir_fff(block_bytes, store,
                                                   options.exif.limits, &one)) {
                    record_exif_work(budget, exif, one);
                    merge_exif_status(&exif.status, one.status);
                    exif.entries_decoded += one.entries_decoded;
                }
            }
        }
    }

    if (jpeg_xmp_link.present
        && !read_stopped(budget, store, exif, xmp, jumbf)) {
        if (!jpeg_xmp_link.valid || jpeg_xmp_link.duplicate) {
            report_jpeg_xmp_malformed(&xmp);
        } else {
            const uint32_t extension_seed
                = find_jpeg_xmp_extension_seed(file_bytes, blocks_view,
                                               jpeg_xmp_link.guid);
            if (extension_seed == UINT32_MAX) {
                report_jpeg_xmp_malformed(&xmp);
            } else {
                const ContainerBlockRef& extension_block
                    = blocks_view[extension_seed];
                PayloadOptions extraction = options.payload;
                PayloadResult extension_payload;
                if (!budget.prepare(extension_block, blocks_view.size(),
                                    &extraction)) {
                    extension_payload.status = PayloadStatus::LimitExceeded;
                } else {
                    extension_payload = extract_payload(file_bytes, blocks_view,
                                                        extension_seed, payload,
                                                        payload_scratch_indices,
                                                        extraction);
                    if (!budget.finish(extension_block, extraction,
                                       extension_payload)
                        || budget.work_left == 0U) {
                        extension_payload.status = PayloadStatus::LimitExceeded;
                    }
                }
                options.xmp.limits.max_total_decode_work_bytes
                    = budget.allowance(
                        configured.xmp.limits.max_total_decode_work_bytes);
                merge_payload_result(&result.payload, extension_payload);
                if (extension_payload.status == PayloadStatus::Malformed) {
                    report_jpeg_xmp_malformed(&xmp);
                } else if (extension_payload.status
                           == PayloadStatus::OutputTruncated) {
                    merge_xmp_status(&xmp.status,
                                     XmpDecodeStatus::OutputTruncated);
                } else if (extension_payload.status
                           == PayloadStatus::LimitExceeded) {
                    merge_xmp_status(&xmp.status,
                                     XmpDecodeStatus::LimitExceeded);
                } else if (extension_payload.status
                           == PayloadStatus::Unsupported) {
                    merge_xmp_status(&xmp.status, XmpDecodeStatus::Unsupported,
                                     options.xmp.preserve_custom_structures);
                } else if (extension_payload.written > payload.size()) {
                    report_jpeg_xmp_malformed(&xmp);
                } else {
                    const std::span<const std::byte> extension_bytes
                        = payload.first(
                            static_cast<size_t>(extension_payload.written));
                    if (!detail::jpeg_extended_xmp_guid_matches(
                            extension_bytes, jpeg_xmp_link.guid)) {
                        report_jpeg_xmp_malformed(&xmp);
                    } else {
                        const XmpDecodeResult extension
                            = detail::decode_jpeg_xmp_extension_packet(
                                extension_bytes, store, EntryFlags::None,
                                options.xmp);
                        record_xmp_work(budget, xmp, extension);
                        xmp.entries_decoded += extension.entries_decoded;
                        if (extension.status == XmpDecodeStatus::Malformed) {
                            report_jpeg_xmp_malformed(&xmp);
                        } else {
                            merge_xmp_status(
                                &xmp.status, extension.status,
                                options.xmp.preserve_custom_structures);
                        }
                    }
                }
            }
        }
    }

    // Standalone .xmp sidecar packets are containerless; scan_auto won't emit
    // dedicated XMP blocks for them. Decode directly when packet signatures are
    // present and no XMP block was seen.
    if (!any_xmp && !read_stopped(budget, store, exif, xmp, jumbf)
        && detail::looks_like_xmp_packet(
            file_bytes,
            budget.allowance(configured.xmp.limits.max_total_decode_work_bytes),
            &budget.stopped)) {
        options.xmp.limits.max_total_decode_work_bytes = budget.allowance(
            configured.xmp.limits.max_total_decode_work_bytes);
        if (budget.work_left == 0U
            || (sidecars
                && detail::observe_xmp_packet(xmp_packets, store.arena(),
                                              file_bytes, false, options.xmp,
                                              xmp, budget)
                       == detail::XmpPacketReadState::Match::Limit)) {
            budget.stopped = true;
        } else {
            any_xmp                   = true;
            const XmpDecodeResult one = decode_xmp_packet(file_bytes, store,
                                                          EntryFlags::None,
                                                          options.xmp);
            merge_xmp_status(&xmp.status, one.status,
                             options.xmp.preserve_custom_structures);
            record_xmp_work(budget, xmp, one);
            xmp.entries_decoded += one.entries_decoded;
        }
    }
    if (options.exif.decode_makernote
        && !read_stopped(budget, store, exif, xmp, jumbf)
        && mrw_internal::looks_like_mrw(file_bytes)) {
        options.exif.limits.max_total_decode_work_bytes = budget.allowance(
            configured.exif.limits.max_total_decode_work_bytes);
        const ExifDecodeResult mrw
            = mrw_internal::decode_mrw_native(file_bytes, store,
                                              options.exif.limits);
        record_exif_work(budget, exif, mrw);
        if (mrw.status != ExifDecodeStatus::Unsupported
            || mrw.entries_decoded > 0U) {
            any_exif = true;
            merge_exif_status(&exif.status, mrw.status);
            exif.entries_decoded += mrw.entries_decoded;
        }
    }
    if (!any_exif) {
        exif.status = ExifDecodeStatus::Unsupported;
    }
    if (!any_xmp) {
        xmp.status = XmpDecodeStatus::Unsupported;
    }

    if (!read_stopped(budget, store, exif, xmp, jumbf)) {
        exr = decode_exr_header(file_bytes, store, EntryFlags::None,
                                options.exr);
    }

    if (store.resource_limit_exceeded()) {
        exif.status       = ExifDecodeStatus::LimitExceeded;
        exif.limit_reason = store.arena().limit_exceeded()
                                ? ExifLimitReason::MaxArenaBytes
                                : ExifLimitReason::MaxTotalEntries;
        exr.status        = ExrDecodeStatus::LimitExceeded;
        jumbf.status      = JumbfDecodeStatus::LimitExceeded;
        xmp.status        = XmpDecodeStatus::LimitExceeded;
    }

    // If EXR decode succeeded, preserve "unsupported" EXIF/XMP statuses: EXR
    // metadata is a separate key space and may be the only metadata in file.
    result.exif  = exif;
    result.exr   = exr;
    result.jumbf = jumbf;
    result.xmp   = xmp;
    return result;
}

static void
record_decode_work(SimpleMetaResult& result, const detail::DecodeBudget& budget,
                   uint32_t passes) noexcept
{
    result.decode_work_bytes              = budget.work_bytes;
    result.decompressed_bytes             = budget.inflated_bytes;
    result.decode_passes                  = passes;
    result.jumbf.semantic_work_used       = budget.semantic_work_used;
    result.jumbf.cbor_key_path_bytes_used = budget.cbor_key_path_bytes_used;
    if (budget.stopped) {
        result.payload.status = PayloadStatus::LimitExceeded;
    }
}


SimpleMetaResult
simple_meta_read(std::span<const std::byte> file_bytes, MetaStore& store,
                 std::span<ContainerBlockRef> out_blocks,
                 std::span<ExifIfdRef> out_ifds, std::span<std::byte> payload,
                 std::span<uint32_t> payload_scratch_indices,
                 const SimpleMetaDecodeOptions& options) noexcept
{
    detail::DecodeBudget budget(options.payload.limits);
    const ScanResult scan = scan_auto(file_bytes, out_blocks);
    SimpleMetaResult result
        = decode_scanned_metadata(file_bytes, store, out_blocks, out_ifds,
                                  payload, payload_scratch_indices, options,
                                  scan, budget);
    record_decode_work(result, budget, 1U);
    return result;
}


SimpleMetaResult
simple_meta_read_growing(std::span<const std::byte> file_bytes,
                         MetaStore& store,
                         std::vector<ContainerBlockRef>& blocks,
                         std::vector<ExifIfdRef>& ifds,
                         std::vector<std::byte>& payload,
                         std::span<uint32_t> payload_scratch_indices,
                         const SimpleMetaDecodeOptions& options)
{
    return detail::simple_meta_read_growing_tracked(file_bytes, store, blocks,
                                                    ifds, payload,
                                                    payload_scratch_indices,
                                                    options, nullptr);
}

SimpleMetaResult
detail::simple_meta_read_growing_tracked(
    std::span<const std::byte> file_bytes, MetaStore& store,
    std::vector<ContainerBlockRef>& blocks, std::vector<ExifIfdRef>& ifds,
    std::vector<std::byte>& payload,
    std::span<uint32_t> payload_scratch_indices,
    const SimpleMetaDecodeOptions& options,
    detail::XmpPacketReadState* sidecars)
{
    return simple_meta_read_growing_selected(file_bytes, store, blocks, ifds,
                                             payload, payload_scratch_indices,
                                             options, sidecars, nullptr);
}

SimpleMetaResult
detail::simple_meta_read_growing_selected(
    std::span<const std::byte> file_bytes, MetaStore& store,
    std::vector<ContainerBlockRef>& blocks, std::vector<ExifIfdRef>& ifds,
    std::vector<std::byte>& payload,
    std::span<uint32_t> payload_scratch_indices,
    const SimpleMetaDecodeOptions& options,
    detail::XmpPacketReadState* sidecars, ExcludeMetadataBlock exclude)
{
    constexpr uint32_t kMaxDecodePasses = 4U;
    const PayloadLimits& limits         = options.payload.limits;
    const uint32_t max_blocks           = detail::block_limit(limits);
    const uint32_t max_ifds = std::min(options.exif.limits.max_ifds != 0U
                                           ? options.exif.limits.max_ifds
                                           : ExifDecodeLimits {}.max_ifds,
                                       kMaxContainerBlocks);
    const uint64_t max_payload = std::min<uint64_t>(
        limits.max_output_bytes != 0U ? limits.max_output_bytes
                                      : PayloadLimits {}.max_output_bytes,
        std::min<uint64_t>(payload.max_size(), UINT32_MAX));
    detail::DecodeBudget budget(limits);
    SimpleMetaResult result;
    ScanResult scan = scan_auto(file_bytes, blocks);
    if ((scan.status == ScanStatus::Ok
         || scan.status == ScanStatus::OutputTruncated)
        && scan.needed > blocks.size() && scan.needed <= max_blocks) {
        blocks.resize(scan.needed);
        scan = scan_auto(file_bytes, blocks);
    }
    if (scan.status == ScanStatus::LimitExceeded || scan.needed > max_blocks
        || scan.status == ScanStatus::OutputTruncated) {
        result.scan           = scan;
        result.scan.status    = ScanStatus::LimitExceeded;
        result.payload.status = PayloadStatus::LimitExceeded;
        return result;
    }
    if (exclude && scan.status == ScanStatus::Ok) {
        uint32_t kept = 0U;
        for (uint32_t i = 0U; i < scan.written; ++i) {
            if (exclude(file_bytes, blocks[i]))
                continue;
            if (kept != i)
                blocks[kept] = blocks[i];
            ++kept;
        }
        scan.written = kept;
        scan.needed  = kept;
    }
    for (uint32_t pass = 1U; pass <= kMaxDecodePasses; ++pass) {
        MetaStore trial = store;
        // Failed sizing passes own a different arena and scratch buffer.
        // Only the last pass can describe the returned store.
        if (sidecars)
            *sidecars = {};
        result = decode_scanned_metadata(file_bytes, trial, blocks, ifds,
                                         payload, payload_scratch_indices,
                                         options, scan, budget, sidecars);
        record_decode_work(result, budget, pass);
        // The fixed-buffer API treats an empty IFD span as a size query.
        // The growing overload must also honor that successful sizing result.
        const bool grow_ifds = (result.exif.status
                                    == ExifDecodeStatus::OutputTruncated
                                || result.exif.status == ExifDecodeStatus::Ok)
                               && result.exif.ifds_needed > ifds.size();
        const bool grow_payload = result.payload.status
                                      == PayloadStatus::OutputTruncated
                                  && result.payload.needed > payload.size();
        if (result.payload.status == PayloadStatus::LimitExceeded
            || result.exif.status == ExifDecodeStatus::LimitExceeded
            || result.xmp.status == XmpDecodeStatus::LimitExceeded
            || result.exr.status == ExrDecodeStatus::LimitExceeded
            || result.jumbf.status == JumbfDecodeStatus::LimitExceeded
            || (!grow_ifds && !grow_payload)) {
            store = std::move(trial);
            return result;
        }
        if (pass == kMaxDecodePasses
            || (grow_ifds && result.exif.ifds_needed > max_ifds)
            || (grow_payload && result.payload.needed > max_payload)) {
            if (grow_ifds)
                result.exif.status = ExifDecodeStatus::LimitExceeded;
            if (grow_payload)
                result.payload.status = PayloadStatus::LimitExceeded;
            return result;
        }
        if (grow_ifds)
            ifds.resize(result.exif.ifds_needed);
        if (grow_payload)
            payload.resize(static_cast<size_t>(result.payload.needed));
    }
    return result;
}


SimpleMetaResult
simple_meta_read(std::span<const std::byte> file_bytes, MetaStore& store,
                 std::span<ContainerBlockRef> out_blocks,
                 std::span<ExifIfdRef> out_ifds, std::span<std::byte> payload,
                 std::span<uint32_t> payload_scratch_indices,
                 const ExifDecodeOptions& exif_options,
                 const PayloadOptions& payload_options) noexcept
{
    SimpleMetaDecodeOptions options;
    options.exif    = exif_options;
    options.payload = payload_options;
    return simple_meta_read(file_bytes, store, out_blocks, out_ifds, payload,
                            payload_scratch_indices, options);
}

}  // namespace openmeta
