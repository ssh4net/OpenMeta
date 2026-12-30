// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exif_tag_names.h"
#include "openmeta/exif_tiff_decode.h"
#include "openmeta/meta_edit.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/simple_meta.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static std::string_view arena_string(const ByteArena& arena,
                                         const MetaValue& value) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(value.data.span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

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


    static void append_classic_ifd_entry_le(std::vector<std::byte>* out,
                                            uint16_t tag, uint16_t type,
                                            uint32_t count,
                                            uint32_t value_or_offset)
    {
        append_u16le(out, tag);
        append_u16le(out, type);
        append_u32le(out, count);
        append_u32le(out, value_or_offset);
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


    static void write_u32le_at(std::vector<std::byte>* out, size_t off,
                               uint32_t v)
    {
        ASSERT_TRUE(out);
        ASSERT_GE(out->size(), off + 4U);
        (*out)[off + 0] = std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) };
        (*out)[off + 1] = std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) };
        (*out)[off + 2] = std::byte { static_cast<uint8_t>((v >> 16) & 0xFF) };
        (*out)[off + 3] = std::byte { static_cast<uint8_t>((v >> 24) & 0xFF) };
    }

    static void write_u32be_at(std::vector<std::byte>* out, size_t off,
                               uint32_t v)
    {
        ASSERT_TRUE(out);
        ASSERT_GE(out->size(), off + 4U);
        (*out)[off + 0] = std::byte { static_cast<uint8_t>((v >> 24) & 0xFF) };
        (*out)[off + 1] = std::byte { static_cast<uint8_t>((v >> 16) & 0xFF) };
        (*out)[off + 2] = std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) };
        (*out)[off + 3] = std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) };
    }


    static void write_u16le_at(std::vector<std::byte>* out, size_t off,
                               uint16_t v)
    {
        ASSERT_TRUE(out);
        ASSERT_GE(out->size(), off + 2U);
        (*out)[off + 0] = std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) };
        (*out)[off + 1] = std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) };
    }

    static void write_u16be_at(std::vector<std::byte>* out, size_t off,
                               uint16_t v)
    {
        ASSERT_TRUE(out);
        ASSERT_GE(out->size(), off + 2U);
        (*out)[off + 0] = std::byte { static_cast<uint8_t>((v >> 8) & 0xFF) };
        (*out)[off + 1] = std::byte { static_cast<uint8_t>((v >> 0) & 0xFF) };
    }


    struct MakerNoteCallbackState final {
        std::span<const std::byte> bytes;
        uint32_t calls = 0U;
        uint64_t forbidden_begin = UINT64_MAX;
        bool touched_forbidden = false;
    };


    static RandomAccessIoResult
    maker_note_read_at(void* context, uint64_t offset,
                       std::span<std::byte> destination) noexcept
    {
        MakerNoteCallbackState* state = static_cast<MakerNoteCallbackState*>(
            context);
        state->calls += 1U;
        if (offset > state->bytes.size()
            || destination.size() > state->bytes.size() - offset) {
            return RandomAccessIoResult { RandomAccessIoCode::Ok, 0U };
        }
        const uint64_t request_end = offset
                                     + static_cast<uint64_t>(destination.size());
        if (state->forbidden_begin != UINT64_MAX
            && !destination.empty() && request_end > state->forbidden_begin) {
            state->touched_forbidden = true;
            return RandomAccessIoResult { RandomAccessIoCode::IoError, 0U };
        }
        if (!destination.empty()) {
            std::memcpy(destination.data(),
                        state->bytes.data() + static_cast<size_t>(offset),
                        destination.size());
        }
        return RandomAccessIoResult {
            RandomAccessIoCode::Ok, static_cast<uint64_t>(destination.size())
        };
    }


    static ExifRandomAccessDecodeResult decode_makernote_callback(
        std::span<const std::byte> tiff, MetaStore& store,
        const RandomAccessReadLimits& limits = RandomAccessReadLimits {},
        size_t value_capacity = 4096U, size_t read_window_capacity = 64U,
        uint64_t minimum_read_bytes             = 64U,
        uint64_t forbidden_begin                = UINT64_MAX,
        bool* touched_forbidden_out             = nullptr,
        std::byte scratch_initial_value         = std::byte { 0 },
        const ExifDecodeOptions* decode_options = nullptr) noexcept
    {
        MakerNoteCallbackState state;
        state.bytes = tiff;
        state.forbidden_begin = forbidden_begin;
        const RandomAccessSource source
            = make_callback_random_access_source(tiff.size(), &state,
                                                 maker_note_read_at);
        std::array<std::byte, 4096> read_window_storage {};
        std::array<std::byte, 16384> value_scratch {};
        read_window_storage.fill(scratch_initial_value);
        value_scratch.fill(scratch_initial_value);
        ExifRandomAccessScratch scratch;
        scratch.read_window = std::span<std::byte>(read_window_storage).first(
            read_window_capacity);
        scratch.value = std::span<std::byte>(value_scratch).first(value_capacity);
        scratch.window_options.minimum_read_bytes = minimum_read_bytes;
        ExifDecodeOptions options = decode_options ? *decode_options
                                                   : ExifDecodeOptions {};
        options.decode_makernote = true;
        std::array<ExifIfdRef, 16> ifds {};
        const ExifRandomAccessDecodeResult result
            = decode_exif_tiff_random_access(
                make_random_access_source_range(source), store, ifds, scratch,
                options, limits);
        if (touched_forbidden_out) {
            *touched_forbidden_out = state.touched_forbidden;
        }
        return result;
    }

    static ExifRandomAccessDecodeResult
    decode_makernote_callback_with_poisoned_scratch(
        std::span<const std::byte> tiff, MetaStore& store,
        size_t value_capacity = 4096U,
        size_t read_window_capacity = 16U,
        uint64_t minimum_read_bytes = 16U) noexcept
    {
        return decode_makernote_callback(
            tiff, store, RandomAccessReadLimits {}, value_capacity,
            read_window_capacity, minimum_read_bytes, UINT64_MAX, nullptr,
            std::byte { 0xA5 });
    }

    static uint8_t sony_encipher_byte(uint8_t b) noexcept
    {
        if (b >= 249U) {
            return b;
        }
        const uint32_t m  = 249U;
        const uint32_t x  = b;
        const uint32_t x2 = (x * x) % m;
        const uint32_t x3 = (x2 * x) % m;
        return static_cast<uint8_t>(x3);
    }


    static MetaKeyView exif_key(std::string_view ifd, uint16_t tag)
    {
        MetaKeyView key;
        key.kind              = MetaKeyKind::ExifTag;
        key.data.exif_tag.ifd = ifd;
        key.data.exif_tag.tag = tag;
        return key;
    }

    static const Entry* find_entry(const MetaStore& store,
                                   std::string_view ifd, uint16_t tag)
    {
        const std::span<const EntryId> ids = store.find_all(exif_key(ifd, tag));
        if (ids.size() != 1U) {
            return nullptr;
        }
        return &store.entry(ids[0]);
    }

    static bool copy_i16_array(const MetaStore& store, const Entry& entry,
                               std::span<int16_t> destination) noexcept
    {
        if (entry.value.kind != MetaValueKind::Array
            || entry.value.elem_type != MetaElementType::I16
            || entry.value.count > destination.size()) {
            return false;
        }
        const std::span<const std::byte> raw = store.arena().span(
            entry.value.data.span);
        const size_t byte_count = static_cast<size_t>(entry.value.count)
                                  * sizeof(int16_t);
        if (raw.size() != byte_count) {
            return false;
        }
        if (byte_count != 0U) {
            std::memcpy(destination.data(), raw.data(), byte_count);
        }
        return true;
    }

    static bool read_i16_array_element(const MetaStore& store,
                                       const Entry& entry, uint32_t index,
                                       int16_t* out) noexcept
    {
        if (!out || entry.value.kind != MetaValueKind::Array
            || entry.value.elem_type != MetaElementType::I16
            || index >= entry.value.count) {
            return false;
        }
        const std::span<const std::byte> raw = store.arena().span(
            entry.value.data.span);
        const size_t byte_count = static_cast<size_t>(entry.value.count)
                                  * sizeof(int16_t);
        if (raw.size() != byte_count) {
            return false;
        }
        std::memcpy(out, raw.data() + size_t(index) * sizeof(int16_t),
                    sizeof(int16_t));
        return true;
    }

    static bool read_u16le_at(std::span<const std::byte> bytes, size_t off,
                              uint16_t* out) noexcept
    {
        if (!out || off + 2U > bytes.size()) {
            return false;
        }
        const uint16_t b0 = static_cast<uint16_t>(bytes[off + 0]);
        const uint16_t b1 = static_cast<uint16_t>(bytes[off + 1]);
        *out              = static_cast<uint16_t>(b0 | (b1 << 8));
        return true;
    }

    static bool read_u32le_at(std::span<const std::byte> bytes, size_t off,
                              uint32_t* out) noexcept
    {
        if (!out || off + 4U > bytes.size()) {
            return false;
        }
        const uint32_t b0 = static_cast<uint32_t>(bytes[off + 0]);
        const uint32_t b1 = static_cast<uint32_t>(bytes[off + 1]);
        const uint32_t b2 = static_cast<uint32_t>(bytes[off + 2]);
        const uint32_t b3 = static_cast<uint32_t>(bytes[off + 3]);
        *out              = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        return true;
    }

    static bool patch_sony_makernote_value_offset_in_tiff(
        std::vector<std::byte>* tiff) noexcept
    {
        if (!tiff || tiff->size() < 8U) {
            return false;
        }
        const std::span<const std::byte> bytes(tiff->data(), tiff->size());
        if (bytes[0] != std::byte { 'I' } || bytes[1] != std::byte { 'I' }) {
            return false;
        }

        uint32_t ifd0_off = 0;
        if (!read_u32le_at(bytes, 4, &ifd0_off)) {
            return false;
        }
        if (ifd0_off + 2U > bytes.size()) {
            return false;
        }
        uint16_t ifd0_count = 0;
        if (!read_u16le_at(bytes, ifd0_off, &ifd0_count) || ifd0_count == 0) {
            return false;
        }

        uint32_t exif_ifd_off            = 0;
        const size_t ifd0_entries_off    = size_t(ifd0_off) + 2U;
        const size_t ifd0_entries_bytes  = size_t(ifd0_count) * 12U;
        const size_t ifd0_entries_needed = ifd0_entries_off
                                           + ifd0_entries_bytes;
        if (ifd0_entries_needed > bytes.size()) {
            return false;
        }

        for (uint16_t i = 0; i < ifd0_count; ++i) {
            const size_t eoff = ifd0_entries_off + size_t(i) * 12U;
            uint16_t tag      = 0;
            if (!read_u16le_at(bytes, eoff + 0, &tag)) {
                return false;
            }
            if (tag == 0x8769) {  // ExifIFDPointer
                if (!read_u32le_at(bytes, eoff + 8, &exif_ifd_off)) {
                    return false;
                }
                break;
            }
        }
        if (exif_ifd_off == 0 || exif_ifd_off + 2U > bytes.size()) {
            return false;
        }

        uint16_t exif_count = 0;
        if (!read_u16le_at(bytes, exif_ifd_off, &exif_count)
            || exif_count == 0) {
            return false;
        }

        uint32_t maker_note_off          = 0;
        const size_t exif_entries_off    = size_t(exif_ifd_off) + 2U;
        const size_t exif_entries_bytes  = size_t(exif_count) * 12U;
        const size_t exif_entries_needed = exif_entries_off
                                           + exif_entries_bytes;
        if (exif_entries_needed > bytes.size()) {
            return false;
        }

        for (uint16_t i = 0; i < exif_count; ++i) {
            const size_t eoff = exif_entries_off + size_t(i) * 12U;
            uint16_t tag      = 0;
            if (!read_u16le_at(bytes, eoff + 0, &tag)) {
                return false;
            }
            if (tag == 0x927C) {  // MakerNote
                if (!read_u32le_at(bytes, eoff + 8, &maker_note_off)) {
                    return false;
                }
                break;
            }
        }
        if (maker_note_off == 0 || maker_note_off + 18U > bytes.size()) {
            return false;
        }

        // Sony MakerNote: out-of-line value offsets are absolute (relative to
        // the outer TIFF stream). Our test MakerNote consists of:
        //   u16(entry_count=1) + IFD entry(12) + next_ifd(4) + payload...
        // so the payload starts at +18 bytes.
        const uint32_t value_off_abs = maker_note_off + 18U;
        const size_t patch_off       = size_t(maker_note_off) + 10U;
        if (patch_off + 4U > tiff->size()) {
            return false;
        }
        (*tiff)[patch_off + 0]
            = std::byte { static_cast<uint8_t>((value_off_abs >> 0) & 0xFF) };
        (*tiff)[patch_off + 1]
            = std::byte { static_cast<uint8_t>((value_off_abs >> 8) & 0xFF) };
        (*tiff)[patch_off + 2]
            = std::byte { static_cast<uint8_t>((value_off_abs >> 16) & 0xFF) };
        (*tiff)[patch_off + 3]
            = std::byte { static_cast<uint8_t>((value_off_abs >> 24) & 0xFF) };
        return true;
    }

    static bool patch_makernote_count_in_tiff(std::vector<std::byte>* tiff,
                                              uint32_t new_count) noexcept
    {
        if (!tiff || tiff->size() < 8U) {
            return false;
        }
        const std::span<const std::byte> bytes(tiff->data(), tiff->size());
        if (bytes[0] != std::byte { 'I' } || bytes[1] != std::byte { 'I' }) {
            return false;
        }

        uint32_t ifd0_off = 0;
        if (!read_u32le_at(bytes, 4, &ifd0_off)) {
            return false;
        }
        if (ifd0_off + 2U > bytes.size()) {
            return false;
        }
        uint16_t ifd0_count = 0;
        if (!read_u16le_at(bytes, ifd0_off, &ifd0_count) || ifd0_count == 0) {
            return false;
        }

        uint32_t exif_ifd_off            = 0;
        const size_t ifd0_entries_off    = size_t(ifd0_off) + 2U;
        const size_t ifd0_entries_bytes  = size_t(ifd0_count) * 12U;
        const size_t ifd0_entries_needed = ifd0_entries_off
                                           + ifd0_entries_bytes;
        if (ifd0_entries_needed > bytes.size()) {
            return false;
        }

        for (uint16_t i = 0; i < ifd0_count; ++i) {
            const size_t eoff = ifd0_entries_off + size_t(i) * 12U;
            uint16_t tag      = 0;
            if (!read_u16le_at(bytes, eoff + 0, &tag)) {
                return false;
            }
            if (tag == 0x8769) {  // ExifIFDPointer
                if (!read_u32le_at(bytes, eoff + 8, &exif_ifd_off)) {
                    return false;
                }
                break;
            }
        }
        if (exif_ifd_off == 0 || exif_ifd_off + 2U > bytes.size()) {
            return false;
        }

        uint16_t exif_count = 0;
        if (!read_u16le_at(bytes, exif_ifd_off, &exif_count)
            || exif_count == 0) {
            return false;
        }

        const size_t exif_entries_off    = size_t(exif_ifd_off) + 2U;
        const size_t exif_entries_bytes  = size_t(exif_count) * 12U;
        const size_t exif_entries_needed = exif_entries_off
                                           + exif_entries_bytes;
        if (exif_entries_needed > bytes.size()) {
            return false;
        }

        for (uint16_t i = 0; i < exif_count; ++i) {
            const size_t eoff = exif_entries_off + size_t(i) * 12U;
            uint16_t tag      = 0;
            if (!read_u16le_at(bytes, eoff + 0, &tag)) {
                return false;
            }
            if (tag == 0x927C) {  // MakerNote
                write_u32le_at(tiff, eoff + 4, new_count);
                return true;
            }
        }

        return false;
    }


    static std::vector<std::byte>
    make_test_tiff_with_makernote(std::string_view make,
                                  std::span<const std::byte> maker_note,
                                  bool repeat_note = false)
    {
        // The optional second MakerNote entry shares the original value.
        const uint32_t ifd0_off       = 8;
        const uint32_t ifd0_entry_cnt = 2;
        const uint32_t ifd0_size      = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off       = ifd0_off + ifd0_size;
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t exif_ifd_off   = make_off + make_count;
        const uint32_t exif_entry_cnt   = repeat_note ? 2U : 1U;
        const uint32_t exif_ifd_size  = 2U + exif_entry_cnt * 12U + 4U;
        const uint32_t maker_note_off = exif_ifd_off + exif_ifd_size;
        const uint32_t maker_note_count = (maker_note.size() > UINT32_MAX)
                                              ? UINT32_MAX
                                              : static_cast<uint32_t>(
                                                    maker_note.size());

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, ifd0_off);

        // IFD0.
        append_u16le(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));

        // Make (0x010F) ASCII at make_off.
        append_u16le(&tiff, 0x010F);
        append_u16le(&tiff, 2);
        append_u32le(&tiff, make_count);
        append_u32le(&tiff, make_off);

        // ExifIFDPointer (0x8769) LONG -> exif_ifd_off.
        append_u16le(&tiff, 0x8769);
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, exif_ifd_off);

        append_u32le(&tiff, 0);  // next IFD

        EXPECT_EQ(tiff.size(), make_off);
        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), exif_ifd_off);

        // ExifIFD.
        append_u16le(&tiff, static_cast<uint16_t>(exif_entry_cnt));

        // MakerNote (0x927C) UNDEFINED bytes at maker_note_off.
        for (uint32_t i = 0; i < exif_entry_cnt; ++i) {
            append_u16le(&tiff, 0x927C);
            append_u16le(&tiff, 7);
            append_u32le(&tiff, maker_note_count);
            append_u32le(&tiff, maker_note_off);
        }

        append_u32le(&tiff, 0);  // next IFD

        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());

        return tiff;
    }


    static std::vector<std::byte>
    make_big_endian_tiff_with_little_endian_canon_makernote(
        std::span<const std::byte> maker_note)
    {
        const uint32_t ifd0_off         = 8U;
        const uint32_t ifd0_entry_cnt   = 2U;
        const uint32_t ifd0_size        = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off         = ifd0_off + ifd0_size;
        constexpr std::string_view make = "Canon";
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t exif_ifd_off   = make_off + make_count;
        const uint32_t maker_note_off = exif_ifd_off + 2U + 12U + 4U;

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "MM");
        append_u16be(&tiff, 42U);
        append_u32be(&tiff, ifd0_off);

        append_u16be(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));
        append_u16be(&tiff, 0x010FU);
        append_u16be(&tiff, 2U);
        append_u32be(&tiff, make_count);
        append_u32be(&tiff, make_off);
        append_u16be(&tiff, 0x8769U);
        append_u16be(&tiff, 4U);
        append_u32be(&tiff, 1U);
        append_u32be(&tiff, exif_ifd_off);
        append_u32be(&tiff, 0U);

        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0U });
        EXPECT_EQ(tiff.size(), exif_ifd_off);

        append_u16be(&tiff, 1U);
        append_u16be(&tiff, 0x927CU);
        append_u16be(&tiff, 7U);
        append_u32be(&tiff, static_cast<uint32_t>(maker_note.size()));
        append_u32be(&tiff, maker_note_off);
        append_u32be(&tiff, 0U);
        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());
        return tiff;
    }

    static std::vector<std::byte>
    make_test_tiff_with_makernote_and_large_ifd0_value(
        std::string_view make, std::span<const std::byte> maker_note,
        uint32_t large_value_bytes)
    {
        const uint32_t ifd0_off       = 8U;
        const uint32_t ifd0_entry_cnt = 3U;
        const uint32_t ifd0_size      = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off       = ifd0_off + ifd0_size;
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t large_value_off = make_off + make_count;
        const uint32_t exif_ifd_off    = large_value_off + large_value_bytes;
        const uint32_t exif_entry_cnt  = 1U;
        const uint32_t exif_ifd_size   = 2U + exif_entry_cnt * 12U + 4U;
        const uint32_t maker_note_off  = exif_ifd_off + exif_ifd_size;

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, ifd0_off);

        append_u16le(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));
        append_u16le(&tiff, 0x010FU);
        append_u16le(&tiff, 2U);
        append_u32le(&tiff, make_count);
        append_u32le(&tiff, make_off);
        append_u16le(&tiff, 0x8769U);
        append_u16le(&tiff, 4U);
        append_u32le(&tiff, 1U);
        append_u32le(&tiff, exif_ifd_off);
        append_u16le(&tiff, 0xC001U);
        append_u16le(&tiff, 7U);
        append_u32le(&tiff, large_value_bytes);
        append_u32le(&tiff, large_value_off);
        append_u32le(&tiff, 0U);

        EXPECT_EQ(tiff.size(), make_off);
        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0U });
        EXPECT_EQ(tiff.size(), large_value_off);
        tiff.resize(tiff.size() + large_value_bytes, std::byte { 0U });
        EXPECT_EQ(tiff.size(), exif_ifd_off);

        append_u16le(&tiff, static_cast<uint16_t>(exif_entry_cnt));
        append_u16le(&tiff, 0x927CU);
        append_u16le(&tiff, 7U);
        append_u32le(&tiff, static_cast<uint32_t>(maker_note.size()));
        append_u32le(&tiff, maker_note_off);
        append_u32le(&tiff, 0U);
        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());
        return tiff;
    }

    static std::vector<std::byte>
    make_test_tiff_with_makernote_and_trailing_exif_tag(
        std::string_view make, std::span<const std::byte> maker_note)
    {
        const uint32_t ifd0_off       = 8U;
        const uint32_t ifd0_entry_cnt = 2U;
        const uint32_t ifd0_size      = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off       = ifd0_off + ifd0_size;
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t exif_ifd_off   = make_off + make_count;
        const uint32_t exif_entry_cnt = 2U;
        const uint32_t exif_ifd_size  = 2U + exif_entry_cnt * 12U + 4U;
        const uint32_t maker_note_off = exif_ifd_off + exif_ifd_size;
        const uint32_t maker_note_count = static_cast<uint32_t>(
            maker_note.size());

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, ifd0_off);

        append_u16le(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));
        append_u16le(&tiff, 0x010FU);
        append_u16le(&tiff, 2U);
        append_u32le(&tiff, make_count);
        append_u32le(&tiff, make_off);
        append_u16le(&tiff, 0x8769U);
        append_u16le(&tiff, 4U);
        append_u32le(&tiff, 1U);
        append_u32le(&tiff, exif_ifd_off);
        append_u32le(&tiff, 0U);

        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0U });
        EXPECT_EQ(tiff.size(), exif_ifd_off);

        append_u16le(&tiff, static_cast<uint16_t>(exif_entry_cnt));
        append_u16le(&tiff, 0x927CU);
        append_u16le(&tiff, 7U);
        append_u32le(&tiff, maker_note_count);
        append_u32le(&tiff, maker_note_off);
        append_u16le(&tiff, 0xA001U);
        append_u16le(&tiff, 3U);
        append_u32le(&tiff, 1U);
        append_u16le(&tiff, 1U);
        append_u16le(&tiff, 0U);
        append_u32le(&tiff, 0U);

        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());
        return tiff;
    }

    static std::vector<std::byte>
    make_test_tiff_with_makernote_big_endian_parent(
        std::string_view make, std::span<const std::byte> maker_note)
    {
        const uint32_t ifd0_off       = 8;
        const uint32_t ifd0_entry_cnt = 2;
        const uint32_t ifd0_size      = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off       = ifd0_off + ifd0_size;
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t exif_ifd_off   = make_off + make_count;
        const uint32_t exif_entry_cnt = 1;
        const uint32_t exif_ifd_size  = 2U + exif_entry_cnt * 12U + 4U;
        const uint32_t maker_note_off = exif_ifd_off + exif_ifd_size;
        const uint32_t maker_note_count = (maker_note.size() > UINT32_MAX)
                                              ? UINT32_MAX
                                              : static_cast<uint32_t>(
                                                    maker_note.size());

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "MM");
        append_u16be(&tiff, 42);
        append_u32be(&tiff, ifd0_off);

        append_u16be(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));

        append_u16be(&tiff, 0x010F);
        append_u16be(&tiff, 2);
        append_u32be(&tiff, make_count);
        append_u32be(&tiff, make_off);

        append_u16be(&tiff, 0x8769);
        append_u16be(&tiff, 4);
        append_u32be(&tiff, 1);
        append_u32be(&tiff, exif_ifd_off);

        append_u32be(&tiff, 0);

        EXPECT_EQ(tiff.size(), make_off);
        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), exif_ifd_off);

        append_u16be(&tiff, static_cast<uint16_t>(exif_entry_cnt));
        append_u16be(&tiff, 0x927C);
        append_u16be(&tiff, 7);
        append_u32be(&tiff, maker_note_count);
        append_u32be(&tiff, maker_note_off);
        append_u32be(&tiff, 0);

        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());
        return tiff;
    }

    static std::vector<std::byte> make_test_tiff_with_makernote_and_model(
        std::string_view make, std::string_view model,
        std::span<const std::byte> maker_note)
    {
        // TIFF header (8 bytes) + IFD0 (3 entries: Make, Model, ExifIFDPointer)
        // + Make string + Model string + ExifIFD (1 entry) + MakerNote bytes.
        const uint32_t ifd0_off       = 8;
        const uint32_t ifd0_entry_cnt = 3;
        const uint32_t ifd0_size      = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off       = ifd0_off + ifd0_size;
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t model_off      = make_off + make_count;
        const uint32_t model_count  = static_cast<uint32_t>(model.size() + 1U);
        const uint32_t exif_ifd_off = model_off + model_count;
        const uint32_t exif_entry_cnt   = 1;
        const uint32_t exif_ifd_size    = 2U + exif_entry_cnt * 12U + 4U;
        const uint32_t maker_note_off   = exif_ifd_off + exif_ifd_size;
        const uint32_t maker_note_count = (maker_note.size() > UINT32_MAX)
                                              ? UINT32_MAX
                                              : static_cast<uint32_t>(
                                                    maker_note.size());

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42);
        append_u32le(&tiff, ifd0_off);

        // IFD0.
        append_u16le(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));

        // Make (0x010F) ASCII at make_off.
        append_u16le(&tiff, 0x010F);
        append_u16le(&tiff, 2);
        append_u32le(&tiff, make_count);
        append_u32le(&tiff, make_off);

        // Model (0x0110) ASCII at model_off.
        append_u16le(&tiff, 0x0110);
        append_u16le(&tiff, 2);
        append_u32le(&tiff, model_count);
        append_u32le(&tiff, model_off);

        // ExifIFDPointer (0x8769) LONG -> exif_ifd_off.
        append_u16le(&tiff, 0x8769);
        append_u16le(&tiff, 4);
        append_u32le(&tiff, 1);
        append_u32le(&tiff, exif_ifd_off);

        append_u32le(&tiff, 0);  // next IFD

        EXPECT_EQ(tiff.size(), make_off);
        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), model_off);
        append_bytes(&tiff, model);
        tiff.push_back(std::byte { 0 });

        EXPECT_EQ(tiff.size(), exif_ifd_off);

        // ExifIFD.
        append_u16le(&tiff, static_cast<uint16_t>(exif_entry_cnt));

        // MakerNote (0x927C) UNDEFINED bytes at maker_note_off.
        append_u16le(&tiff, 0x927C);
        append_u16le(&tiff, 7);
        append_u32le(&tiff, maker_note_count);
        append_u32le(&tiff, maker_note_off);

        append_u32le(&tiff, 0);  // next IFD

        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());

        return tiff;
    }

    static std::vector<std::byte>
    make_test_tiff_with_duplicate_models_and_makernote(
        std::string_view make, std::string_view model_a,
        std::string_view model_b, std::span<const std::byte> maker_note)
    {
        const uint32_t ifd0_off       = 8U;
        const uint32_t ifd0_entry_cnt = 4U;
        const uint32_t ifd0_size      = 2U + ifd0_entry_cnt * 12U + 4U;
        const uint32_t make_off       = ifd0_off + ifd0_size;
        const uint32_t make_count     = static_cast<uint32_t>(make.size() + 1U);
        const uint32_t model_a_off    = make_off + make_count;
        const uint32_t model_a_count  = static_cast<uint32_t>(model_a.size()
                                                              + 1U);
        const uint32_t model_b_off    = model_a_off + model_a_count;
        const uint32_t model_b_count  = static_cast<uint32_t>(model_b.size()
                                                              + 1U);
        const uint32_t exif_ifd_off   = model_b_off + model_b_count;
        const uint32_t maker_note_off = exif_ifd_off + 18U;

        std::vector<std::byte> tiff;
        append_bytes(&tiff, "II");
        append_u16le(&tiff, 42U);
        append_u32le(&tiff, ifd0_off);
        append_u16le(&tiff, static_cast<uint16_t>(ifd0_entry_cnt));
        append_u16le(&tiff, 0x010FU);
        append_u16le(&tiff, 2U);
        append_u32le(&tiff, make_count);
        append_u32le(&tiff, make_off);
        append_u16le(&tiff, 0x0110U);
        append_u16le(&tiff, 2U);
        append_u32le(&tiff, model_a_count);
        append_u32le(&tiff, model_a_off);
        append_u16le(&tiff, 0x0110U);
        append_u16le(&tiff, 2U);
        append_u32le(&tiff, model_b_count);
        append_u32le(&tiff, model_b_off);
        append_u16le(&tiff, 0x8769U);
        append_u16le(&tiff, 4U);
        append_u32le(&tiff, 1U);
        append_u32le(&tiff, exif_ifd_off);
        append_u32le(&tiff, 0U);

        EXPECT_EQ(tiff.size(), make_off);
        append_bytes(&tiff, make);
        tiff.push_back(std::byte { 0U });
        EXPECT_EQ(tiff.size(), model_a_off);
        append_bytes(&tiff, model_a);
        tiff.push_back(std::byte { 0U });
        EXPECT_EQ(tiff.size(), model_b_off);
        append_bytes(&tiff, model_b);
        tiff.push_back(std::byte { 0U });
        EXPECT_EQ(tiff.size(), exif_ifd_off);

        append_u16le(&tiff, 1U);
        append_u16le(&tiff, 0x927CU);
        append_u16le(&tiff, 7U);
        append_u32le(&tiff, static_cast<uint32_t>(maker_note.size()));
        append_u32le(&tiff, maker_note_off);
        append_u32le(&tiff, 0U);
        EXPECT_EQ(tiff.size(), maker_note_off);
        tiff.insert(tiff.end(), maker_note.begin(), maker_note.end());
        return tiff;
    }


    static std::vector<std::byte> make_canon_makernote()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x12345678U);
        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_canon_makernote_unknown_main_tag()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x001F);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x00000001U);
        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_sony_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "SONY");

        // Classic IFD starting at offset 4, with offsets relative to the outer
        // TIFF stream (patched by the test after placement).
        append_u16le(&mn, 2);       // entry count
        append_u16le(&mn, 0x0102);  // Quality
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 1);       // count
        append_u32le(&mn, 7);       // value (inline)

        append_u16le(&mn, 0xB020);  // CreativeStyle
        append_u16le(&mn, 2);       // ASCII
        append_u32le(&mn, 9);       // count ("Standard\0")
        append_u32le(&mn, 0);       // value offset placeholder (absolute)

        append_u32le(&mn, 0);  // next IFD
        EXPECT_EQ(mn.size(), 34U);

        append_bytes(&mn, "Standard");
        mn.push_back(std::byte { 0 });
        return mn;
    }

    static std::vector<std::byte> make_sony_makernote_main_compat_tags()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "SONY");
        append_u16le(&mn, 8);  // entry count

        append_u16le(&mn, 0x201B);  // FocusMode / Sony_0x201b
        append_u16le(&mn, 1);       // BYTE
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        append_u16le(&mn, 0x201C);  // AFAreaModeSetting / Sony_0x201c
        append_u16le(&mn, 1);       // BYTE
        append_u32le(&mn, 1);
        append_u32le(&mn, 3);

        append_u16le(&mn, 0x201D);  // FlexibleSpotPosition / Sony_0x201d
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 2);
        append_u16le(&mn, 305);
        append_u16le(&mn, 170);

        append_u16le(&mn, 0x201E);  // AFPointSelected / Sony_0x201e
        append_u16le(&mn, 1);       // BYTE
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        append_u16le(&mn, 0x2021);  // AFTracking / Sony_0x2021
        append_u16le(&mn, 1);       // BYTE
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        append_u16le(&mn, 0x205C);  // StepCropShooting / Sony_0x205c
        append_u16le(&mn, 1);       // BYTE
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        append_u16le(&mn, 0xB042);  // FocusMode / Sony_0xb042
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        append_u16le(&mn, 0xB043);  // AFAreaMode / Sony_0xb043
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_minolta_makernote()
    {
        // Minolta/Konica-Minolta MakerNote is often a classic TIFF IFD.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0100);  // SceneMode
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, 1);       // count
        append_u32le(&mn, 13);      // value (inline)
        append_u32le(&mn, 0);       // next IFD
        return mn;
    }

    static std::vector<std::byte> make_minolta_makernote_image_size()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0103);  // MinoltaImageSize / Minolta_0x0103
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 1);       // count
        append_u16le(&mn, 3);       // value (inline)
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);  // next IFD
        return mn;
    }

    static std::vector<std::byte> make_motorola_makernote_custom_rendered()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x6420);  // CustomRendered / Motorola_0x6420
        append_u16le(&mn, 9);       // SLONG
        append_u32le(&mn, 1);       // count
        append_u32le(&mn, 0);       // value (inline)
        append_u32le(&mn, 0);       // next IFD
        return mn;
    }

    static std::vector<std::byte> make_minolta_makernote_with_binary_subdirs(
        bool normalized_5d = false)
    {
        static constexpr uint16_t kEntryCount = 3;
        static constexpr uint32_t kHeaderSize = 2U + kEntryCount * 12U + 4U;
        static constexpr uint32_t kCsOff      = kHeaderSize;
        static constexpr uint32_t kCs7dOff    = kCsOff + 16U;
        static constexpr uint32_t kCs5dOff    = kCs7dOff + 8U;

        std::vector<std::byte> mn;
        append_u16le(&mn, kEntryCount);

        append_u16le(&mn, 0x0001);  // CameraSettings
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, 4U);
        append_u32le(&mn, kCsOff);

        append_u16le(&mn, 0x0004);  // CameraSettings7D
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 4U);
        append_u32le(&mn, kCs7dOff);

        append_u16le(&mn, 0x0114);  // CameraSettings5D/A100
        append_u16le(&mn, normalized_5d ? 3U : 7U);
        append_u32le(&mn, normalized_5d ? 4U : 8U);
        append_u32le(&mn, kCs5dOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(kHeaderSize));

        append_u32le(&mn, 1U);
        append_u32le(&mn, 2U);
        append_u32le(&mn, 0x12345678U);
        append_u32le(&mn, 9U);

        append_u16le(&mn, 0x1111U);
        append_u16le(&mn, 0x2222U);
        append_u16le(&mn, 0x3333U);
        append_u16le(&mn, 0x4444U);

        if (normalized_5d) {
            append_u16le(&mn, 0x0102U);
            append_u16le(&mn, 0x0304U);
            append_u16le(&mn, 0x0506U);
            append_u16le(&mn, 0x0708U);
        } else {
            append_u16be(&mn, 0x0102U);
            append_u16be(&mn, 0x0304U);
            append_u16be(&mn, 0x0506U);
            append_u16be(&mn, 0x0708U);
        }
        return mn;
    }

    static std::vector<std::byte> make_minolta_tiff_with_binary_subdirs(
        bool normalized_5d = false)
    {
        const std::vector<std::byte> mn
            = make_minolta_makernote_with_binary_subdirs(normalized_5d);
        std::vector<std::byte> tiff
            = make_test_tiff_with_makernote("KONICA MINOLTA", mn);
        const uint32_t note_offset
            = static_cast<uint32_t>(tiff.size() - mn.size());
        // The standalone fixture uses base zero. Embedded Minolta values
        // use the enclosing TIFF base, including its complete prefix.
        const uint32_t local_offsets[3] = { 42U, 58U, 66U };
        for (uint32_t i = 0U; i < 3U; ++i) {
            write_u32le_at(&tiff, note_offset + 10U + 12U * i,
                           note_offset + local_offsets[i]);
        }
        return tiff;
    }


    static std::vector<std::byte> make_canon_camera_settings_makernote()
    {
        // Canon MakerNote with a single SHORT array tag (0x0001) stored
        // out-of-line, to exercise Canon BinaryData subdirectory decoding.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0001);  // CanonCameraSettings
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 3);       // count
        append_u32le(&mn, 18);      // value offset (MakerNote-relative)
        append_u32le(&mn, 0);       // next IFD
        EXPECT_EQ(mn.size(), 18U);
        append_u16le(&mn, 0);
        append_u16le(&mn, 11);
        append_u16le(&mn, 22);
        return mn;
    }

    static std::vector<std::byte>
    make_canon_camera_settings_makernote_adjusted_base()
    {
        // Canon MakerNote where the out-of-line value offset is not relative to
        // the MakerNote start, but to an adjusted base. This occurs in some
        // real-world Canon JPEGs where ExifTool reports:
        //   "Adjusted MakerNotes base by <N>".
        //
        // The value bytes are placed immediately after the IFD table (at +18),
        // but the offset field stores a larger value (50). The decoder should
        // infer a base shift so that base+50 == maker_note_off+18.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0001);  // CanonCameraSettings
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 3);       // count
        append_u32le(&mn, 50);      // value offset (adjusted base)
        append_u32le(&mn, 0);       // next IFD
        EXPECT_EQ(mn.size(), 18U);
        append_u16le(&mn, 0);
        append_u16le(&mn, 11);
        append_u16le(&mn, 22);
        return mn;
    }


    static std::vector<std::byte> make_canon_custom_functions2_makernote()
    {
        // Canon MakerNote with a minimal CustomFunctions2 blob (0x0099),
        // following the CanonCustom2 group record structure.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0099);  // CustomFunctions2
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, 8);       // count (32 bytes / 4)
        append_u32le(&mn, 18);      // value offset (MakerNote-relative)
        append_u32le(&mn, 0);       // next IFD
        EXPECT_EQ(mn.size(), 18U);

        // CanonCustom2 blob (32 bytes total):
        // u16 size, u16 reserved, u32 group_count, then 1 group with 1 entry.
        append_u16le(&mn, 32);
        append_u16le(&mn, 0);
        append_u32le(&mn, 1);   // group count
        append_u32le(&mn, 1);   // recNum
        append_u32le(&mn, 20);  // recLen (excludes recCount)
        append_u32le(&mn, 1);   // recCount
        append_u32le(&mn, 0x0101);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0);

        EXPECT_EQ(mn.size(), 18U + 32U);
        return mn;
    }

    static std::vector<std::byte>
    make_canon_custom_functions2_tag0103_makernote(uint32_t wire_count)
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0099);
        append_u16le(&mn, 4);
        const uint32_t payload_size = (wire_count <= 1U) ? 32U : 40U;
        append_u32le(&mn, payload_size / 4U);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);

        append_u16le(&mn, static_cast<uint16_t>(payload_size));
        append_u16le(&mn, 0);
        append_u32le(&mn, 1);
        append_u32le(&mn, 1);
        append_u32le(&mn, 16U + wire_count * 4U);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x0103);
        append_u32le(&mn, wire_count);
        append_u32le(&mn, 0U);
        if (wire_count > 1U) {
            for (uint32_t i = 1; i < wire_count; ++i) {
                append_u32le(&mn, i);
            }
        }

        EXPECT_EQ(mn.size(), 18U + payload_size);
        return mn;
    }

    static std::vector<std::byte>
    make_canon_custom_functions2_single_entry_makernote(
        uint32_t tag, std::span<const uint32_t> values)
    {
        const uint32_t wire_count = static_cast<uint32_t>(values.size());
        EXPECT_GT(wire_count, 0U);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0099);
        append_u16le(&mn, 4);
        const uint32_t payload_size = 28U + wire_count * 4U;
        append_u32le(&mn, payload_size / 4U);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);

        append_u16le(&mn, static_cast<uint16_t>(payload_size));
        append_u16le(&mn, 0);
        append_u32le(&mn, 1);
        append_u32le(&mn, 1);
        append_u32le(&mn, 16U + wire_count * 4U);
        append_u32le(&mn, 1);
        append_u32le(&mn, tag);
        append_u32le(&mn, wire_count);
        for (size_t i = 0; i < values.size(); ++i) {
            append_u32le(&mn, values[i]);
        }

        EXPECT_EQ(mn.size(), 18U + payload_size);
        return mn;
    }

    static std::vector<std::byte>
    make_canon_custom_functions_0x000f_makernote(uint32_t count)
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000f);
        append_u16le(&mn, 3);
        append_u32le(&mn, count);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);

        for (uint32_t i = 0; i < count; ++i) {
            append_u16le(&mn, static_cast<uint16_t>(i << 8));
        }

        EXPECT_EQ(mn.size(), 18U + count * 2U);
        return mn;
    }

    static std::vector<std::byte>
    make_canon_custom_functions_0x000f_with_size_header_makernote(
        uint32_t entries)
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000f);
        append_u16le(&mn, 3);
        append_u32le(&mn, entries + 1U);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);

        append_u16le(&mn, static_cast<uint16_t>((entries + 1U) * 2U));
        for (uint32_t i = 0; i < entries; ++i) {
            append_u16le(&mn, static_cast<uint16_t>(i << 8));
        }

        EXPECT_EQ(mn.size(), 18U + (entries + 1U) * 2U);
        return mn;
    }

    static std::vector<std::byte> make_canon_makernote_main_tag0038_bytes()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0038);
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        append_u32le(&mn, 0x00000008U);
        append_u32le(&mn, 0x0003EAE6U);
        return mn;
    }

    static std::vector<std::byte> make_canon_makernote_main_tag0038_long_bytes()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0038);
        append_u16le(&mn, 7);
        append_u32le(&mn, 76);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        append_u32le(&mn, 76U);
        append_bytes(&mn, "LP-E6NH");
        while (mn.size() < 18U + 76U) {
            mn.push_back(std::byte { 0 });
        }
        return mn;
    }

    static std::vector<std::byte> make_canon_custom_functions1d_makernote()
    {
        // Canon MakerNote with:
        // - CustomFunctions1D (0x0090): u16 array where each u16 encodes
        //   (tag_id << 8) | value, preceded by a byte-size header.
        // - PersonalFunctions (0x0091): u16 values preceded by size header.
        // - PersonalFunctionValues (0x0092): u16 values preceded by size header.
        std::vector<std::byte> mn;
        append_u16le(&mn, 3);       // entry count
        append_u16le(&mn, 0x0090);  // CustomFunctions1D
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 6);       // count
        append_u32le(&mn, 42);      // value offset (MakerNote-relative)
        append_u16le(&mn, 0x0091);  // PersonalFunctions
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 4);       // count
        append_u32le(&mn, 54);      // value offset
        append_u16le(&mn, 0x0092);  // PersonalFunctionValues
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 4);       // count
        append_u32le(&mn, 62);      // value offset
        append_u32le(&mn, 0);       // next IFD
        EXPECT_EQ(mn.size(), 42U);

        // CustomFunctions1D (6*2 = 12 bytes).
        append_u16le(&mn, 12);      // size in bytes
        append_u16le(&mn, 0x0001);  // tag0=1
        append_u16le(&mn, 0x0100);  // tag1=0
        append_u16le(&mn, 0x0200);  // tag2=0
        append_u16le(&mn, 0x0301);  // tag3=1
        append_u16le(&mn, 0x0400);  // tag4=0

        // PersonalFunctions (4*2 = 8 bytes).
        append_u16le(&mn, 8);
        append_u16le(&mn, 0);
        append_u16le(&mn, 0);
        append_u16le(&mn, 0);

        // PersonalFunctionValues (4*2 = 8 bytes).
        append_u16le(&mn, 8);
        append_u16le(&mn, 63);
        append_u16le(&mn, 240);
        append_u16le(&mn, 16);

        EXPECT_EQ(mn.size(), 70U);
        return mn;
    }

    static std::vector<std::byte> make_canon_truncated_count_makernote()
    {
        // Canon MakerNote with a classic IFD that stores an out-of-line ASCII
        // value immediately after the directory. Used to test cases where the
        // declared MakerNote byte count is smaller than the directory size.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0006);  // CanonImageType
        append_u16le(&mn, 2);       // ASCII
        append_u32le(&mn, 13);      // count
        append_u32le(&mn, 18);      // value offset (MakerNote-relative)
        append_u32le(&mn, 0);       // next IFD
        EXPECT_EQ(mn.size(), 18U);

        append_bytes(&mn, "IMG:TEST JPEG");
        mn.push_back(std::byte { 0 });
        EXPECT_GE(mn.size(), 18U + 13U);
        return mn;
    }


    static std::vector<std::byte> make_canon_camera_info_psinfo_makernote()
    {
        // Canon MakerNote with a single CameraInfo blob tag (0x000d) that
        // contains a PictureStyleInfo table at offset 0x025b.
        const size_t cam_bytes = 0x025b + 0x00de;
        std::vector<std::byte> cam(cam_bytes, std::byte { 0 });

        // Minimal embedded classic IFD at the start of the blob:
        // tag 0x0003 SHORT value 42.
        write_u16le_at(&cam, 0, 1);       // entry count
        write_u16le_at(&cam, 2, 0x0003);  // tag
        write_u16le_at(&cam, 4, 3);       // type SHORT
        write_u32le_at(&cam, 6, 1);       // count
        write_u16le_at(&cam, 10, 42);     // value (inline)
        write_u16le_at(&cam, 12, 0);      // padding
        write_u32le_at(&cam, 14, 0);      // next IFD

        write_u32le_at(&cam, 0x025b + 0x0000, 0);
        write_u32le_at(&cam, 0x025b + 0x0004, 3);
        write_u16le_at(&cam, 0x025b + 0x00d8, 129);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x000d);  // CanonCameraInfo* blob
        append_u16le(&mn, 7);       // UNDEFINED bytes
        append_u32le(&mn, static_cast<uint32_t>(cam_bytes));
        append_u32le(&mn, 18);  // value offset (MakerNote-relative)
        append_u32le(&mn, 0);   // next IFD
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), cam.begin(), cam.end());
        return mn;
    }


    static std::vector<std::byte> make_canon_camera_info_psinfo2_makernote()
    {
        const size_t cam_bytes = 0x025b + 0x00f6;
        std::vector<std::byte> cam(cam_bytes, std::byte { 0 });

        write_u16le_at(&cam, 0, 1);
        write_u16le_at(&cam, 2, 0x0003);
        write_u16le_at(&cam, 4, 3);
        write_u32le_at(&cam, 6, 1);
        write_u16le_at(&cam, 10, 42);
        write_u16le_at(&cam, 12, 0);
        write_u32le_at(&cam, 14, 0);

        write_u32le_at(&cam, 0x025b + 0x0004, 3);
        write_u32le_at(&cam, 0x025b + 0x0090, 7);
        write_u32le_at(&cam, 0x025b + 0x00e4, 2);
        write_u16le_at(&cam, 0x025b + 0x00f0, 129);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000d);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(cam_bytes));
        append_u32le(&mn, 18);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), cam.begin(), cam.end());
        return mn;
    }

    static std::vector<std::byte>
    make_canon_camera_info_blob_makernote(std::span<const std::byte> cam)
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000d);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(cam.size()));
        append_u32le(&mn, 18);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), cam.begin(), cam.end());
        return mn;
    }

    static std::vector<std::byte>
    make_canon_camera_info_u32_table_makernote(uint32_t count, uint16_t tag,
                                               uint32_t value)
    {
        EXPECT_GT(count, static_cast<uint32_t>(tag));
        std::vector<std::byte> words(static_cast<size_t>(count) * 4U,
                                     std::byte { 0 });
        write_u32le_at(&words, static_cast<size_t>(tag) * 4U, value);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000d);
        append_u16le(&mn, 4);
        append_u32le(&mn, count);
        append_u32le(&mn, 18);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), words.begin(), words.end());
        return mn;
    }

    static std::vector<std::byte>
    make_canon_camera_info_blob_with_u16(uint16_t tag, uint16_t value)
    {
        std::vector<std::byte> cam(static_cast<size_t>(tag) + 2U,
                                   std::byte { 0 });
        write_u16le_at(&cam, tag, value);
        return cam;
    }

    static std::vector<std::byte>
    make_canon_camera_info_blob_with_u32(uint16_t tag, uint32_t value)
    {
        std::vector<std::byte> cam(static_cast<size_t>(tag) + 4U,
                                   std::byte { 0 });
        write_u32le_at(&cam, tag, value);
        return cam;
    }

    static std::vector<std::byte>
    make_canon_camera_info_blob_with_ascii(uint16_t tag, std::string_view text,
                                           size_t width)
    {
        std::vector<std::byte> cam(static_cast<size_t>(tag) + width,
                                   std::byte { 0 });
        if (text.size() > width) {
            return {};
        }
        std::memcpy(cam.data() + tag, text.data(), text.size());
        return cam;
    }

    static std::vector<std::byte> make_canon_camera_info_blob_with_ifd_ascii(
        uint16_t tag, std::string_view text, size_t width)
    {
        if (width <= 4U || text.size() > width) {
            return {};
        }

        std::vector<std::byte> cam(18U + width, std::byte { 0 });
        write_u16le_at(&cam, 0, 1);
        write_u16le_at(&cam, 2, tag);
        write_u16le_at(&cam, 4, 2);
        write_u32le_at(&cam, 6, static_cast<uint32_t>(width));
        write_u32le_at(&cam, 10, 18U);
        write_u32le_at(&cam, 14, 0);
        std::memcpy(cam.data() + 18U, text.data(), text.size());
        return cam;
    }


    static std::vector<std::byte>
    make_canon_camera_info_psinfo_with_invalid_psinfo2_tail_makernote()
    {
        std::vector<std::byte> mn = make_canon_camera_info_psinfo_makernote();
        const size_t kTargetBytes = 18U + 0x025bU + 0x00f6U;
        mn.resize(kTargetBytes, std::byte { 0 });
        write_u32le_at(&mn, 6, static_cast<uint32_t>(kTargetBytes - 18U));
        write_u16le_at(&mn, 18U + 0x025bU + 0x00f4U, 0x0400U);
        return mn;
    }


    static std::vector<std::byte> make_canon_afinfo2_makernote()
    {
        // Canon MakerNote with CanonAFInfo2 (0x0026), stored out-of-line.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0026);  // CanonAFInfo2
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 48);      // count (96 bytes)
        append_u32le(&mn, 18);      // value offset (MakerNote-relative)
        append_u32le(&mn, 0);       // next IFD
        EXPECT_EQ(mn.size(), 18U);

        // Word layout:
        // [0]=size(bytes), [1]=AFAreaMode, [2]=NumAFPoints, [3]=ValidAFPoints,
        // [4..7]=image dimensions, then 4 arrays of length NumAFPoints,
        // then two scalar fields.
        append_u16le(&mn, 96);    // size
        append_u16le(&mn, 2);     // AFAreaMode
        append_u16le(&mn, 9);     // NumAFPoints
        append_u16le(&mn, 9);     // ValidAFPoints
        append_u16le(&mn, 3888);  // CanonImageWidth
        append_u16le(&mn, 2592);  // CanonImageHeight
        append_u16le(&mn, 3888);  // AFImageWidth
        append_u16le(&mn, 2592);  // AFImageHeight

        for (int i = 0; i < 9; ++i)
            append_u16le(&mn, 97);  // widths
        for (int i = 0; i < 9; ++i)
            append_u16le(&mn, 98);  // heights

        const int16_t x_pos[9] = { 0, -649, 649, -1034, 0, 1034, -649, 649, 0 };
        for (int i = 0; i < 9; ++i) {
            append_u16le(&mn, static_cast<uint16_t>(x_pos[i]));
        }
        const int16_t y_pos[9] = { 562, 298, 298, 0, 0, 0, -298, -298, -562 };
        for (int i = 0; i < 9; ++i) {
            append_u16le(&mn, static_cast<uint16_t>(y_pos[i]));
        }

        append_u16le(&mn, 4);  // AFPointsInFocus
        append_u16le(&mn, 4);  // AFPointsSelected
        append_u16le(&mn, 0);  // padding
        append_u16le(&mn, 0);  // padding

        EXPECT_EQ(mn.size(), 18U + 96U);
        return mn;
    }

    static std::vector<std::byte> make_canon_afinfo2_makernote_for_points(
        uint16_t points, bool eos, uint32_t trailing_words = 0U,
        uint32_t truncated_words = UINT32_MAX)
    {
        const uint32_t n          = points;
        const uint32_t mask_words = (n + 15U) / 16U;
        std::vector<std::byte> payload;
        append_u16le(&payload, 0U);
        append_u16le(&payload, 2U);
        append_u16le(&payload, points);
        append_u16le(&payload, points);
        append_u16le(&payload, 6000U);
        append_u16le(&payload, 4000U);
        append_u16le(&payload, 6000U);
        append_u16le(&payload, 4000U);

        for (uint32_t i = 0U; i < n; ++i) {
            const int16_t width = static_cast<int16_t>(-100
                                                       - int32_t(i % 1000U));
            append_u16le(&payload, static_cast<uint16_t>(width));
        }
        for (uint32_t i = 0U; i < n; ++i) {
            const int16_t height = static_cast<int16_t>(-200
                                                        - int32_t(i % 1000U));
            append_u16le(&payload, static_cast<uint16_t>(height));
        }
        for (uint32_t i = 0U; i < n; ++i) {
            const int16_t x = static_cast<int16_t>(-300 - int32_t(i % 1000U));
            append_u16le(&payload, static_cast<uint16_t>(x));
        }
        for (uint32_t i = 0U; i < n; ++i) {
            const int16_t y = static_cast<int16_t>(300 + int32_t(i % 1000U));
            append_u16le(&payload, static_cast<uint16_t>(y));
        }

        for (uint32_t i = 0U; i < mask_words; ++i) {
            const int16_t focus = static_cast<int16_t>(-32767 + int32_t(i));
            append_u16le(&payload, static_cast<uint16_t>(focus));
        }
        if (eos) {
            for (uint32_t i = 0U; i < mask_words; ++i) {
                const int16_t selected = static_cast<int16_t>(-16383
                                                              + int32_t(i));
                append_u16le(&payload, static_cast<uint16_t>(selected));
            }
        } else {
            for (uint32_t i = 0U; i < mask_words + 1U; ++i) {
                const int16_t unknown = static_cast<int16_t>(-32768
                                                             + int32_t(i));
                append_u16le(&payload, static_cast<uint16_t>(unknown));
            }
            append_u16le(&payload, 7U);
        }
        for (uint32_t i = 0U; i < trailing_words; ++i) {
            append_u16le(&payload, static_cast<uint16_t>(0xA000U + i));
        }

        if (truncated_words != UINT32_MAX
            && uint64_t(truncated_words) * 2U < payload.size()) {
            payload.resize(static_cast<size_t>(truncated_words) * 2U);
        }
        write_u16le_at(&payload, 0U, static_cast<uint16_t>(payload.size()));

        std::vector<std::byte> mn;
        append_u16le(&mn, 1U);
        append_u16le(&mn, 0x0026U);
        append_u16le(&mn, 3U);
        append_u32le(&mn, static_cast<uint32_t>(payload.size() / 2U));
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0U);
        mn.insert(mn.end(), payload.begin(), payload.end());
        return mn;
    }

    static std::vector<std::byte>
    make_canon_afinfo2_makernote_with_afinfo3_entry(bool afinfo3_first)
    {
        const std::vector<std::byte> complete
            = make_canon_afinfo2_makernote_for_points(31U, false, 1U);
        const std::span<const std::byte> payload(complete.data() + 18U,
                                                 complete.size() - 18U);
        std::vector<std::byte> mn;
        append_u16le(&mn, 2U);
        if (afinfo3_first) {
            append_classic_ifd_entry_le(&mn, 0x003cU, 3U, 1U, 0U);
        }
        append_classic_ifd_entry_le(&mn, 0x0026U, 3U,
                                    static_cast<uint32_t>(payload.size() / 2U),
                                    30U);
        if (!afinfo3_first) {
            append_classic_ifd_entry_le(&mn, 0x003cU, 3U, 1U, 0U);
        }
        append_u32le(&mn, 0U);
        mn.insert(mn.end(), payload.begin(), payload.end());
        return mn;
    }

    static std::vector<std::byte>
    make_canon_afinfo2_makernote_with_bad_primary_offset()
    {
        std::vector<std::byte> mn = make_canon_afinfo2_makernote();
        write_u32le_at(&mn, 10U, 128U);
        mn.resize(128U + 96U, std::byte { 0 });
        return mn;
    }

    static std::vector<std::byte> make_canon_afinfo2_makernote_with_scan_payload(
        uint32_t payload_offset, uint32_t primary_offset,
        uint32_t external_offset, bool external_entry_first = false)
    {
        const std::vector<std::byte> complete = make_canon_afinfo2_makernote();
        if (payload_offset < 30U || complete.size() < 18U) {
            return {};
        }
        std::vector<std::byte> mn;
        append_u16le(&mn, 2U);
        if (external_entry_first) {
            append_classic_ifd_entry_le(&mn, 0x7FFEU, 3U, 48U, external_offset);
        }
        append_u16le(&mn, 0x0026U);
        append_u16le(&mn, 3U);
        append_u32le(&mn, 48U);
        append_u32le(&mn, primary_offset);
        if (!external_entry_first) {
            append_classic_ifd_entry_le(&mn, 0x7FFEU, 3U, 48U, external_offset);
        }
        append_u32le(&mn, 0U);
        mn.resize(payload_offset, std::byte { 0 });
        mn.insert(mn.end(), complete.begin() + 18U, complete.end());
        return mn;
    }

    static std::vector<std::byte> make_canon_main_tag0000_makernote()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0000);  // Canon main 0x0000
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 6);       // count
        append_u32le(&mn, 18);      // value offset (MakerNote-relative)
        append_u32le(&mn, 0);       // next IFD

        append_u16le(&mn, 12);
        append_u16le(&mn, 1);
        append_u16le(&mn, 3);
        append_u16le(&mn, 46);
        append_u16le(&mn, 0);
        append_u16le(&mn, 1070);
        return mn;
    }

    static std::vector<std::byte> make_canon_colordata8_makernote()
    {
        // Canon MakerNote with a ColorData blob that matches the ColorData8
        // heuristic and exposes the derived ColorCalib table.
        static constexpr uint32_t kColorCount = 1353U;
        std::vector<std::byte> color(size_t(kColorCount) * 2U, std::byte { 0 });

        write_u16le_at(&color, 0x0000U * 2U, 14);
        write_u16le_at(&color, 0x003FU * 2U, 777);
        write_u16le_at(&color, 0x0043U * 2U, 6100);

        write_u16le_at(&color, 0x0107U * 2U, 100);
        write_u16le_at(&color, 0x0108U * 2U,
                       static_cast<uint16_t>(0xFFFFU - 24U));
        write_u16le_at(&color, 0x0109U * 2U, 300);
        write_u16le_at(&color, 0x010AU * 2U, 5200);

        write_u16le_at(&color, 0x010BU * 2U,
                       static_cast<uint16_t>(0xFFFFU - 9U));
        write_u16le_at(&color, 0x010CU * 2U, 20);
        write_u16le_at(&color, 0x010DU * 2U,
                       static_cast<uint16_t>(0xFFFFU - 29U));
        write_u16le_at(&color, 0x010EU * 2U, 40);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x4001);  // CanonColorData
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, kColorCount);
        append_u32le(&mn, 18);  // value offset (MakerNote-relative)
        append_u32le(&mn, 0);   // next IFD
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), color.begin(), color.end());
        return mn;
    }

    static std::vector<std::byte> make_canon_colordata_words(uint32_t count,
                                                             uint16_t version)
    {
        std::vector<std::byte> color(size_t(count) * 2U, std::byte { 0 });

        write_u16le_at(&color, 0x0000U * 2U, version);

        if (count > 0x0061U) {
            write_u16le_at(&color, 0x0061U * 2U, 6200U + version);
        }
        if (count > 0x00e0U) {
            write_u16le_at(&color, 0x00e0U * 2U, 150U);
            write_u16le_at(&color, 0x00e1U * 2U, 250U);
            write_u16le_at(&color, 0x00e2U * 2U, 350U);
            write_u16le_at(&color, 0x00e3U * 2U, 4500U);
        }
        if (count > 0x0042U) {
            write_u16le_at(&color, 0x003fU * 2U, 1700U + version);
            write_u16le_at(&color, 0x0040U * 2U, 1800U + version);
            write_u16le_at(&color, 0x0041U * 2U, 1900U + version);
            write_u16le_at(&color, 0x0042U * 2U, 2000U + version);
        }
        if (count > 0x010dU) {
            write_u16le_at(&color, 0x010dU * 2U, 410U);
            write_u16le_at(&color, 0x010eU * 2U, 510U);
            write_u16le_at(&color, 0x010fU * 2U, 610U);
            write_u16le_at(&color, 0x0110U * 2U, 5200U);
        }
        if (count > 0x0076U) {
            write_u16le_at(&color, 0x0073U * 2U, 2700U + version);
            write_u16le_at(&color, 0x0074U * 2U, 2800U + version);
            write_u16le_at(&color, 0x0075U * 2U, 2900U + version);
            write_u16le_at(&color, 0x0076U * 2U, 3000U + version);
        }
        if (count > 0x017bU) {
            write_u16le_at(&color, 0x0178U * 2U, 710U);
            write_u16le_at(&color, 0x0179U * 2U, 810U);
            write_u16le_at(&color, 0x017aU * 2U, 910U);
            write_u16le_at(&color, 0x017bU * 2U, 6100U);
        }

        return color;
    }

    static std::vector<std::byte>
    make_canon_colordata_counted_makernote(uint32_t count, uint16_t version)
    {
        std::vector<std::byte> color = make_canon_colordata_words(count,
                                                                  version);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x4001);
        append_u16le(&mn, 3);
        append_u32le(&mn, count);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), color.begin(), color.end());
        return mn;
    }

    static std::vector<std::byte>
    make_canon_colordata_undefined_makernote(uint32_t byte_count,
                                             uint16_t version)
    {
        EXPECT_EQ(byte_count % 2U, 0U);
        const uint32_t word_count    = byte_count / 2U;
        std::vector<std::byte> color = make_canon_colordata_words(word_count,
                                                                  version);
        if (word_count > 0x0569U) {
            write_u16le_at(&color, 0x0569U * 2U,
                           static_cast<uint16_t>(16000U + word_count / 256U));
        }
        if (version == static_cast<uint16_t>(0xfffd)) {
            if (word_count > (0x0047U + 0x0037U)) {
                write_u16le_at(&color, (0x0047U + 0x0037U) * 2U, 6303U);
            }
            if (word_count > (0x00baU + 0x0037U)) {
                write_u16le_at(&color, (0x00baU + 0x0037U) * 2U, 703U);
            }
        } else if (version == static_cast<uint16_t>(0xfffc)) {
            if (word_count > (0x0047U + 0x0057U)) {
                write_u16le_at(&color, (0x0047U + 0x0057U) * 2U, 6404U);
            }
            if (word_count > (0x00ffU + 0x0037U)) {
                write_u16le_at(&color, (0x00ffU + 0x0037U) * 2U, 704U);
            }
        }

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x4001);
        append_u16le(&mn, 7);
        append_u32le(&mn, byte_count);
        append_u32le(&mn, 18U);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), color.begin(), color.end());
        return mn;
    }

    static std::vector<std::byte> make_canon_filterinfo_makernote()
    {
        // Canon MakerNote with a FilterInfo BinaryData directory:
        // - MiniatureFilterOrientation (0x0402) -> scalar 2
        // - MiniatureFilterPosition (0x0403) -> u32[2] {300, 700}
        std::vector<std::byte> filter;
        append_u32le(&filter, 0);   // length patched below
        append_u32le(&filter, 0);   // reserved
        append_u32le(&filter, 4);   // recNum
        append_u32le(&filter, 36);  // recLen
        append_u32le(&filter, 2);   // recCount

        append_u32le(&filter, 0x0402);
        append_u32le(&filter, 1);
        append_u32le(&filter, 2);

        append_u32le(&filter, 0x0403);
        append_u32le(&filter, 2);
        append_u32le(&filter, 300);
        append_u32le(&filter, 700);

        write_u32le_at(&filter, 0, static_cast<uint32_t>(filter.size()));
        EXPECT_EQ(filter.size(), 48U);

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x4024);  // CanonFilterInfo
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, static_cast<uint32_t>(filter.size() / 4U));
        append_u32le(&mn, 18);  // value offset (MakerNote-relative)
        append_u32le(&mn, 0);   // next IFD
        EXPECT_EQ(mn.size(), 18U);
        mn.insert(mn.end(), filter.begin(), filter.end());
        return mn;
    }

    static std::vector<std::byte> make_canon_timeinfo_makernote()
    {
        // Canon MakerNote with a minimal TimeInfo LONG table.
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0035);  // CanonTimeInfo
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, 4);
        append_u32le(&mn, 18);  // value offset (MakerNote-relative)
        append_u32le(&mn, 0);   // next IFD
        EXPECT_EQ(mn.size(), 18U);

        append_u32le(&mn, 0);
        append_u32le(&mn, 540);
        append_u32le(&mn, 1234);
        append_u32le(&mn, 1);
        return mn;
    }

    static std::vector<std::byte> make_canon_extended_tables_makernote()
    {
        static constexpr uint32_t kEntryCount    = 4U;
        static constexpr uint32_t kHeaderSize    = 2U + kEntryCount * 12U + 4U;
        static constexpr uint32_t kAfInfoCount   = 3U;
        static constexpr uint32_t kAspectCount   = 5U;
        static constexpr uint32_t kLightingCount = 4U;
        static constexpr uint32_t kAfConfigCount = 4U;
        static constexpr uint32_t kAfInfoOff     = kHeaderSize;
        static constexpr uint32_t kAspectOff   = kAfInfoOff + kAfInfoCount * 2U;
        static constexpr uint32_t kLightingOff = kAspectOff + kAspectCount * 4U;
        static constexpr uint32_t kAfConfigOff = kLightingOff
                                                 + kLightingCount * 4U;

        std::vector<std::byte> mn;
        append_u16le(&mn, static_cast<uint16_t>(kEntryCount));

        append_u16le(&mn, 0x0012);  // CanonAFInfo (older models)
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, kAfInfoCount);
        append_u32le(&mn, kAfInfoOff);

        append_u16le(&mn, 0x009A);  // AspectInfo
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, kAspectCount);
        append_u32le(&mn, kAspectOff);

        append_u16le(&mn, 0x4018);  // LightingOpt
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, kLightingCount);
        append_u32le(&mn, kLightingOff);

        append_u16le(&mn, 0x4028);  // AFConfig
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, kAfConfigCount);
        append_u32le(&mn, kAfConfigOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kHeaderSize);

        append_u16le(&mn, 9);
        append_u16le(&mn, 8);
        append_u16le(&mn, 6000);

        append_u32le(&mn, 3);
        append_u32le(&mn, 4000);
        append_u32le(&mn, 3000);
        append_u32le(&mn, 100);
        append_u32le(&mn, 50);

        append_u32le(&mn, 0);
        append_u32le(&mn, 11);
        append_u32le(&mn, 22);
        append_u32le(&mn, 33);

        append_u32le(&mn, 0);
        append_u32le(&mn, 1);
        append_u32le(&mn, static_cast<uint32_t>(int32_t(-2)));
        append_u32le(&mn, 7);

        return mn;
    }


    static std::vector<std::byte> make_casio_type2_makernote()
    {
        // Casio MakerNote type2: "QVC\0" header + big-endian entry table.
        std::vector<std::byte> mn;
        append_bytes(&mn, "QVC");
        mn.push_back(std::byte { 0 });
        append_u32be(&mn, 1);  // entry count

        // Tag 0x0002 (PreviewImageSize), SHORT[2] stored inline.
        append_u16be(&mn, 0x0002);
        append_u16be(&mn, 3);
        append_u32be(&mn, 2);
        append_u16be(&mn, 320);
        append_u16be(&mn, 240);

        return mn;
    }

    static std::vector<std::byte> make_casio_type2_legacy_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "QVC");
        mn.push_back(std::byte { 0 });
        append_u32be(&mn, 5);  // entry count

        append_u16be(&mn, 0x0002);
        append_u16be(&mn, 3);
        append_u32be(&mn, 1);
        append_u16be(&mn, 3);
        append_u16be(&mn, 0);

        append_u16be(&mn, 0x0008);
        append_u16be(&mn, 3);
        append_u32be(&mn, 1);
        append_u16be(&mn, 1);
        append_u16be(&mn, 0);

        append_u16be(&mn, 0x001C);
        append_u16be(&mn, 3);
        append_u32be(&mn, 1);
        append_u16be(&mn, 1);
        append_u16be(&mn, 0);

        append_u16be(&mn, 0x001D);
        append_u16be(&mn, 3);
        append_u32be(&mn, 1);
        append_u16be(&mn, 1);
        append_u16be(&mn, 0);

        append_u16be(&mn, 0x0E00);
        append_u16be(&mn, 7);
        append_u32be(&mn, 4);
        append_u32be(&mn, 0x01020304U);

        return mn;
    }

    static std::vector<std::byte> make_casio_type2_legacy_ifd_makernote()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 8);

        append_u16le(&mn, 0x0002);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 3);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0008);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x001C);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x001D);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x001A);
        append_u16le(&mn, 7);
        append_u32le(&mn, 20);
        append_u32le(&mn, 0x0000006A);

        append_u16le(&mn, 0x001E);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x2023);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0E00);
        append_u16le(&mn, 7);
        append_u32le(&mn, 4);
        append_u32le(&mn, 0x04030201U);

        append_u32le(&mn, 0);

        while (mn.size() < 0x6AU) {
            mn.push_back(std::byte { 0 });
        }
        for (uint32_t i = 0; i < 20U; ++i) {
            mn.push_back(std::byte { static_cast<uint8_t>(i + 1U) });
        }
        return mn;
    }

    static std::vector<std::byte> make_casio_type2_makernote_fr10_variant()
    {
        // Casio MakerNote "QVC" directory variant observed in some models:
        // "QVC\0" + u16le version + u16le entry_count, then little-endian
        // IFD-style entries (12 bytes each).
        std::vector<std::byte> mn;
        append_bytes(&mn, "QVC");
        mn.push_back(std::byte { 0 });
        append_u16le(&mn, 0);  // version
        append_u16le(&mn, 1);  // entry count

        // Tag 0x0002 (PreviewImageSize), SHORT[2] stored inline (LE).
        append_u16le(&mn, 0x0002);
        append_u16le(&mn, 3);
        append_u32le(&mn, 2);
        append_u16le(&mn, 320);
        append_u16le(&mn, 240);

        return mn;
    }

    static std::vector<std::byte>
    make_casio_type2_makernote_out_of_line(uint32_t payload_off_tiff_relative)
    {
        // One out-of-line UNDEFINED value to validate TIFF-relative offsets.
        std::vector<std::byte> mn;
        append_bytes(&mn, "QVC");
        mn.push_back(std::byte { 0 });
        append_u32be(&mn, 1);  // entry count

        // Tag 0x2000 (PreviewImage), UNDEFINED[6] stored out-of-line.
        append_u16be(&mn, 0x2000);
        append_u16be(&mn, 7);
        append_u32be(&mn, 6);
        append_u32be(&mn, payload_off_tiff_relative);
        return mn;
    }

    static std::vector<std::byte>
    make_casio_type2_makernote_faceinfo1(uint32_t payload_off_tiff_relative,
                                         uint32_t payload_bytes)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "QVC");
        mn.push_back(std::byte { 0 });
        append_u32be(&mn, 1);  // entry count

        // Tag 0x2089 (FaceInfo1), UNDEFINED stored out-of-line.
        append_u16be(&mn, 0x2089);
        append_u16be(&mn, 7);
        append_u32be(&mn, payload_bytes);
        append_u32be(&mn, payload_off_tiff_relative);
        return mn;
    }

    static std::vector<std::byte>
    make_casio_type2_makernote_faceinfo2(uint32_t payload_off_tiff_relative,
                                         uint32_t payload_bytes)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "DCI");
        mn.push_back(std::byte { 0 });
        append_u32be(&mn, 1);  // entry count

        // Tag 0x2089 (FaceInfo2), UNDEFINED stored out-of-line.
        append_u16be(&mn, 0x2089);
        append_u16be(&mn, 7);
        append_u32be(&mn, payload_bytes);
        append_u32be(&mn, payload_off_tiff_relative);
        return mn;
    }


    static std::vector<std::byte> make_fuji_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "FUJIFILM");
        append_u32le(&mn, 12);
        EXPECT_EQ(mn.size(), 12U);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x00000042U);
        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_fuji_makernote_tag_1200()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "FUJIFILM");
        append_u32le(&mn, 12);
        EXPECT_EQ(mn.size(), 12U);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x1200);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 0U);
        append_u16le(&mn, 0U);
        append_u32le(&mn, 0U);
        return mn;
    }

    static std::vector<std::byte> make_fuji_makernote_extended()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "FUJIFILM");
        append_u32le(&mn, 12);
        EXPECT_EQ(mn.size(), 12U);

        static constexpr uint16_t kEntryCount = 4;
        append_u16le(&mn, kEntryCount);

        const uint32_t version_off
            = 12U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;
        const uint32_t focus_off = version_off + 5U;

        append_u16le(&mn, 0x0000);
        append_u16le(&mn, 2);
        append_u32le(&mn, 5U);
        append_u32le(&mn, version_off);

        append_u16le(&mn, 0x1000);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 2U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x1023);
        append_u16le(&mn, 3);
        append_u32le(&mn, 3U);
        append_u32le(&mn, focus_off);

        append_u16le(&mn, 0x1438);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1U);
        append_u32le(&mn, 321U);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(version_off));

        append_bytes(&mn, "0130");
        mn.push_back(std::byte { 0 });

        EXPECT_EQ(mn.size(), static_cast<size_t>(focus_off));
        append_u16le(&mn, 100U);
        append_u16le(&mn, 200U);
        append_u16le(&mn, 300U);
        return mn;
    }

    static std::vector<std::byte> make_fuji_makernote_placeholder_fields()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "FUJIFILM");
        append_u32le(&mn, 12);
        EXPECT_EQ(mn.size(), 12U);

        static constexpr uint16_t kEntryCount = 5;
        append_u16le(&mn, kEntryCount);

        append_u16le(&mn, 0x1051);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 0U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x1150);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1U);
        append_u32le(&mn, 32U);

        append_u16le(&mn, 0x1151);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 155U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x1152);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 155U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x144A);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 419U);
        append_u16le(&mn, 0U);

        append_u32le(&mn, 0U);
        return mn;
    }

    static std::vector<std::byte> make_fuji_ge2_makernote()
    {
        std::vector<std::byte> mn(318, std::byte { 0 });

        static constexpr char kGe2Magic[] = "GE\x0C\0\0\0\x16\0\0\0";
        std::memcpy(mn.data(), kGe2Magic, 10);

        const size_t entry0 = 14;
        mn[entry0 + 0]      = std::byte { 0x01 };
        mn[entry0 + 1]      = std::byte { 0x00 };
        mn[entry0 + 2]      = std::byte { 0x03 };
        mn[entry0 + 3]      = std::byte { 0x00 };
        mn[entry0 + 4]      = std::byte { 0x01 };
        mn[entry0 + 5]      = std::byte { 0x00 };
        mn[entry0 + 6]      = std::byte { 0x00 };
        mn[entry0 + 7]      = std::byte { 0x00 };
        mn[entry0 + 8]      = std::byte { 0x42 };
        mn[entry0 + 9]      = std::byte { 0x00 };
        mn[entry0 + 10]     = std::byte { 0x00 };
        mn[entry0 + 11]     = std::byte { 0x00 };

        return mn;
    }

    static std::vector<std::byte> make_fuji_ge2_makernote_extended()
    {
        std::vector<std::byte> mn = make_fuji_ge2_makernote();

        const size_t entry1 = 26U;
        mn[entry1 + 0]      = std::byte { 0x04 };
        mn[entry1 + 1]      = std::byte { 0x13 };
        mn[entry1 + 2]      = std::byte { 0x04 };
        mn[entry1 + 3]      = std::byte { 0x00 };
        mn[entry1 + 4]      = std::byte { 0x01 };
        mn[entry1 + 5]      = std::byte { 0x00 };
        mn[entry1 + 6]      = std::byte { 0x00 };
        mn[entry1 + 7]      = std::byte { 0x00 };
        mn[entry1 + 8]      = std::byte { 0x44 };
        mn[entry1 + 9]      = std::byte { 0x33 };
        mn[entry1 + 10]     = std::byte { 0x22 };
        mn[entry1 + 11]     = std::byte { 0x11 };

        return mn;
    }

    static std::vector<std::byte> make_kodak_kdk_makernote()
    {
        std::vector<std::byte> mn(0x70U, std::byte { 0 });
        append_bytes(&mn, "");
        mn[0] = std::byte { 'K' };
        mn[1] = std::byte { 'D' };
        mn[2] = std::byte { 'K' };

        const char model[] = "CX6330";
        std::memcpy(mn.data() + 0x08, model, sizeof(model) - 1U);
        mn[0x11] = std::byte { 3 };
        mn[0x12] = std::byte { 4 };

        write_u16le_at(&mn, 0x14, 800U);
        write_u16le_at(&mn, 0x16, 600U);
        write_u16le_at(&mn, 0x18, 2025U);
        mn[0x1A] = std::byte { 1 };
        mn[0x1B] = std::byte { 2 };
        mn[0x1C] = std::byte { 3 };
        mn[0x1D] = std::byte { 4 };
        mn[0x1E] = std::byte { 5 };
        mn[0x1F] = std::byte { 6 };
        return mn;
    }

    static std::vector<std::byte> make_kodak_type2_makernote()
    {
        std::vector<std::byte> mn(0x74U, std::byte { 0 });

        const char maker[] = "Hewlett-Packard";
        const char model[] = "HP PhotoSmart 618";
        std::memcpy(mn.data() + 0x08, maker, sizeof(maker) - 1U);
        std::memcpy(mn.data() + 0x28, model, sizeof(model) - 1U);

        write_u32be_at(&mn, 0x6c, 800U);
        write_u32be_at(&mn, 0x70, 600U);
        return mn;
    }

    static std::vector<std::byte> make_kodak_type5_makernote()
    {
        std::vector<std::byte> mn(0x2cU, std::byte { 0 });
        write_u32be_at(&mn, 0x14, 33333U);
        mn[0x1a] = std::byte { 4 };
        write_u16be_at(&mn, 0x1c, 45U);
        write_u16be_at(&mn, 0x1e, 140U);
        write_u16be_at(&mn, 0x20, 1U);
        write_u16be_at(&mn, 0x22, 2U);
        mn[0x27] = std::byte { 1 };
        mn[0x2a] = std::byte { 0 };
        mn[0x2b] = std::byte { 1 };
        return mn;
    }

    static std::vector<std::byte>
    make_kodak_tiff_header_fallback_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "II");
        append_u16le(&mn, 42U);
        append_u32le(&mn, 8U);
        append_u16le(&mn, 1U);
        append_classic_ifd_entry_le(&mn, 0x0104U, 3U, 1U, 9U);
        append_u32le(&mn, 0U);
        return mn;
    }

    static std::vector<std::byte> make_kodak_absolute_ifd_makernote()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 4);

        append_u16le(&mn, 0x0104);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 9);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0200);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0203);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 2);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0300);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 3);
        append_u16le(&mn, 0);

        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_reconyx_h2_makernote()
    {
        std::vector<std::byte> mn(0x009CU, std::byte { 0 });
        append_bytes(&mn, "");
        const char hdr[] = "RECONYXH2";
        std::memcpy(mn.data(), hdr, sizeof(hdr) - 1U);
        mn[9] = std::byte { 0 };

        write_u16le_at(&mn, 0x0010, 7U);
        write_u16le_at(&mn, 0x0012, 9U);
        write_u16le_at(&mn, 0x0014, 11U);
        write_u16le_at(&mn, 0x0016, 22U);
        write_u16le_at(&mn, 0x003E, 2025U);
        write_u16le_at(&mn, 0x0040, 3U);
        write_u16le_at(&mn, 0x0042, 16U);
        write_u16le_at(&mn, 0x0044, 12U);
        write_u16le_at(&mn, 0x0046, 34U);
        write_u16le_at(&mn, 0x0048, 56U);
        append_bytes(&mn, "");
        mn[0x0034]         = std::byte { 'M' };
        mn[0x0035]         = std::byte { 'D' };
        const char label[] = "NIGHT_RUN";
        std::memcpy(mn.data() + 0x0068, label, sizeof(label) - 1U);
        const char serial_utf16le[] = {
            'R', 0, 'X', 0, '0', 0, '1', 0, 0, 0,
        };
        std::memcpy(mn.data() + 0x007E, serial_utf16le, sizeof(serial_utf16le));
        return mn;
    }

    static std::vector<std::byte> make_flir_makernote()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x0001);  // scalar tag
        append_u16le(&mn, 4);       // LONG
        append_u32le(&mn, 1U);
        append_u32le(&mn, 99U);
        append_u32le(&mn, 0U);
        return mn;
    }

    static std::vector<std::byte> make_nintendo_makernote()
    {
        static constexpr uint32_t kPayloadOff  = 18U;
        static constexpr uint32_t kPayloadSize = 0x34U;

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);       // entry count
        append_u16le(&mn, 0x1101);  // CameraInfo
        append_u16le(&mn, 7);       // UNDEFINED
        append_u32le(&mn, kPayloadSize);
        append_u32le(&mn, kPayloadOff);
        append_u32le(&mn, 0U);
        EXPECT_EQ(mn.size(), static_cast<size_t>(kPayloadOff));

        mn.resize(kPayloadOff + kPayloadSize, std::byte { 0 });
        mn[0x12] = std::byte { '3' };
        mn[0x13] = std::byte { 'D' };
        mn[0x14] = std::byte { 'S' };
        mn[0x15] = std::byte { '1' };
        write_u32le_at(&mn, kPayloadOff + 0x08U, 0x12345678U);
        mn[kPayloadOff + 0x18U] = std::byte { 0xAA };
        mn[kPayloadOff + 0x19U] = std::byte { 0xBB };
        mn[kPayloadOff + 0x1AU] = std::byte { 0xCC };
        mn[kPayloadOff + 0x1BU] = std::byte { 0xDD };
        write_u32le_at(&mn, kPayloadOff + 0x28U, 0x3FC00000U);  // 1.5f
        write_u16le_at(&mn, kPayloadOff + 0x30U, 5U);
        return mn;
    }

    static std::vector<std::byte> make_hp_type6_makernote()
    {
        std::vector<std::byte> mn(0x80U, std::byte { 0 });
        mn[0] = std::byte { 'I' };
        mn[1] = std::byte { 'I' };
        mn[2] = std::byte { 'I' };
        mn[3] = std::byte { 'I' };
        mn[4] = std::byte { 0x06 };
        mn[5] = std::byte { 0x00 };

        write_u16le_at(&mn, 0x000cU, 28U);
        write_u32le_at(&mn, 0x0010U, 50000U);
        std::memcpy(mn.data() + 0x0014U, "2025:03:16 12:34:56", 19U);
        write_u16le_at(&mn, 0x0034U, 200U);
        std::memcpy(mn.data() + 0x0058U, "SERIAL NUMBER:HP-12345", 22U);
        return mn;
    }

    static std::vector<std::byte> make_sigma_makernote_main_u16(uint16_t tag,
                                                                uint16_t value)
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 1U);
        append_u16le(&mn, tag);
        append_u16le(&mn, 3U);
        append_u32le(&mn, 1U);
        append_u16le(&mn, value);
        append_u16le(&mn, 0U);
        append_u32le(&mn, 0U);
        return mn;
    }

    static std::vector<std::byte> make_phaseone_makernote_main()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "IIIICwaR");
        append_u32le(&mn, 0x20U);
        while (mn.size() < 0x20U) {
            mn.push_back(std::byte { 0 });
        }

        append_u32le(&mn, 3U);
        append_u32le(&mn, 0U);

        append_u32le(&mn, 0x0100U);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 1U);

        append_u32le(&mn, 0x0105U);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 35U);

        append_u32le(&mn, 0x0110U);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 32U);
        append_u32le(&mn, 0x60U);

        while (mn.size() < 0x60U) {
            mn.push_back(std::byte { 0 });
        }

        append_bytes(&mn, std::string_view("IIII\x01\x00\x00\x00", 8));
        append_u32le(&mn, 0x0CU);
        append_u32le(&mn, 1U);
        append_u32le(&mn, 0U);
        append_u32le(&mn, 0x0400U);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 7U);
        return mn;
    }


    static std::vector<std::byte> make_nikon_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        // IFD0 at offset 8 (relative to TIFF header start).
        append_u16le(&mn, 2);
        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x01020304U);

        // VRInfo (0x001f) UNDEFINED[8] stored out-of-line at offset 38.
        append_u16le(&mn, 0x001f);
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, 38);

        append_u32le(&mn, 0);

        EXPECT_EQ(mn.size(), 48U);
        append_bytes(&mn, "0101");
        mn.push_back(std::byte { 1 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });

        return mn;
    }

    static std::vector<std::byte>
    make_nikon_v1_makernote_with_large_external_value()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, std::string_view("Nikon\0", 6U));
        append_u16le(&mn, 1U);
        append_bytes(&mn, "II");
        append_u16le(&mn, 42U);
        append_u32le(&mn, 8U);
        append_u16le(&mn, 1U);
        append_classic_ifd_entry_le(&mn, 0x0001U, 1U, 128U, 512U);
        append_u32le(&mn, 0U);
        return mn;
    }

    static std::vector<std::byte>
    make_nikon_d300_shotinfo_plain(size_t byte_count,
                                   std::string_view version)
    {
        std::vector<std::byte> plain(byte_count, std::byte { 0 });
        if (plain.size() < 0x0320U) {
            return plain;
        }

        EXPECT_EQ(version.size(), 4U);
        std::memcpy(plain.data(), version.data(), 4U);
        if (plain.size() >= 9U) {
            std::memcpy(plain.data() + 4U, "1.10B", 5U);
        }

        // Keep values at both known D300 layouts and conflicting A offsets.
        plain[0x025cU] = std::byte { 0x12 };
        plain[0x0265U] = std::byte { 0x34 };
        write_u32be_at(&plain, 0x0279U, 0x01020304U);
        write_u32be_at(&plain, 0x0284U, 7213U);
        write_u16be_at(&plain, 0x02d1U, 0x2345U);
        write_u16be_at(&plain, 0x02dcU, 0U);

        // CustomSettingsD300 starts at 790 in layout A and 802 in layout B.
        plain[801U] = std::byte { 0x11 };
        plain[813U] = std::byte { 0x22 };
        return plain;
    }

    static std::vector<std::byte>
    encrypt_nikon_d300_synthetic(std::span<const std::byte> plain)
    {
        std::vector<std::byte> cipher(plain.begin(), plain.end());

        // serial=0 and shutter count=0 select these first entries from the
        // decoder's Nikon key tables. The reference-vector test pins the
        // resulting stream independently from the decode assertions.
        constexpr uint8_t kCi0 = 0xC1U;
        uint8_t cj             = 0xA7U;
        uint8_t ck             = 0x60U;
        for (size_t i = 4U; i < plain.size(); ++i) {
            const uint32_t prod = static_cast<uint32_t>(kCi0)
                                  * static_cast<uint32_t>(ck);
            cj = static_cast<uint8_t>((static_cast<uint32_t>(cj) + prod)
                                      & 0xFFU);
            ck = static_cast<uint8_t>((static_cast<uint32_t>(ck) + 1U)
                                      & 0xFFU);
            cipher[i] = std::byte { static_cast<uint8_t>(
                static_cast<uint8_t>(plain[i]) ^ cj) };
        }
        return cipher;
    }

    static std::vector<std::byte>
    make_nikon_d300_makernote(size_t shotinfo_byte_count,
                              std::string_view version = "0210")
    {
        const std::vector<std::byte> plain
            = make_nikon_d300_shotinfo_plain(shotinfo_byte_count, version);
        const std::vector<std::byte> shotinfo
            = encrypt_nikon_d300_synthetic(plain);

        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 42U);
        append_u32le(&mn, 8U);
        append_u16le(&mn, 3U);

        const uint32_t shotinfo_off = 8U + 2U + 3U * 12U + 4U;
        append_classic_ifd_entry_le(&mn, 0x001dU, 2U, 2U, 0x30U);
        append_classic_ifd_entry_le(
            &mn, 0x0091U, 7U, static_cast<uint32_t>(shotinfo.size()),
            shotinfo_off);
        append_classic_ifd_entry_le(&mn, 0x00a7U, 4U, 1U, 0U);
        append_u32le(&mn, 0U);
        EXPECT_EQ(mn.size(), 60U);
        mn.insert(mn.end(), shotinfo.begin(), shotinfo.end());
        return mn;
    }

    static std::vector<std::byte>
    encrypt_nikon_d50_synthetic(std::span<const std::byte> plain)
    {
        std::vector<std::byte> cipher(plain.begin(), plain.end());

        // D50 SerialKey 0x22 and shutter count 2846 select these Nikon table
        // bytes. The encrypted stream starts at offset 4.
        constexpr uint8_t kCi0 = 0xEFU;
        uint8_t cj             = 0x11U;
        uint8_t ck             = 0x60U;
        for (size_t i = 4U; i < plain.size(); ++i) {
            const uint32_t prod = static_cast<uint32_t>(kCi0)
                                  * static_cast<uint32_t>(ck);
            cj = static_cast<uint8_t>((static_cast<uint32_t>(cj) + prod)
                                      & 0xFFU);
            ck = static_cast<uint8_t>((static_cast<uint32_t>(ck) + 1U)
                                      & 0xFFU);
            cipher[i] = std::byte { static_cast<uint8_t>(
                static_cast<uint8_t>(plain[i]) ^ cj) };
        }
        return cipher;
    }

    static std::vector<std::byte> make_nikon_d50_shotinfo_plain()
    {
        std::vector<std::byte> plain(0x01AFU, std::byte { 0 });
        std::memcpy(plain.data(), "0205", 4U);
        std::memcpy(plain.data() + 4U, "D50FW", 5U);
        write_u16be_at(&plain, 0x0157U, 2846U);
        plain[0x0159U] = std::byte { 0xA5 };
        plain[0x015AU] = std::byte { 0x5A };
        return plain;
    }

    static std::vector<std::byte> make_nikon_d50_colorbalance_plain()
    {
        std::vector<std::byte> plain(26U, std::byte { 0 });
        std::memcpy(plain.data(), "0205", 4U);

        // The first eight decrypted bytes are a decoy, before DirOffset 14.
        const uint8_t decoy[8] = {
            0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U,
        };
        for (size_t i = 0; i < sizeof(decoy) / sizeof(decoy[0]); ++i) {
            plain[4U + i] = std::byte { decoy[i] };
        }

        // The D50 ColorBalance2 directory is little-endian int16u[4].
        write_u16le_at(&plain, 18U, 538U);
        write_u16le_at(&plain, 20U, 256U);
        write_u16le_at(&plain, 22U, 256U);
        write_u16le_at(&plain, 24U, 379U);
        return plain;
    }

    static std::vector<std::byte> make_nikon_d50_makernote()
    {
        const std::vector<std::byte> shotinfo_plain
            = make_nikon_d50_shotinfo_plain();
        const std::vector<std::byte> colorbalance_plain
            = make_nikon_d50_colorbalance_plain();
        const std::vector<std::byte> shotinfo
            = encrypt_nikon_d50_synthetic(shotinfo_plain);
        const std::vector<std::byte> colorbalance
            = encrypt_nikon_d50_synthetic(colorbalance_plain);

        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 42U);
        append_u32le(&mn, 8U);
        append_u16le(&mn, 4U);

        constexpr uint32_t kDataOffset = 8U + 2U + 4U * 12U + 4U;
        const uint32_t shotinfo_offset = kDataOffset;
        const uint32_t colorbalance_offset
            = shotinfo_offset + static_cast<uint32_t>(shotinfo.size());
        append_classic_ifd_entry_le(&mn, 0x001DU, 2U, 4U, 0x00303544U);
        append_classic_ifd_entry_le(
            &mn, 0x0091U, 7U, static_cast<uint32_t>(shotinfo.size()),
            shotinfo_offset);
        append_classic_ifd_entry_le(
            &mn, 0x0097U, 7U, static_cast<uint32_t>(colorbalance.size()),
            colorbalance_offset);
        append_classic_ifd_entry_le(&mn, 0x00A7U, 4U, 1U, 2846U);
        append_u32le(&mn, 0U);

        EXPECT_EQ(mn.size(), 72U);
        mn.insert(mn.end(), shotinfo.begin(), shotinfo.end());
        mn.insert(mn.end(), colorbalance.begin(), colorbalance.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_binary_subdirs()
    {
        // Nikon MakerNote with an embedded TIFF header, and a number of
        // BinaryData subdirectory tags (UNDEFINED byte blobs) commonly seen in
        // real-world Nikon RAW files.
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 8;
        append_u16le(&mn, kEntryCount);

        uint32_t value_off = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U
                             + 4U;

        // Tag 0x0001 LONG value 0x01020304 (inline).
        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x01020304U);

        // VRInfo (0x001f) UNDEFINED[8].
        append_u16le(&mn, 0x001f);
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, value_off);
        value_off += 8;

        // DistortInfo (0x002b) UNDEFINED[16].
        append_u16le(&mn, 0x002b);
        append_u16le(&mn, 7);
        append_u32le(&mn, 16);
        append_u32le(&mn, value_off);
        value_off += 16;

        // FlashInfo (0x00a8) UNDEFINED[49].
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 49);
        append_u32le(&mn, value_off);
        value_off += 49;

        // MultiExposure (0x00b0) UNDEFINED[16].
        append_u16le(&mn, 0x00b0);
        append_u16le(&mn, 7);
        append_u32le(&mn, 16);
        append_u32le(&mn, value_off);
        value_off += 16;

        // AFInfo2 (0x00b7) UNDEFINED[30].
        append_u16le(&mn, 0x00b7);
        append_u16le(&mn, 7);
        append_u32le(&mn, 30);
        append_u32le(&mn, value_off);
        value_off += 30;

        // FileInfo (0x00b8) UNDEFINED[10].
        append_u16le(&mn, 0x00b8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 10);
        append_u32le(&mn, value_off);
        value_off += 10;

        // RetouchInfo (0x00bb) UNDEFINED[8].
        append_u16le(&mn, 0x00bb);
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, value_off);
        value_off += 8;

        append_u32le(&mn, 0);  // next IFD

        const uint32_t expected_value_start
            = 10U + 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;
        EXPECT_EQ(mn.size(), expected_value_start);

        // VRInfo value bytes (version "0101", vr_enabled=1, vr_mode=2).
        append_bytes(&mn, "0101");
        mn.push_back(std::byte { 1 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });

        // DistortInfo value bytes (version "0100", AutoDistortionControl=1).
        {
            std::array<std::byte, 16> raw {};
            raw[0] = std::byte { '0' };
            raw[1] = std::byte { '1' };
            raw[2] = std::byte { '0' };
            raw[3] = std::byte { '0' };
            raw[4] = std::byte { 1 };
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        // FlashInfo0106 value bytes (mostly zeros, but include a few fields).
        {
            std::array<std::byte, 49> raw {};
            raw[0]      = std::byte { '0' };
            raw[1]      = std::byte { '1' };
            raw[2]      = std::byte { '0' };
            raw[3]      = std::byte { '6' };
            raw[4]      = std::byte { 1 };     // FlashSource
            raw[6]      = std::byte { 0x11 };  // ExternalFlashFirmware[0]
            raw[7]      = std::byte { 0x22 };  // ExternalFlashFirmware[1]
            raw[8]      = std::byte { 0x33 };  // ExternalFlashFlags
            raw[0x27]   = std::byte { 0x80 };  // FlashCompensation (-128)
            raw[0x002a] = std::byte { 0xFF };  // FlashGroupCCompensation (-1)
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        // MultiExposure value bytes (version "0100", mode=1, shots=2, gain=3).
        append_bytes(&mn, "0100");
        append_u32le(&mn, 1);
        append_u32le(&mn, 2);
        append_u32le(&mn, 3);

        // AFInfo2 value bytes (version "0100", some fields + offsets).
        {
            std::array<std::byte, 30> raw {};
            raw[0]    = std::byte { '0' };
            raw[1]    = std::byte { '1' };
            raw[2]    = std::byte { '0' };
            raw[3]    = std::byte { '0' };
            raw[4]    = std::byte { 1 };  // ContrastDetectAF
            raw[5]    = std::byte { 8 };  // AFAreaMode
            raw[6]    = std::byte { 3 };  // PhaseDetectAF
            raw[7]    = std::byte { 2 };  // PrimaryAFPoint
            raw[8]    = std::byte { 0xaa };
            raw[9]    = std::byte { 0xbb };
            raw[10]   = std::byte { 0xcc };
            raw[11]   = std::byte { 0xdd };
            raw[12]   = std::byte { 0xee };
            raw[0x10] = std::byte { 0x34 };  // AFImageWidth (0x1234 le)
            raw[0x11] = std::byte { 0x12 };
            raw[0x12] = std::byte { 0x78 };  // AFImageHeight (0x5678 le)
            raw[0x13] = std::byte { 0x56 };
            raw[0x1c] = std::byte { 1 };  // ContrastDetectAFInFocus
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        // FileInfo value bytes (version "0100", card=2, dir=99, file=8).
        append_bytes(&mn, "0100");
        append_u16le(&mn, 2);
        append_u16le(&mn, 99);
        append_u16le(&mn, 8);

        // RetouchInfo value bytes (version "0200", processing=-1).
        {
            std::array<std::byte, 8> raw {};
            raw[0] = std::byte { '0' };
            raw[1] = std::byte { '2' };
            raw[2] = std::byte { '0' };
            raw[3] = std::byte { '0' };
            raw[5] = std::byte { 0xFF };
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + value_off));
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_flashinfo_0108()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 49);
        append_u32le(&mn, 26);
        append_u32le(&mn, 0);

        std::array<std::byte, 49> raw {};
        raw[0]      = std::byte { '0' };
        raw[1]      = std::byte { '1' };
        raw[2]      = std::byte { '0' };
        raw[3]      = std::byte { '8' };
        raw[4]      = std::byte { 1 };
        raw[6]      = std::byte { 0x12 };
        raw[7]      = std::byte { 0x34 };
        raw[0x000a] = std::byte { 0x82 };
        raw[0x0011] = std::byte { 0x02 };
        raw[0x0012] = std::byte { 0x34 };
        raw[0x0028] = std::byte { 0x7f };
        raw[0x0029] = std::byte { 0x7e };
        raw[0x002a] = std::byte { 0x7d };
        raw[0x0014] = std::byte { 0x66 };
        raw[0x0015] = std::byte { 0x55 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_flashinfo_0102()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 21);
        append_u32le(&mn, 26);
        append_u32le(&mn, 0);

        std::array<std::byte, 21> raw {};
        raw[0]      = std::byte { '0' };
        raw[1]      = std::byte { '1' };
        raw[2]      = std::byte { '0' };
        raw[3]      = std::byte { '2' };
        raw[4]      = std::byte { 1 };
        raw[0x000a] = std::byte { 0x11 };
        raw[0x0010] = std::byte { 0x00 };
        raw[0x0011] = std::byte { 0x00 };
        raw[0x0012] = std::byte { 0x22 };
        raw[0x0013] = std::byte { 0x33 };
        raw[0x0014] = std::byte { 0x44 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_flashinfo_0101()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 19);
        append_u32le(&mn, 26);
        append_u32le(&mn, 0);

        std::array<std::byte, 19> raw {};
        raw[0]      = std::byte { '0' };
        raw[1]      = std::byte { '1' };
        raw[2]      = std::byte { '0' };
        raw[3]      = std::byte { '1' };
        raw[4]      = std::byte { 1 };
        raw[0x000a] = std::byte { 0x11 };
        raw[0x000f] = std::byte { 0x02 };
        raw[0x0010] = std::byte { 0x03 };
        raw[0x0011] = std::byte { 0x22 };
        raw[0x0012] = std::byte { 0x33 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_flashinfo_0103()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 40);
        append_u32le(&mn, 26);
        append_u32le(&mn, 0);

        std::array<std::byte, 40> raw {};
        raw[0]      = std::byte { '0' };
        raw[1]      = std::byte { '1' };
        raw[2]      = std::byte { '0' };
        raw[3]      = std::byte { '5' };
        raw[4]      = std::byte { 2 };
        raw[0x000a] = std::byte { 0x11 };
        raw[0x0011] = std::byte { 0x02 };
        raw[0x0012] = std::byte { 0x34 };
        raw[0x0013] = std::byte { 0x22 };
        raw[0x0014] = std::byte { 0x33 };
        raw[0x0015] = std::byte { 0x44 };
        raw[0x001b] = std::byte { 0x55 };
        raw[0x001d] = std::byte { 0x66 };
        raw[0x0027] = std::byte { 0x77 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_flashinfo_0300()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 49);
        append_u32le(&mn, 26);
        append_u32le(&mn, 0);

        std::array<std::byte, 49> raw {};
        raw[0]      = std::byte { '0' };
        raw[1]      = std::byte { '3' };
        raw[2]      = std::byte { '0' };
        raw[3]      = std::byte { '0' };
        raw[4]      = std::byte { 1 };
        raw[8]      = std::byte { 0x90 };
        raw[0x000a] = std::byte { 0x81 };
        raw[0x0011] = std::byte { 0x02 };
        raw[0x0012] = std::byte { 0x34 };
        raw[0x0021] = std::byte { 0x40 };
        raw[0x0025] = std::byte { 2 };
        raw[0x0026] = std::byte { 35 };
        raw[0x0028] = std::byte { 0x41 };
        raw[0x0029] = std::byte { 0x42 };
        raw[0x002a] = std::byte { 0x43 };
        raw[0x0014] = std::byte { 0x22 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_flashinfo_0106()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x00a8);
        append_u16le(&mn, 7);
        append_u32le(&mn, 43);
        append_u32le(&mn, 26);
        append_u32le(&mn, 0);

        std::array<std::byte, 43> raw {};
        raw[0]      = std::byte { '0' };
        raw[1]      = std::byte { '1' };
        raw[2]      = std::byte { '0' };
        raw[3]      = std::byte { '6' };
        raw[0x0027] = std::byte { 0x12 };
        raw[0x0028] = std::byte { 0x21 };
        raw[0x0029] = std::byte { 0x22 };
        raw[0x002a] = std::byte { 0x23 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }


    static std::vector<std::byte> make_apple_makernote()
    {
        // Minimal "Apple iOS" MakerNote sample:
        // prefix + endian marker + classic big-endian IFD.
        std::vector<std::byte> mn;
        append_bytes(&mn, "Apple iOS");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 1 });
        append_bytes(&mn, "MM");
        EXPECT_EQ(mn.size(), 14U);

        // IFD at offset 14, big-endian.
        append_u16be(&mn, 2);  // entry count

        // Tag 0x0001 LONG value 17 (inline).
        append_u16be(&mn, 0x0001);
        append_u16be(&mn, 4);
        append_u32be(&mn, 1);
        append_u32be(&mn, 17);

        // Tag 0x0004 SHORT value 2 (inline).
        append_u16be(&mn, 0x0004);
        append_u16be(&mn, 3);
        append_u32be(&mn, 1);
        append_u16be(&mn, 2);
        append_u16be(&mn, 0);

        append_u32be(&mn, 0);  // next IFD
        return mn;
    }

    static std::vector<std::byte> make_apple_makernote_extended()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Apple iOS");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 1 });
        append_bytes(&mn, "MM");
        EXPECT_EQ(mn.size(), 14U);

        static constexpr uint16_t kEntryCount = 4;
        const uint32_t array_off = 14U + 2U + uint32_t(kEntryCount) * 12U + 4U;
        const uint32_t text_off  = array_off + 6U;

        append_u16be(&mn, kEntryCount);

        append_u16be(&mn, 0x0001);
        append_u16be(&mn, 4);
        append_u32be(&mn, 1U);
        append_u32be(&mn, 17U);

        append_u16be(&mn, 0x0004);
        append_u16be(&mn, 3);
        append_u32be(&mn, 1U);
        append_u16be(&mn, 2U);
        append_u16be(&mn, 0U);

        append_u16be(&mn, 0x0007);
        append_u16be(&mn, 3);
        append_u32be(&mn, 3U);
        append_u32be(&mn, array_off);

        append_u16be(&mn, 0x0008);
        append_u16be(&mn, 2);
        append_u32be(&mn, 6U);
        append_u32be(&mn, text_off);

        append_u32be(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(array_off));

        append_u16be(&mn, 100U);
        append_u16be(&mn, 200U);
        append_u16be(&mn, 300U);

        EXPECT_EQ(mn.size(), static_cast<size_t>(text_off));
        append_bytes(&mn, "HELLO");
        mn.push_back(std::byte { 0 });
        return mn;
    }


    static std::vector<std::byte> make_olympus_makernote()
    {
        // Minimal Olympus MakerNote sample:
        // "OLYMP\0" + u16(version) + classic IFD at +8.
        //
        // Note: Many Olympus MakerNotes use offsets relative to the outer EXIF
        // TIFF header, so we patch the value offset in the test to be an
        // absolute offset in the generated TIFF bytes.
        std::vector<std::byte> mn;
        append_bytes(&mn, "OLYMP");
        mn.push_back(std::byte { 0 });
        append_u16le(&mn, 1);  // version
        EXPECT_EQ(mn.size(), 8U);

        // IFD0 at offset +8.
        append_u16le(&mn, 1);  // entry count

        // Tag 0x0200 LONG[3] stored out-of-line (absolute offset patched later).
        append_u16le(&mn, 0x0200);
        append_u16le(&mn, 4);
        append_u32le(&mn, 3);
        append_u32le(&mn, 0);  // value offset placeholder

        append_u32le(&mn, 0);  // next IFD
        return mn;
    }

    static std::vector<std::byte> make_olympus_makernote_olympus_signature()
    {
        // Olympus MakerNote variant:
        // "OLYMPUS\0" + byte order marker + u16 + classic IFD at +12.
        // Sub-IFD offsets are relative to the MakerNote start, and are often
        // stored as LONG (not IFD) pointers.
        std::vector<std::byte> mn;
        append_bytes(&mn, "OLYMPUS");
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 3);
        EXPECT_EQ(mn.size(), 12U);

        // Root IFD at +12.
        append_u16le(&mn, 1);  // entry count

        const uint32_t sub_ifd_off = 12U + 18U;  // directly after this IFD

        // Tag 0x4000 (Main) LONG offset to sub-IFD (MakerNote-relative).
        append_u16le(&mn, 0x4000);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, sub_ifd_off);

        append_u32le(&mn, 0);  // next IFD
        EXPECT_EQ(mn.size(), sub_ifd_off);

        // Sub-IFD containing a single main tag (Quality).
        append_u16le(&mn, 1);  // entry count
        append_u16le(&mn, 0x0201);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 2);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);  // next IFD

        return mn;
    }

    static std::vector<std::byte>
    make_olympus_makernote_omsystem_nested_subifds()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "OM SYSTEM");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 3);
        EXPECT_EQ(mn.size(), 16U);

        static constexpr uint32_t kMainIfdOff     = 16U;
        static constexpr uint32_t kMainEntryCount = 2U;
        static constexpr uint32_t kMainIfdSize    = 2U + kMainEntryCount * 12U
                                                 + 4U;
        static constexpr uint32_t kEquipmentIfdOff = kMainIfdOff + kMainIfdSize;
        static constexpr uint32_t kEquipmentIfdSize     = 18U;
        static constexpr uint32_t kCameraSettingsIfdOff = kEquipmentIfdOff
                                                          + kEquipmentIfdSize;
        static constexpr uint32_t kCameraSettingsEntryCount = 3U;
        static constexpr uint32_t kCameraSettingsIfdSize
            = 2U + kCameraSettingsEntryCount * 12U + 4U;
        static constexpr uint32_t kAFTargetIfdOff = kCameraSettingsIfdOff
                                                    + kCameraSettingsIfdSize;
        static constexpr uint32_t kSubjectDetectIfdOff = kAFTargetIfdOff + 18U;

        append_u16le(&mn, static_cast<uint16_t>(kMainEntryCount));

        append_u16le(&mn, 0x2010);  // Equipment
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kEquipmentIfdOff);

        append_u16le(&mn, 0x2020);  // CameraSettings
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kCameraSettingsIfdOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kEquipmentIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 7);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kCameraSettingsIfdOff);

        append_u16le(&mn, static_cast<uint16_t>(kCameraSettingsEntryCount));

        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x030A);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, kAFTargetIfdOff);

        append_u16le(&mn, 0x030B);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, kSubjectDetectIfdOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kAFTargetIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0000);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 11);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kSubjectDetectIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000A);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 33);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);

        return mn;
    }

    static std::vector<std::byte>
    make_olympus_makernote_oldstyle_nested_subifds(uint32_t maker_note_off)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "OLYMP");
        mn.push_back(std::byte { 0 });
        append_u16le(&mn, 1);
        EXPECT_EQ(mn.size(), 8U);

        static constexpr uint32_t kMainIfdOff     = 8U;
        static constexpr uint32_t kMainEntryCount = 1U;
        static constexpr uint32_t kMainIfdSize    = 2U + kMainEntryCount * 12U
                                                 + 4U;
        static constexpr uint32_t kCameraSettingsIfdOff = kMainIfdOff
                                                          + kMainIfdSize;
        static constexpr uint32_t kCameraSettingsEntryCount = 3U;
        static constexpr uint32_t kCameraSettingsIfdSize
            = 2U + kCameraSettingsEntryCount * 12U + 4U;
        static constexpr uint32_t kAFTargetIfdOff = kCameraSettingsIfdOff
                                                    + kCameraSettingsIfdSize;
        static constexpr uint32_t kSubjectDetectIfdOff = kAFTargetIfdOff + 18U;

        append_u16le(&mn, static_cast<uint16_t>(kMainEntryCount));
        append_u16le(&mn, 0x2020);  // CameraSettings
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, maker_note_off + kCameraSettingsIfdOff);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kCameraSettingsIfdOff);

        append_u16le(&mn, static_cast<uint16_t>(kCameraSettingsEntryCount));

        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 2);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x030A);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, maker_note_off + kAFTargetIfdOff);

        append_u16le(&mn, 0x030B);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, maker_note_off + kSubjectDetectIfdOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kAFTargetIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0000);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 22);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kSubjectDetectIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x000A);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 44);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);

        return mn;
    }

    static std::vector<std::byte>
    make_olympus_makernote_omsystem_main_subifd_matrix()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "OM SYSTEM");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 3);
        EXPECT_EQ(mn.size(), 16U);

        static constexpr uint32_t kMainIfdOff     = 16U;
        static constexpr uint32_t kMainEntryCount = 8U;
        static constexpr uint32_t kMainIfdSize    = 2U + kMainEntryCount * 12U
                                                 + 4U;
        static constexpr uint32_t kSubIfdSize = 18U;

        static constexpr uint32_t kEquipmentIfdOff = kMainIfdOff + kMainIfdSize;
        static constexpr uint32_t kRawDevIfdOff    = kEquipmentIfdOff
                                                  + kSubIfdSize;
        static constexpr uint32_t kRawDev2IfdOff = kRawDevIfdOff + kSubIfdSize;
        static constexpr uint32_t kImageProcIfdOff = kRawDev2IfdOff
                                                     + kSubIfdSize;
        static constexpr uint32_t kFocusInfoIfdOff = kImageProcIfdOff
                                                     + kSubIfdSize;
        static constexpr uint32_t kFeTags0IfdOff = kFocusInfoIfdOff
                                                   + kSubIfdSize;
        static constexpr uint32_t kFeTags1IfdOff = kFeTags0IfdOff + kSubIfdSize;
        static constexpr uint32_t kRawInfoIfdOff = kFeTags1IfdOff + kSubIfdSize;

        append_u16le(&mn, static_cast<uint16_t>(kMainEntryCount));

        append_u16le(&mn, 0x2010);  // Equipment
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kEquipmentIfdOff);

        append_u16le(&mn, 0x2030);  // RawDevelopment
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kRawDevIfdOff);

        append_u16le(&mn, 0x2031);  // RawDevelopment2
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kRawDev2IfdOff);

        append_u16le(&mn, 0x2040);  // ImageProcessing
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kImageProcIfdOff);

        append_u16le(&mn, 0x2050);  // FocusInfo
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kFocusInfoIfdOff);

        append_u16le(&mn, 0x2100);  // FETags 0
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kFeTags0IfdOff);

        append_u16le(&mn, 0x2200);  // FETags 1
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kFeTags1IfdOff);

        append_u16le(&mn, 0x3000);  // RawInfo
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kRawInfoIfdOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kEquipmentIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 7);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kRawDevIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0000);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 3);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kRawDev2IfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 4);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kImageProcIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0000);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 5);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kFocusInfoIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0209);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 1);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kFeTags0IfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 6);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kFeTags1IfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0100);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 8);
        append_u16le(&mn, 0);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kRawInfoIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x0614);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 321);
        append_u32le(&mn, 0);

        return mn;
    }

    static std::vector<std::byte>
    make_olympus_makernote_omsystem_focusinfo_name_context(
        bool with_camera_settings_stabilization)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "OM SYSTEM");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 3);
        EXPECT_EQ(mn.size(), 16U);

        static constexpr uint32_t kMainIfdOff      = 16U;
        static constexpr uint32_t kMainEntryCount  = 2U;
        static constexpr uint32_t kSubIfdEntrySize = 18U;
        static constexpr uint32_t kMainIfdSize     = 2U + kMainEntryCount * 12U
                                                 + 4U;
        static constexpr uint32_t kCameraSettingsIfdOff = kMainIfdOff
                                                          + kMainIfdSize;
        static constexpr uint32_t kFocusInfoIfdOff = kCameraSettingsIfdOff
                                                     + kSubIfdEntrySize;
        static constexpr uint32_t kFocusInfoValueOff = kFocusInfoIfdOff
                                                       + kSubIfdEntrySize;

        append_u16le(&mn, static_cast<uint16_t>(kMainEntryCount));

        append_u16le(&mn, 0x2020);  // CameraSettings
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kCameraSettingsIfdOff);

        append_u16le(&mn, 0x2050);  // FocusInfo
        append_u16le(&mn, 13);
        append_u32le(&mn, 1);
        append_u32le(&mn, kFocusInfoIfdOff);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kCameraSettingsIfdOff);

        append_u16le(&mn, 1);
        if (with_camera_settings_stabilization) {
            append_u16le(&mn, 0x0604);
            append_u16le(&mn, 4);
            append_u32le(&mn, 1);
            append_u32le(&mn, 1);
        } else {
            append_u16le(&mn, 0x0100);
            append_u16le(&mn, 3);
            append_u32le(&mn, 1);
            append_u16le(&mn, 7);
            append_u16le(&mn, 0);
        }
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kFocusInfoIfdOff);

        append_u16le(&mn, 1);
        append_u16le(&mn, 0x1600);
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, kFocusInfoValueOff);
        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), kFocusInfoValueOff);

        for (uint8_t i = 0; i < 8U; ++i) {
            mn.push_back(std::byte { static_cast<uint8_t>(i + 1U) });
        }

        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_info_blocks()
    {
        // Nikon MakerNote with additional BinaryData information blocks:
        // PictureControlData, WorldTime, ISOInfo, HDRInfo, and LocationInfo.
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 6;
        append_u16le(&mn, kEntryCount);

        uint32_t value_off = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U
                             + 4U;

        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x01020304U);

        append_u16le(&mn, 0x0023);  // PictureControlData
        append_u16le(&mn, 7);
        append_u32le(&mn, 66);
        append_u32le(&mn, value_off);
        value_off += 66;

        append_u16le(&mn, 0x0024);  // WorldTime
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, value_off);
        value_off += 8;

        append_u16le(&mn, 0x0025);  // ISOInfo
        append_u16le(&mn, 7);
        append_u32le(&mn, 14);
        append_u32le(&mn, value_off);
        value_off += 14;

        append_u16le(&mn, 0x0035);  // HDRInfo
        append_u16le(&mn, 7);
        append_u32le(&mn, 8);
        append_u32le(&mn, value_off);
        value_off += 8;

        append_u16le(&mn, 0x0039);  // LocationInfo
        append_u16le(&mn, 7);
        append_u32le(&mn, 19);
        append_u32le(&mn, value_off);
        value_off += 19;

        append_u32le(&mn, 0);

        const uint32_t expected_value_start
            = 10U + 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;
        EXPECT_EQ(mn.size(), expected_value_start);

        {
            std::array<std::byte, 66> raw {};
            raw[0]    = std::byte { '0' };
            raw[1]    = std::byte { '2' };
            raw[2]    = std::byte { '0' };
            raw[3]    = std::byte { '0' };
            raw[4]    = std::byte { 'N' };
            raw[5]    = std::byte { 'E' };
            raw[6]    = std::byte { 'U' };
            raw[7]    = std::byte { 'T' };
            raw[8]    = std::byte { 'R' };
            raw[9]    = std::byte { 'A' };
            raw[10]   = std::byte { 'L' };
            raw[0x18] = std::byte { 'S' };
            raw[0x19] = std::byte { 'T' };
            raw[0x1A] = std::byte { 'A' };
            raw[0x1B] = std::byte { 'N' };
            raw[0x1C] = std::byte { 'D' };
            raw[0x1D] = std::byte { 'A' };
            raw[0x1E] = std::byte { 'R' };
            raw[0x1F] = std::byte { 'D' };
            raw[0x30] = std::byte { 5 };
            raw[0x31] = std::byte { 6 };
            raw[0x33] = std::byte { 7 };
            raw[0x35] = std::byte { 8 };
            raw[0x37] = std::byte { 9 };
            raw[0x39] = std::byte { 10 };
            raw[0x3B] = std::byte { 11 };
            raw[0x3D] = std::byte { 12 };
            raw[0x3F] = std::byte { 13 };
            raw[0x40] = std::byte { 14 };
            raw[0x41] = std::byte { 15 };
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        append_u16le(&mn, 0xFDE4U);
        mn.push_back(std::byte { 1 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });

        {
            std::array<std::byte, 14> raw {};
            raw[0]  = std::byte { 64 };
            raw[4]  = std::byte { 0x90 };
            raw[5]  = std::byte { 0x01 };
            raw[6]  = std::byte { 125 };
            raw[10] = std::byte { 0x20 };
            raw[11] = std::byte { 0x03 };
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        append_bytes(&mn, "0100");
        mn.push_back(std::byte { 1 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 3 });
        mn.push_back(std::byte { 4 });

        {
            std::array<std::byte, 19> raw {};
            raw[0]  = std::byte { '0' };
            raw[1]  = std::byte { '1' };
            raw[2]  = std::byte { '0' };
            raw[3]  = std::byte { '0' };
            raw[4]  = std::byte { 5 };
            raw[5]  = std::byte { 1 };
            raw[6]  = std::byte { 2 };
            raw[7]  = std::byte { 3 };
            raw[8]  = std::byte { 4 };
            raw[9]  = std::byte { 'T' };
            raw[10] = std::byte { 'O' };
            raw[11] = std::byte { 'K' };
            raw[12] = std::byte { 'Y' };
            raw[13] = std::byte { 'O' };
            raw[14] = std::byte { '-' };
            raw[15] = std::byte { 'J' };
            raw[16] = std::byte { 'P' };
            raw[17] = std::byte { 0 };
            raw[18] = std::byte { 0 };
            mn.insert(mn.end(), raw.begin(), raw.end());
        }

        return mn;
    }

    static std::vector<std::byte>
    make_nikon_makernote_with_preview_settings_and_aftune()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 4;
        append_u16le(&mn, kEntryCount);

        const uint32_t settings_off
            = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;
        const uint32_t aftune_off  = settings_off + 48U;
        const uint32_t preview_off = aftune_off + 4U;

        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x01020304U);

        append_u16le(&mn, 0x0011);  // PreviewIFD
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, preview_off);

        append_u16le(&mn, 0x004E);  // NikonSettings
        append_u16le(&mn, 7);
        append_u32le(&mn, 48U);
        append_u32le(&mn, settings_off);

        append_u16le(&mn, 0x00B9);  // AFTune
        append_u16le(&mn, 7);
        append_u32le(&mn, 4U);
        append_u32le(&mn, aftune_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + settings_off));

        {
            std::vector<std::byte> settings(48U, std::byte { 0 });
            write_u32le_at(&settings, 20U, 3U);

            write_u16le_at(&settings, 24U + 0U, 0x0001);
            write_u16be_at(&settings, 24U + 2U, 4);
            write_u32le_at(&settings, 24U + 4U, 6400U);

            write_u16le_at(&settings, 32U + 0U, 0x0046);
            write_u16be_at(&settings, 32U + 2U, 1);
            write_u32le_at(&settings, 32U + 4U, 1U);

            write_u16le_at(&settings, 40U + 0U, 0x0063);
            write_u16be_at(&settings, 40U + 2U, 3);
            write_u32le_at(&settings, 40U + 4U, 9U);

            mn.insert(mn.end(), settings.begin(), settings.end());
        }

        mn.push_back(std::byte { 1 });
        mn.push_back(std::byte { 4 });
        mn.push_back(std::byte { 0xFD });
        mn.push_back(std::byte { 5 });

        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + preview_off));

        append_u16le(&mn, 4);

        append_u16le(&mn, 0x0103);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 6);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0201);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x0200U);

        append_u16le(&mn, 0x0202);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x1234U);

        append_u16le(&mn, 0x0213);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 2);
        append_u16le(&mn, 0);

        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_colorbalancec_0104()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 1;
        append_u16le(&mn, kEntryCount);

        const uint32_t colorbalance_off
            = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;

        append_u16le(&mn, 0x0014);  // NRWData
        append_u16le(&mn, 7);
        append_u32le(&mn, 0x0124U);
        append_u32le(&mn, colorbalance_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + colorbalance_off));

        std::vector<std::byte> raw(0x0124U, std::byte { 0 });
        std::memcpy(raw.data(), "NRW 0104", 8U);
        write_u16le_at(&raw, 0x0020U, 200U);

        const uint32_t main_levels[4]     = { 444U, 512U, 513U, 396U };
        const uint32_t daylight_levels[4] = { 374U, 512U, 513U, 480U };
        const uint32_t cloudy_levels[4]   = { 410U, 512U, 513U, 437U };
        const uint32_t shade_levels[4]    = { 467U, 512U, 513U, 359U };
        const uint32_t tungsten_levels[4] = { 253U, 512U, 513U, 714U };
        const uint32_t fluor_w_levels[4]  = { 394U, 512U, 513U, 636U };
        const uint32_t fluor_n_levels[4]  = { 397U, 512U, 513U, 466U };
        const uint32_t fluor_d_levels[4]  = { 447U, 512U, 513U, 375U };
        const uint32_t mercury_levels[4]  = { 440U, 512U, 513U, 411U };
        const uint32_t custom_levels[4]   = { 0U, 0U, 0U, 0U };
        const uint32_t auto_levels[4]     = { 421U, 512U, 513U, 409U };
        const uint32_t* level_sets[11]    = {
            main_levels,     daylight_levels, cloudy_levels,  shade_levels,
            tungsten_levels, fluor_w_levels,  fluor_n_levels, fluor_d_levels,
            mercury_levels,  custom_levels,   auto_levels,
        };
        const uint32_t level_offsets[11] = {
            0x0038U, 0x004CU, 0x0060U, 0x0074U, 0x0088U, 0x009CU,
            0x00B0U, 0x00C4U, 0x00D8U, 0x0100U, 0x0114U,
        };
        for (size_t i = 0; i < 11U; ++i) {
            for (size_t k = 0; k < 4U; ++k) {
                write_u32le_at(&raw, level_offsets[i] + k * 4U,
                               level_sets[i][k]);
            }
        }
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_afinfo2_0101()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 1;
        append_u16le(&mn, kEntryCount);

        const uint32_t afinfo_off
            = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;

        append_u16le(&mn, 0x00B7);  // AFInfo2
        append_u16le(&mn, 7);
        append_u32le(&mn, 0x0053U);
        append_u32le(&mn, afinfo_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + afinfo_off));

        std::vector<std::byte> raw(0x0053U, std::byte { 0 });
        std::memcpy(raw.data(), "0101", 4U);
        raw[4] = std::byte { 1 };  // AFDetectionMethod = contrast detect
        raw[5] = std::byte { 2 };  // AFAreaMode
        raw[6] = std::byte { 1 };  // FocusPointSchema = 51-point
        for (size_t i = 0; i < 7U; ++i) {
            raw[0x0008U + i] = std::byte { static_cast<uint8_t>(i + 1U) };
            raw[0x0030U + i] = std::byte { static_cast<uint8_t>(0x10U + i) };
        }
        raw[0x001cU] = std::byte { 1 };
        raw[0x0044U] = std::byte { 5 };
        write_u16le_at(&raw, 0x0046U, 640U);
        write_u16le_at(&raw, 0x0048U, 480U);
        write_u16le_at(&raw, 0x004AU, 120U);
        write_u16le_at(&raw, 0x004CU, 90U);
        write_u16le_at(&raw, 0x004EU, 36U);
        write_u16le_at(&raw, 0x0050U, 24U);
        raw[0x0052U] = std::byte { 1 };

        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte> make_nikon_makernote_with_afinfo2_0301()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 1;
        append_u16le(&mn, kEntryCount);

        const uint32_t afinfo_off
            = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;

        append_u16le(&mn, 0x00B7);  // AFInfo2
        append_u16le(&mn, 7);
        append_u32le(&mn, 0x0039U);
        append_u32le(&mn, afinfo_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + afinfo_off));

        std::vector<std::byte> raw(0x0039U, std::byte { 0 });
        std::memcpy(raw.data(), "0301", 4U);
        raw[4]      = std::byte { 1 };
        raw[5]      = std::byte { 8 };
        raw[6]      = std::byte { 8 };
        raw[7]      = std::byte { 1 };
        raw[0x000a] = std::byte { 0xaa };
        raw[0x000b] = std::byte { 0xbb };
        raw[0x000c] = std::byte { 0xcc };
        raw[0x000d] = std::byte { 0xdd };
        raw[0x000e] = std::byte { 0xee };
        raw[0x000f] = std::byte { 0xff };
        raw[0x0010] = std::byte { 0x11 };
        raw[0x0011] = std::byte { 0x22 };
        raw[0x0012] = std::byte { 0x33 };
        raw[0x0013] = std::byte { 0x44 };
        raw[0x0014] = std::byte { 0x55 };
        raw[0x002a] = std::byte { 0x80 };
        raw[0x002b] = std::byte { 0x17 };
        raw[0x002c] = std::byte { 0xb0 };
        raw[0x002d] = std::byte { 0x0f };
        raw[0x002e] = std::byte { 0xc0 };
        raw[0x002f] = std::byte { 0x0b };
        raw[0x0030] = std::byte { 0xd8 };
        raw[0x0031] = std::byte { 0x07 };
        raw[0x0032] = std::byte { 0x9e };
        raw[0x0033] = std::byte { 0x00 };
        raw[0x0034] = std::byte { 0x8c };
        raw[0x0035] = std::byte { 0x00 };
        raw[0x0038] = std::byte { 5 };
        mn.insert(mn.end(), raw.begin(), raw.end());
        return mn;
    }

    static std::vector<std::byte>
    make_nikon_makernote_with_single_settings_long_tag(uint16_t settings_tag,
                                                       uint32_t value)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        static constexpr uint16_t kEntryCount = 2;
        append_u16le(&mn, kEntryCount);

        const uint32_t settings_off
            = 8U + 2U + static_cast<uint32_t>(kEntryCount) * 12U + 4U;

        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1);
        append_u32le(&mn, 0x01020304U);

        append_u16le(&mn, 0x004E);  // NikonSettings
        append_u16le(&mn, 7);
        append_u32le(&mn, 32U);
        append_u32le(&mn, settings_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(10U + settings_off));

        {
            std::vector<std::byte> settings(32U, std::byte { 0 });
            write_u32le_at(&settings, 20U, 1U);

            write_u16le_at(&settings, 24U + 0U, settings_tag);
            write_u16be_at(&settings, 24U + 2U, 4);
            write_u32le_at(&settings, 24U + 4U, value);

            mn.insert(mn.end(), settings.begin(), settings.end());
        }

        return mn;
    }

    static std::vector<std::byte>
    make_nikon_makernote_with_single_main_long_tag(uint16_t tag, uint32_t value)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, tag);
        append_u16le(&mn, 4);
        append_u32le(&mn, 1U);
        append_u32le(&mn, value);
        append_u32le(&mn, 0);

        return mn;
    }

    static std::vector<std::byte>
    make_nikon_makernote_with_single_main_bytes_tag(
        uint16_t tag, std::span<const std::byte> value)
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "Nikon");
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 2 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 10U);

        append_bytes(&mn, "II");
        append_u16le(&mn, 42);
        append_u32le(&mn, 8);

        append_u16le(&mn, 1);
        append_u16le(&mn, tag);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(value.size()));
        append_u32le(&mn, 26U);
        append_u32le(&mn, 0);

        mn.insert(mn.end(), value.begin(), value.end());
        return mn;
    }

    static std::vector<std::byte> make_panasonic_makernote_with_subdirs()
    {
        // Minimal Panasonic MakerNote sample:
        // classic IFD at offset 0 with UNDEFINED binary sub-blocks:
        // - FaceDetInfo (0x004e)
        // - FaceRecInfo (0x0061)
        // - TimeInfo (0x2003)

        // FaceDetInfo: int16u format (word offsets).
        std::vector<std::byte> facedet;
        append_u16le(&facedet, 1);   // NumFacePositions
        append_u16le(&facedet, 10);  // X
        append_u16le(&facedet, 20);  // Y
        append_u16le(&facedet, 30);  // W
        append_u16le(&facedet, 40);  // H
        EXPECT_EQ(facedet.size(), 10U);

        // FaceRecInfo: byte offsets.
        std::vector<std::byte> facerec(52, std::byte { 0 });
        write_u16le_at(&facerec, 0, 1);  // FacesRecognized
        {
            const std::string_view name = "Bob";
            for (size_t i = 0; i < name.size() && (4U + i) < facerec.size();
                 ++i) {
                facerec[4U + i] = std::byte { static_cast<uint8_t>(name[i]) };
            }
        }
        write_u16le_at(&facerec, 24U + 0, 1);
        write_u16le_at(&facerec, 24U + 2, 2);
        write_u16le_at(&facerec, 24U + 4, 3);
        write_u16le_at(&facerec, 24U + 6, 4);
        {
            const std::string_view age = "25";
            for (size_t i = 0; i < age.size() && (32U + i) < facerec.size();
                 ++i) {
                facerec[32U + i] = std::byte { static_cast<uint8_t>(age[i]) };
            }
        }
        EXPECT_EQ(facerec.size(), 52U);

        // TimeInfo: BCD date-time at 0..7 and shot number at 16..19.
        std::vector<std::byte> timeinfo(20, std::byte { 0xFF });
        // 2024:06:27 12:53:52.54 (BCD nibbles).
        timeinfo[0] = std::byte { 0x20 };
        timeinfo[1] = std::byte { 0x24 };
        timeinfo[2] = std::byte { 0x06 };
        timeinfo[3] = std::byte { 0x27 };
        timeinfo[4] = std::byte { 0x12 };
        timeinfo[5] = std::byte { 0x53 };
        timeinfo[6] = std::byte { 0x52 };
        timeinfo[7] = std::byte { 0x54 };
        write_u32le_at(&timeinfo, 16U, 123);
        EXPECT_EQ(timeinfo.size(), 20U);

        std::vector<std::byte> mn;
        append_u16le(&mn, 3);  // entry count

        // FaceDetInfo (UNDEFINED, out-of-line value offset patched by caller).
        append_u16le(&mn, 0x004e);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(facedet.size()));
        append_u32le(&mn, 0);

        // FaceRecInfo (UNDEFINED, out-of-line value offset patched by caller).
        append_u16le(&mn, 0x0061);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(facerec.size()));
        append_u32le(&mn, 0);

        // TimeInfo (UNDEFINED, out-of-line value offset patched by caller).
        append_u16le(&mn, 0x2003);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(timeinfo.size()));
        append_u32le(&mn, 0);

        append_u32le(&mn, 0);  // next IFD

        mn.insert(mn.end(), facedet.begin(), facedet.end());
        mn.insert(mn.end(), facerec.begin(), facerec.end());
        mn.insert(mn.end(), timeinfo.begin(), timeinfo.end());
        return mn;
    }

    static std::vector<std::byte>
    make_panasonic_makernote_with_extended_subdirs(bool truncate_next_ifd)
    {
        // Extended Panasonic MakerNote sample:
        // - FaceDetInfo with 5 face positions
        // - FaceRecInfo with 3 recognized faces
        // - TimeInfo with both BCD datetime and TimeLapseShotNumber

        std::vector<std::byte> facedet(42, std::byte { 0 });
        write_u16le_at(&facedet, 0, 5);
        {
            static constexpr uint16_t kFaceOffsets[5]
                = { 0x0001, 0x0005, 0x0009, 0x000D, 0x0011 };
            static constexpr uint16_t kFaceData[5][4] = {
                { 10, 20, 30, 40 },     { 50, 60, 70, 80 },
                { 90, 100, 110, 120 },  { 130, 140, 150, 160 },
                { 170, 180, 190, 200 },
            };
            for (uint32_t i = 0; i < 5U; ++i) {
                const size_t byte_off = size_t(kFaceOffsets[i]) * 2U;
                for (uint32_t j = 0; j < 4U; ++j) {
                    write_u16le_at(&facedet, byte_off + size_t(j) * 2U,
                                   kFaceData[i][j]);
                }
            }
        }

        std::vector<std::byte> facerec(148, std::byte { 0 });
        write_u16le_at(&facerec, 0, 3);
        {
            static constexpr std::string_view kNames[3] = { "Bob", "Ana",
                                                            "Eve" };
            static constexpr std::string_view kAges[3]  = { "25", "30", "19" };
            static constexpr uint16_t kPos[3][4]        = {
                { 1, 2, 3, 4 },
                { 5, 6, 7, 8 },
                { 9, 10, 11, 12 },
            };
            for (uint32_t i = 0; i < 3U; ++i) {
                const size_t name_off = 4U + size_t(i) * 48U;
                const size_t pos_off  = 24U + size_t(i) * 48U;
                const size_t age_off  = 32U + size_t(i) * 48U;
                for (size_t j = 0; j < kNames[i].size(); ++j) {
                    facerec[name_off + j]
                        = std::byte { static_cast<uint8_t>(kNames[i][j]) };
                }
                for (uint32_t j = 0; j < 4U; ++j) {
                    write_u16le_at(&facerec, pos_off + size_t(j) * 2U,
                                   kPos[i][j]);
                }
                for (size_t j = 0; j < kAges[i].size(); ++j) {
                    facerec[age_off + j]
                        = std::byte { static_cast<uint8_t>(kAges[i][j]) };
                }
            }
        }

        std::vector<std::byte> timeinfo(20, std::byte { 0xFF });
        timeinfo[0] = std::byte { 0x20 };
        timeinfo[1] = std::byte { 0x24 };
        timeinfo[2] = std::byte { 0x06 };
        timeinfo[3] = std::byte { 0x27 };
        timeinfo[4] = std::byte { 0x12 };
        timeinfo[5] = std::byte { 0x53 };
        timeinfo[6] = std::byte { 0x52 };
        timeinfo[7] = std::byte { 0x54 };
        write_u32le_at(&timeinfo, 16U, 321U);

        std::vector<std::byte> mn;
        append_u16le(&mn, 3);

        append_u16le(&mn, 0x004e);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(facedet.size()));
        append_u32le(&mn, 0);

        append_u16le(&mn, 0x0061);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(facerec.size()));
        append_u32le(&mn, 0);

        append_u16le(&mn, 0x2003);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(timeinfo.size()));
        append_u32le(&mn, 0);

        if (!truncate_next_ifd) {
            append_u32le(&mn, 0);
        }

        mn.insert(mn.end(), facedet.begin(), facedet.end());
        mn.insert(mn.end(), facerec.begin(), facerec.end());
        mn.insert(mn.end(), timeinfo.begin(), timeinfo.end());
        return mn;
    }

    static std::vector<std::byte> make_panasonic_type2_makernote()
    {
        // Minimal Panasonic Type2 MakerNote sample (fixed-layout binary).
        std::vector<std::byte> mn;
        append_bytes(&mn, "TEST");  // MakerNoteType (string[4])
        append_u16le(&mn, 0);
        append_u16le(&mn, 42);  // Gain (word offset 3 -> byte offset 6)
        EXPECT_EQ(mn.size(), 8U);
        return mn;
    }


    static std::vector<std::byte> make_pentax_makernote()
    {
        // Minimal Pentax MakerNote sample:
        // "AOC\0II" + u16le(count) + classic IFD entries at +8.
        std::vector<std::byte> mn;
        append_bytes(&mn, "AOC");
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 1);
        EXPECT_EQ(mn.size(), 8U);

        // Tag 0x0001 SHORT value 2 (inline).
        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1);
        append_u16le(&mn, 2);
        append_u16le(&mn, 0);

        append_u32le(&mn, 0);  // next IFD
        return mn;
    }

    static std::vector<std::byte> make_pentax_makernote_with_binary_subdirs()
    {
        // Dense Pentax sample:
        // - inline UNDEFINED[4] ShakeReductionInfo -> mk_pentax_srinfo_0
        // - inline BYTE scalar FaceInfo -> mk_pentax_faceinfo_0
        // - out-of-line UNDEFINED[21] AEInfo -> mk_pentax_aeinfo2_0
        // - out-of-line UNDEFINED[6] ShotInfo -> mk_pentax_shotinfo_0
        std::vector<std::byte> mn;
        append_bytes(&mn, "AOC");
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");

        static constexpr uint16_t kEntryCount = 4;
        append_u16le(&mn, kEntryCount);

        const uint32_t aeinfo_off = 8U + uint32_t(kEntryCount) * 12U + 4U;
        const uint32_t shot_off   = aeinfo_off + 21U;

        append_u16le(&mn, 0x005C);
        append_u16le(&mn, 7);
        append_u32le(&mn, 4U);
        append_u32le(&mn, 0x44332211U);

        append_u16le(&mn, 0x0060);
        append_u16le(&mn, 1);
        append_u32le(&mn, 1U);
        append_u32le(&mn, 3U);

        append_u16le(&mn, 0x0206);
        append_u16le(&mn, 7);
        append_u32le(&mn, 21U);
        append_u32le(&mn, aeinfo_off);

        append_u16le(&mn, 0x0226);
        append_u16le(&mn, 7);
        append_u32le(&mn, 6U);
        append_u32le(&mn, shot_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(aeinfo_off));

        for (uint8_t i = 0; i < 21U; ++i) {
            mn.push_back(std::byte { static_cast<uint8_t>(i + 1U) });
        }
        EXPECT_EQ(mn.size(), static_cast<size_t>(shot_off));

        for (uint8_t i = 0; i < 6U; ++i) {
            mn.push_back(std::byte { static_cast<uint8_t>(0xA0U + i) });
        }
        return mn;
    }

    static std::vector<std::byte> make_pentax_type2_makernote()
    {
        // Optio 330/430 route: classic Pentax MakerNote bytes, but model-driven
        // decode should land them under mk_pentax_type2_0 instead of mk_pentax0.
        std::vector<std::byte> mn;
        append_bytes(&mn, "AOC");
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");

        static constexpr uint16_t kEntryCount = 4;
        append_u16le(&mn, kEntryCount);

        append_u16le(&mn, 0x0001);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 2U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x0004);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 1U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x0005);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 7U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x1000);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 0x1234U);
        append_u16le(&mn, 0U);

        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_pentax_makernote_with_main_0062()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "AOC");
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");
        append_u16le(&mn, 1);

        append_u16le(&mn, 0x0062);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 7U);
        append_u16le(&mn, 0U);

        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_pentax_makernote_with_zero_face_tables()
    {
        // FacePos/FaceSize should only be expanded when the MakerNote reports
        // actual faces. This sample keeps the raw tables but sets face count 0.
        std::vector<std::byte> mn;
        append_bytes(&mn, "AOC");
        mn.push_back(std::byte { 0 });
        append_bytes(&mn, "II");

        static constexpr uint16_t kEntryCount = 3;
        append_u16le(&mn, kEntryCount);

        const uint32_t facepos_off  = 8U + uint32_t(kEntryCount) * 12U + 4U;
        const uint32_t facesize_off = facepos_off + 4U;

        append_u16le(&mn, 0x0060);
        append_u16le(&mn, 1);
        append_u32le(&mn, 1U);
        append_u32le(&mn, 0U);

        append_u16le(&mn, 0x0227);
        append_u16le(&mn, 7);
        append_u32le(&mn, 4U);
        append_u32le(&mn, facepos_off);

        append_u16le(&mn, 0x0228);
        append_u16le(&mn, 7);
        append_u32le(&mn, 4U);
        append_u32le(&mn, facesize_off);

        append_u32le(&mn, 0);
        EXPECT_EQ(mn.size(), static_cast<size_t>(facepos_off));

        mn.push_back(std::byte { 0x10 });
        mn.push_back(std::byte { 0x11 });
        mn.push_back(std::byte { 0x12 });
        mn.push_back(std::byte { 0x13 });
        EXPECT_EQ(mn.size(), static_cast<size_t>(facesize_off));

        mn.push_back(std::byte { 0x20 });
        mn.push_back(std::byte { 0x21 });
        mn.push_back(std::byte { 0x22 });
        mn.push_back(std::byte { 0x23 });
        return mn;
    }

    static std::vector<std::byte> make_ricoh_type2_makernote()
    {
        // Minimal Ricoh Type2 sample:
        // "RICOH\0" + 2 bytes padding + little-endian Type2 IFD at +12.
        std::vector<std::byte> mn;
        append_bytes(&mn, "RICOH");
        mn.push_back(std::byte { 0 });
        append_u16le(&mn, 0);

        static constexpr uint16_t kEntryCount = 2;
        append_u16le(&mn, kEntryCount);
        append_u16le(&mn, 0);

        append_u16le(&mn, 0x0207);
        append_u16le(&mn, 2);
        append_u32le(&mn, 5U);
        const size_t model_off_pos = mn.size();
        append_u32le(&mn, 0U);

        append_u16le(&mn, 0x0300);
        append_u16le(&mn, 2);
        append_u32le(&mn, 6U);
        const size_t make_off_pos = mn.size();
        append_u32le(&mn, 0U);

        append_u32le(&mn, 0);

        const uint32_t model_off = static_cast<uint32_t>(mn.size());
        write_u32le_at(&mn, model_off_pos, model_off);

        append_bytes(&mn, "GRIII");
        mn.push_back(std::byte { 0 });

        const uint32_t make_off = static_cast<uint32_t>(mn.size());
        write_u32le_at(&mn, make_off_pos, make_off);

        append_bytes(&mn, "RICOH");
        mn.push_back(std::byte { 0 });
        return mn;
    }

    static std::vector<std::byte> make_ricoh_classic_makernote()
    {
        // Ricoh classic offsets use Start=$valuePtr+8. Keep the raw offset
        // itself in range as required by the established IFD heuristic.
        static constexpr uint32_t kStoredValueOff = 26U;
        static constexpr uint32_t kPayloadOff     = kStoredValueOff + 8U;

        std::vector<std::byte> mn(8U, std::byte { 0 });
        append_u16le(&mn, 1U);
        append_u16le(&mn, 0x1001U);  // ImageInfo
        append_u16le(&mn, 7U);       // UNDEFINED
        append_u32le(&mn, 6U);
        append_u32le(&mn, kStoredValueOff);
        append_u32le(&mn, 0U);
        mn.resize(kPayloadOff, std::byte { 0 });
        for (uint8_t value = 1U; value <= 6U; ++value) {
            mn.push_back(std::byte { value });
        }
        return mn;
    }

    static std::vector<std::byte> make_ricoh_type2_padded_ifd_makernote()
    {
        std::vector<std::byte> mn;
        append_bytes(&mn, "II");
        append_u16le(&mn, 42U);
        append_u32le(&mn, 8U);

        static constexpr uint16_t kEntryCount = 3U;
        append_u16le(&mn, kEntryCount);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0x0104U);
        append_u16le(&mn, 4U);
        append_u32le(&mn, 1U);
        append_u32le(&mn, 1U);

        const size_t model_off_pos = mn.size() + 8U;
        append_u16le(&mn, 0x0207U);
        append_u16le(&mn, 2U);
        append_u32le(&mn, 5U);
        append_u32le(&mn, 0U);

        const size_t make_off_pos = mn.size() + 8U;
        append_u16le(&mn, 0x0300U);
        append_u16le(&mn, 2U);
        append_u32le(&mn, 6U);
        append_u32le(&mn, 0U);

        append_u32le(&mn, 0U);

        const uint32_t model_off = static_cast<uint32_t>(mn.size());
        write_u32le_at(&mn, model_off_pos, model_off);
        append_bytes(&mn, "HZ15");
        mn.push_back(std::byte { 0 });

        const uint32_t make_off = static_cast<uint32_t>(mn.size());
        write_u32le_at(&mn, make_off_pos, make_off);
        append_bytes(&mn, "RICOH");
        mn.push_back(std::byte { 0 });
        return mn;
    }

    static std::vector<std::byte> make_samsung_stmn_makernote()
    {
        // Minimal Samsung STMN MakerNote sample:
        // - MakerNoteVersion (8 bytes): "STMN100\0"
        // - PreviewImageStart (u32le) at +8
        // - PreviewImageLength (u32le) at +12
        // - SamsungIFD at +44:
        //     u32le(entry_count=1) + entry(12) + next_ifd(4) + payload...
        std::vector<std::byte> mn;
        append_bytes(&mn, "STMN100");
        mn.push_back(std::byte { 0 });
        EXPECT_EQ(mn.size(), 8U);

        append_u32le(&mn, 0x12345678U);  // PreviewImageStart
        append_u32le(&mn, 0x00010002U);  // PreviewImageLength
        EXPECT_EQ(mn.size(), 16U);

        // Fill reserved slots up to tag 11 (offset 44).
        mn.resize(44U, std::byte { 0 });
        EXPECT_EQ(mn.size(), 44U);

        // SamsungIFD: one ASCII tag whose out-of-line value is at base+0.
        append_u32le(&mn, 1);  // entry count (u32le)
        append_u16le(&mn, 0x0004);
        append_u16le(&mn, 2);  // ASCII
        append_u32le(&mn, 6);  // count
        append_u32le(&mn, 0);  // offset relative to end-of-IFD (base)
        append_u32le(&mn, 0);  // next IFD

        EXPECT_EQ(mn.size(), 64U);
        append_bytes(&mn, "HELLO");
        mn.push_back(std::byte { 0 });
        return mn;
    }

    static std::vector<std::byte> make_samsung_type2_makernote()
    {
        // Minimal Samsung Type2 MakerNote sample:
        // classic IFD at offset 0 with one unknown Type2 tag and
        // PictureWizard (0x0021) UNDEFINED[10].
        std::vector<std::byte> mn;
        append_u16le(&mn, 2);  // entry count

        append_u16le(&mn, 0x0004);
        append_u16le(&mn, 7);
        append_u32le(&mn, 4);
        append_bytes(&mn, "ABCD");

        append_u16le(&mn, 0x0021);  // PictureWizard
        append_u16le(&mn, 7);       // UNDEFINED
        append_u32le(&mn, 10);      // count (5 * u16)
        append_u32le(&mn, 30);      // value offset (payload starts at +30)

        append_u32le(&mn, 0);  // next IFD
        EXPECT_EQ(mn.size(), 30U);

        append_u16le(&mn, 1);
        append_u16le(&mn, 2);
        append_u16le(&mn, 3);
        append_u16le(&mn, 4);
        append_u16le(&mn, 5);
        EXPECT_EQ(mn.size(), 40U);
        return mn;
    }

    static std::vector<std::byte>
    make_samsung_type2_makernote_u16_picturewizard()
    {
        // Samsung Type2 variant where PictureWizard is already typed as SHORT[5].
        std::vector<std::byte> mn;
        append_u16le(&mn, 1);  // entry count

        append_u16le(&mn, 0x0021);  // PictureWizard
        append_u16le(&mn, 3);       // SHORT
        append_u32le(&mn, 5);       // count
        append_u32le(&mn, 18);      // out-of-line payload starts at +18

        append_u32le(&mn, 0);  // next IFD
        EXPECT_EQ(mn.size(), 18U);

        append_u16le(&mn, 11);
        append_u16le(&mn, 22);
        append_u16le(&mn, 33);
        append_u16le(&mn, 44);
        append_u16le(&mn, 55);
        EXPECT_EQ(mn.size(), 28U);
        return mn;
    }

    static std::vector<std::byte>
    make_samsung_type2_makernote_with_duplicate_picturewizard()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 3);  // entry count

        // The two PictureWizard values are followed by another directory
        // entry. Their derived entries grow MetaStore while this directory is
        // still being scanned.
        append_classic_ifd_entry_le(&mn, 0x0021, 7, 10, 42);
        append_classic_ifd_entry_le(&mn, 0x0021, 7, 10, 52);
        append_classic_ifd_entry_le(&mn, 0xA003, 3, 1, 0xBEEF);
        append_u32le(&mn, 0);  // next IFD
        EXPECT_EQ(mn.size(), 42U);

        for (uint16_t value = 1; value <= 5; ++value) {
            append_u16le(&mn, value);
        }
        for (uint16_t value = 11; value <= 55; value += 11) {
            append_u16le(&mn, value);
        }
        EXPECT_EQ(mn.size(), 62U);
        return mn;
    }

    static std::vector<std::byte>
    make_samsung_type2_makernote_with_a002_and_a003()
    {
        std::vector<std::byte> mn;
        append_u16le(&mn, 2);

        append_u16le(&mn, 0xA002);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 0x1234U);
        append_u16le(&mn, 0U);

        append_u16le(&mn, 0xA003);
        append_u16le(&mn, 3);
        append_u32le(&mn, 1U);
        append_u16le(&mn, 0x5678U);
        append_u16le(&mn, 0U);

        append_u32le(&mn, 0);
        return mn;
    }

    static std::vector<std::byte> make_samsung_makernote_compat_digits()
    {
        // Non-IFD Samsung maker note for the compatibility fallback:
        // bytes[10..13] are decimal digits, so tag 0x0000 becomes fixed text.
        std::vector<std::byte> mn(16U, std::byte { 0 });
        mn[0]  = std::byte { 'B' };
        mn[1]  = std::byte { 'A' };
        mn[2]  = std::byte { 'D' };
        mn[3]  = std::byte { '!' };
        mn[10] = std::byte { '2' };
        mn[11] = std::byte { '0' };
        mn[12] = std::byte { '2' };
        mn[13] = std::byte { '4' };
        return mn;
    }

    static std::vector<std::byte> make_sony_makernote_tag9050b_ciphered()
    {
        // Minimal Sony MakerNote:
        // Classic IFD at offset 0, but out-of-line value offsets are absolute
        // (relative to outer TIFF stream).
        //
        // We include only Tag9050 (UNDEFINED bytes), containing the ciphered
        // BinaryData sub-block that OpenMeta decodes into a derived IFD.
        const size_t payload_size = 0x90;
        std::vector<std::byte> plain(payload_size, std::byte { 0 });

        // Shutter (u16[3]) at 0x0026.
        plain[0x0026] = std::byte { 0x01 };
        plain[0x0027] = std::byte { 0x00 };
        plain[0x0028] = std::byte { 0x02 };
        plain[0x0029] = std::byte { 0x00 };
        plain[0x002A] = std::byte { 0x03 };
        plain[0x002B] = std::byte { 0x00 };

        // ShutterCount (u32) at 0x003A.
        plain[0x003A] = std::byte { 0x11 };
        plain[0x003B] = std::byte { 0x22 };
        plain[0x003C] = std::byte { 0x33 };
        plain[0x003D] = std::byte { 0x44 };

        // InternalSerialNumber (6 bytes) at 0x0088.
        plain[0x0088] = std::byte { 0x01 };
        plain[0x0089] = std::byte { 0x02 };
        plain[0x008A] = std::byte { 0x03 };
        plain[0x008B] = std::byte { 0x04 };
        plain[0x008C] = std::byte { 0x05 };
        plain[0x008D] = std::byte { 0x06 };

        std::vector<std::byte> cipher(payload_size, std::byte { 0 });
        for (size_t i = 0; i < plain.size(); ++i) {
            const uint8_t p = static_cast<uint8_t>(plain[i]);
            cipher[i]       = std::byte { sony_encipher_byte(p) };
        }

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);  // entry count
        append_u16le(&mn, 0x9050);
        append_u16le(&mn, 7);  // UNDEFINED
        append_u32le(&mn, static_cast<uint32_t>(cipher.size()));
        append_u32le(&mn, 0);  // value offset placeholder (patched by caller)
        append_u32le(&mn, 0);  // next IFD

        mn.insert(mn.end(), cipher.begin(), cipher.end());
        return mn;
    }

    static std::vector<std::byte>
    make_sony_makernote_ciphered_blob(uint16_t tag,
                                      std::span<const std::byte> plain)
    {
        std::vector<std::byte> cipher(plain.size(), std::byte { 0 });
        for (size_t i = 0; i < plain.size(); ++i) {
            const uint8_t p = static_cast<uint8_t>(plain[i]);
            cipher[i]       = std::byte { sony_encipher_byte(p) };
        }

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);  // entry count
        append_u16le(&mn, tag);
        append_u16le(&mn, 7);  // UNDEFINED
        append_u32le(&mn, static_cast<uint32_t>(cipher.size()));
        append_u32le(&mn, 0);  // value offset placeholder (absolute)
        append_u32le(&mn, 0);  // next IFD

        mn.insert(mn.end(), cipher.begin(), cipher.end());
        return mn;
    }

    static std::vector<std::byte>
    make_sony_makernote_tag9400_ciphered_with_v0(uint8_t v0)
    {
        std::vector<std::byte> plain(0x140, std::byte { 0 });

        // v0 != 0x0C so the default decoder path stays on tag9400c.
        plain[0x0000] = std::byte { v0 };

        plain[0x0009] = std::byte { 1 };
        plain[0x000A] = std::byte { 2 };
        plain[0x0016] = std::byte { 3 };
        plain[0x001E] = std::byte { 4 };
        plain[0x0029] = std::byte { 5 };
        plain[0x002A] = std::byte { 6 };

        plain[0x0012] = std::byte { 0x44 };
        plain[0x0013] = std::byte { 0x33 };
        plain[0x0014] = std::byte { 0x22 };
        plain[0x0015] = std::byte { 0x11 };

        plain[0x001A] = std::byte { 0x88 };
        plain[0x001B] = std::byte { 0x77 };
        plain[0x001C] = std::byte { 0x66 };
        plain[0x001D] = std::byte { 0x55 };

        plain[0x0053] = std::byte { 0xE7 };
        plain[0x0054] = std::byte { 0x07 };
        plain[0x0133] = std::byte { 7 };
        plain[0x0139] = std::byte { 23 };
        plain[0x013F] = std::byte { 7 };

        return make_sony_makernote_ciphered_blob(0x9400, plain);
    }

    static std::vector<std::byte>
    make_sony_makernote_tag9400c_release_year_width_ciphered()
    {
        std::vector<std::byte> plain(0x140U, std::byte { 0 });
        plain[0x0000U] = std::byte { 0x07 };
        plain[0x0053U] = std::byte { 14U };
        plain[0x0054U] = std::byte { 0x49U };
        return make_sony_makernote_ciphered_blob(0x9400U, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9400_ciphered()
    {
        return make_sony_makernote_tag9400_ciphered_with_v0(0x07);
    }

    static std::vector<std::byte> make_sony_makernote_tag9400b_ciphered()
    {
        std::vector<std::byte> plain(0x60, std::byte { 0 });

        plain[0x0000] = std::byte { 0x0C };

        write_u32le_at(&plain, 0x0008, 0x01020304U);
        write_u32le_at(&plain, 0x000C, 0x05060708U);
        plain[0x0010] = std::byte { 2 };
        write_u32le_at(&plain, 0x0016, 0x11223344U);
        plain[0x001E] = std::byte { 6 };
        plain[0x0024] = std::byte { 3 };
        plain[0x0025] = std::byte { 8 };
        write_u16le_at(&plain, 0x003F, 0x0123U);
        plain[0x0046] = std::byte { 21 };

        return make_sony_makernote_ciphered_blob(0x9400, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9401_ciphered()
    {
        std::vector<std::byte> plain(0x03E7, std::byte { 0 });

        // First known ISOInfo candidate:
        //   setting at +0, min at +2, max at +4.
        plain[0x03E2] = std::byte { 0x00 };
        plain[0x03E4] = std::byte { 16 };
        plain[0x03E6] = std::byte { 32 };

        return make_sony_makernote_ciphered_blob(0x9401, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9405b_ciphered()
    {
        std::vector<std::byte> plain(0x03F8, std::byte { 0 });

        plain[0x0004] = std::byte { 0x34 };
        plain[0x0005] = std::byte { 0x12 };

        plain[0x0010] = std::byte { 0x01 };
        plain[0x0011] = std::byte { 0x00 };
        plain[0x0012] = std::byte { 0x00 };
        plain[0x0013] = std::byte { 0x00 };
        plain[0x0014] = std::byte { 0xFA };
        plain[0x0015] = std::byte { 0x00 };
        plain[0x0016] = std::byte { 0x00 };
        plain[0x0017] = std::byte { 0x00 };

        plain[0x0024] = std::byte { 0x78 };
        plain[0x0025] = std::byte { 0x56 };
        plain[0x0026] = std::byte { 0x34 };
        plain[0x0027] = std::byte { 0x12 };

        plain[0x005E] = std::byte { 9 };
        plain[0x0060] = std::byte { 0xBC };
        plain[0x0061] = std::byte { 0x0A };

        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(int(i) - 8);
            write_u16le_at(&plain, 0x0064U + i * 2U, static_cast<uint16_t>(v));
        }

        write_u16le_at(&plain, 0x0342, 0x1342U);
        write_u16le_at(&plain, 0x034E, 0x134EU);
        write_u16le_at(&plain, 0x035A, 0x135AU);

        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(40 + int(i));
            write_u16le_at(&plain, 0x034AU + i * 2U, static_cast<uint16_t>(v));
            write_u16le_at(&plain, 0x0350U + i * 2U,
                           static_cast<uint16_t>(60 + int(i)));
            write_u16le_at(&plain, 0x035CU + i * 2U,
                           static_cast<uint16_t>(80 + int(i)));
            write_u16le_at(&plain, 0x0368U + i * 2U,
                           static_cast<uint16_t>(100 + int(i)));
        }
        for (size_t i = 0; i < 32; ++i) {
            write_u16le_at(&plain, 0x037CU + i * 2U,
                           static_cast<uint16_t>(120 + int(i)));
            write_u16le_at(&plain, 0x0384U + i * 2U,
                           static_cast<uint16_t>(160 + int(i)));
            write_u16le_at(&plain, 0x039CU + i * 2U,
                           static_cast<uint16_t>(200 + int(i)));
            write_u16le_at(&plain, 0x03B0U + i * 2U,
                           static_cast<uint16_t>(240 + int(i)));
            write_u16le_at(&plain, 0x03B8U + i * 2U,
                           static_cast<uint16_t>(280 + int(i)));
        }

        return make_sony_makernote_ciphered_blob(0x9405, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9405b_rx100m4_ciphered()
    {
        std::vector<std::byte> plain(0x0360, std::byte { 0 });

        plain[0x0004] = std::byte { 0x34 };
        plain[0x0005] = std::byte { 0x12 };

        plain[0x0010] = std::byte { 0x01 };
        plain[0x0011] = std::byte { 0x00 };
        plain[0x0012] = std::byte { 0x00 };
        plain[0x0013] = std::byte { 0x00 };
        plain[0x0014] = std::byte { 0xFA };
        plain[0x0015] = std::byte { 0x00 };
        plain[0x0016] = std::byte { 0x00 };
        plain[0x0017] = std::byte { 0x00 };

        plain[0x0024] = std::byte { 0x78 };
        plain[0x0025] = std::byte { 0x56 };
        plain[0x0026] = std::byte { 0x34 };
        plain[0x0027] = std::byte { 0x12 };

        plain[0x005E] = std::byte { 9 };
        plain[0x0060] = std::byte { 0xBC };
        plain[0x0061] = std::byte { 0x0A };

        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(int(i) - 8);
            write_u16le_at(&plain, 0x0064U + i * 2U, static_cast<uint16_t>(v));
        }

        write_u16le_at(&plain, 0x035A, 0x135AU);
        return make_sony_makernote_ciphered_blob(0x9405, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9416_ciphered()
    {
        std::vector<std::byte> plain(0x0988, std::byte { 0 });

        plain[0x0000] = std::byte { 0x10 };
        plain[0x0004] = std::byte { 0x39 };
        plain[0x0005] = std::byte { 0x05 };

        plain[0x000C] = std::byte { 0x05 };
        plain[0x000D] = std::byte { 0x00 };
        plain[0x000E] = std::byte { 0x00 };
        plain[0x000F] = std::byte { 0x00 };
        plain[0x0010] = std::byte { 0x08 };
        plain[0x0011] = std::byte { 0x00 };
        plain[0x0012] = std::byte { 0x00 };
        plain[0x0013] = std::byte { 0x00 };

        plain[0x001D] = std::byte { 0xEF };
        plain[0x001E] = std::byte { 0xCD };
        plain[0x001F] = std::byte { 0xAB };
        plain[0x0020] = std::byte { 0x89 };

        plain[0x002B] = std::byte { 7 };
        plain[0x0048] = std::byte { 3 };
        plain[0x004B] = std::byte { 0x80 };
        plain[0x004C] = std::byte { 0x07 };

        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(20 + int(i));
            write_u16le_at(&plain, 0x004FU + i * 2U, static_cast<uint16_t>(v));
        }

        for (size_t i = 0; i < 16; ++i) {
            write_u16le_at(&plain, 0x088FU + i * 2U,
                           static_cast<uint16_t>(100 + int(i)));
            write_u16le_at(&plain, 0x0891U + i * 2U,
                           static_cast<uint16_t>(140 + int(i)));
        }
        plain[0x08B5] = std::byte { 1 };
        plain[0x08B7] = std::byte { 1 };
        plain[0x08E5] = std::byte { 1 };
        for (size_t i = 0; i < 32; ++i) {
            write_u16le_at(&plain, 0x0708U + i * 2U,
                           static_cast<uint16_t>(340 + int(i)));
            write_u16le_at(&plain, 0x0843U + i * 2U,
                           static_cast<uint16_t>(380 + int(i)));
            write_u16le_at(&plain, 0x089DU + i * 2U,
                           static_cast<uint16_t>(180 + int(i)));
            write_u16le_at(&plain, 0x0914U + i * 2U,
                           static_cast<uint16_t>(220 + int(i)));
            write_u16le_at(&plain, 0x0916U + i * 2U,
                           static_cast<uint16_t>(260 + int(i)));
            write_u16le_at(&plain, 0x0945U + i * 2U,
                           static_cast<uint16_t>(300 + int(i)));
        }
        plain[0x074F] = std::byte { 1 };

        return make_sony_makernote_ciphered_blob(0x9416, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9416_ilce1_ciphered()
    {
        std::vector<std::byte> plain(0x0958, std::byte { 0 });

        plain[0x0000] = std::byte { 0x10 };
        plain[0x0004] = std::byte { 0x39 };
        plain[0x0005] = std::byte { 0x05 };

        plain[0x000C] = std::byte { 0x05 };
        plain[0x000D] = std::byte { 0x00 };
        plain[0x000E] = std::byte { 0x00 };
        plain[0x000F] = std::byte { 0x00 };
        plain[0x0010] = std::byte { 0x08 };
        plain[0x0011] = std::byte { 0x00 };
        plain[0x0012] = std::byte { 0x00 };
        plain[0x0013] = std::byte { 0x00 };

        plain[0x001D] = std::byte { 0xEF };
        plain[0x001E] = std::byte { 0xCD };
        plain[0x001F] = std::byte { 0xAB };
        plain[0x0020] = std::byte { 0x89 };

        plain[0x002B] = std::byte { 7 };
        plain[0x0048] = std::byte { 3 };
        plain[0x004B] = std::byte { 0x80 };
        plain[0x004C] = std::byte { 0x07 };

        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(20 + int(i));
            write_u16le_at(&plain, 0x004FU + i * 2U, static_cast<uint16_t>(v));
        }
        for (size_t i = 0; i < 16; ++i) {
            write_u16le_at(&plain, 0x088FU + i * 2U,
                           static_cast<uint16_t>(100 + int(i)));
        }
        plain[0x08B5] = std::byte { 1 };
        for (size_t i = 0; i < 32; ++i) {
            write_u16le_at(&plain, 0x0914U + i * 2U,
                           static_cast<uint16_t>(220 + int(i)));
        }

        return make_sony_makernote_ciphered_blob(0x9416, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9400a_ciphered()
    {
        std::vector<std::byte> plain(0x0053, std::byte { 0 });

        plain[0x0000] = std::byte { 0x07 };

        plain[0x0008] = std::byte { 0x04 };
        plain[0x0009] = std::byte { 0x03 };
        plain[0x000A] = std::byte { 0x02 };
        plain[0x000B] = std::byte { 0x01 };

        plain[0x000C] = std::byte { 0x08 };
        plain[0x000D] = std::byte { 0x07 };
        plain[0x000E] = std::byte { 0x06 };
        plain[0x000F] = std::byte { 0x05 };

        plain[0x0010] = std::byte { 2 };
        plain[0x0012] = std::byte { 1 };

        plain[0x001A] = std::byte { 0x44 };
        plain[0x001B] = std::byte { 0x33 };
        plain[0x001C] = std::byte { 0x22 };
        plain[0x001D] = std::byte { 0x11 };

        plain[0x0022] = std::byte { 10 };
        plain[0x0028] = std::byte { 3 };
        plain[0x0029] = std::byte { 8 };

        plain[0x0044] = std::byte { 0xB8 };
        plain[0x0045] = std::byte { 0x0B };
        plain[0x0052] = std::byte { 23 };

        return make_sony_makernote_ciphered_blob(0x9400, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag940e_afinfo_ciphered()
    {
        std::vector<std::byte> plain(0x0180, std::byte { 0 });

        plain[0x0002] = std::byte { 2 };
        plain[0x0004] = std::byte { 5 };
        plain[0x0007] = std::byte { 6 };
        plain[0x0008] = std::byte { 7 };
        plain[0x0009] = std::byte { 8 };
        plain[0x000A] = std::byte { 9 };
        plain[0x000B] = std::byte { 10 };

        for (size_t i = 0; i < 30; ++i) {
            const int16_t v = static_cast<int16_t>(100 + int(i));
            write_u16le_at(&plain, 0x0011U + i * 2U, static_cast<uint16_t>(v));
        }

        plain[0x016E] = std::byte { 0x78 };
        plain[0x016F] = std::byte { 0x56 };
        plain[0x0170] = std::byte { 0x34 };
        plain[0x0171] = std::byte { 0x12 };

        plain[0x017D] = std::byte { 0xFE };
        plain[0x017E] = std::byte { 4 };

        return make_sony_makernote_ciphered_blob(0x940E, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag940e_afinfo79_ciphered()
    {
        std::vector<std::byte> plain(0x0140, std::byte { 0 });

        plain[0x0002] = std::byte { 3 };
        plain[0x0005] = std::byte { 4 };
        for (size_t i = 0; i < 10; ++i) {
            plain[0x0010 + i] = std::byte { static_cast<uint8_t>(i + 1U) };
        }
        plain[0x0037] = std::byte { 55 };
        plain[0x0038] = std::byte { 54 };
        plain[0x0039] = std::byte { 53 };
        plain[0x003A] = std::byte { 3 };
        plain[0x003B] = std::byte { 0x21 };
        plain[0x0043] = std::byte { 2 };
        plain[0x0050] = std::byte { 0xFE };

        for (size_t i = 0; i < 95; ++i) {
            const int16_t v = static_cast<int16_t>(100 + static_cast<int>(i));
            write_u16le_at(&plain, 0x007DU + i * 2U, static_cast<uint16_t>(v));
        }

        return make_sony_makernote_ciphered_blob(0x940E, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010i_ciphered()
    {
        // Minimal Sony MakerNote containing Tag2010 (UNDEFINED bytes) for the
        // ciphered Tag2010i subtable.
        //
        // We keep the payload small enough to cover fields asserted in the
        // test; out-of-range fields are skipped by the decoder.
        const size_t payload_size = 0x1800;
        std::vector<std::byte> plain(payload_size, std::byte { 0 });

        // I16 tag 0x0217 = 0x1234.
        plain[0x0217] = std::byte { 0x34 };
        plain[0x0218] = std::byte { 0x12 };

        // WB_RGBLevels u16[3] at 0x0252 = [1, 2, 3].
        plain[0x0252] = std::byte { 0x01 };
        plain[0x0253] = std::byte { 0x00 };
        plain[0x0254] = std::byte { 0x02 };
        plain[0x0255] = std::byte { 0x00 };
        plain[0x0256] = std::byte { 0x03 };
        plain[0x0257] = std::byte { 0x00 };

        // SonyISO u16 at 0x0320 = 100.
        plain[0x0320] = std::byte { 0x64 };
        plain[0x0321] = std::byte { 0x00 };

        // DistortionCorrParams bytes[32] at 0x17D0.
        for (size_t i = 0; i < 32; ++i) {
            plain[0x17D0 + i] = std::byte { static_cast<uint8_t>(i) };
        }

        std::vector<std::byte> cipher(payload_size, std::byte { 0 });
        for (size_t i = 0; i < plain.size(); ++i) {
            const uint8_t p = static_cast<uint8_t>(plain[i]);
            cipher[i]       = std::byte { sony_encipher_byte(p) };
        }

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);  // entry count
        append_u16le(&mn, 0x2010);
        append_u16le(&mn, 7);  // UNDEFINED
        append_u32le(&mn, static_cast<uint32_t>(cipher.size()));
        append_u32le(&mn, 0);  // value offset placeholder (absolute)
        append_u32le(&mn, 0);  // next IFD

        mn.insert(mn.end(), cipher.begin(), cipher.end());
        return mn;
    }

    static std::vector<std::byte> make_sony_makernote_tag202a_ciphered()
    {
        std::vector<std::byte> plain(0x0002, std::byte { 0 });
        plain[0x0001] = std::byte { 7 };
        return make_sony_makernote_ciphered_blob(0x202A, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9402_ciphered()
    {
        std::vector<std::byte> plain(0x002E, std::byte { 0 });
        plain[0x0002] = std::byte { 2 };
        plain[0x0004] = std::byte { 4 };
        plain[0x0016] = std::byte { 0x16 };
        plain[0x0017] = std::byte { 0x17 };
        plain[0x002D] = std::byte { 0x2D };
        return make_sony_makernote_ciphered_blob(0x9402, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9403_ciphered()
    {
        std::vector<std::byte> plain(0x001B, std::byte { 0 });
        plain[0x0004] = std::byte { 4 };
        plain[0x0005] = std::byte { 5 };
        write_u16le_at(&plain, 0x0019, 0x3456);
        return make_sony_makernote_ciphered_blob(0x9403, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9404a_ciphered()
    {
        std::vector<std::byte> plain(0x001B, std::byte { 0 });
        plain[0x0000] = std::byte { 4 };
        plain[0x0003] = std::byte { 1 };
        plain[0x000B] = std::byte { 11 };
        plain[0x000D] = std::byte { 13 };
        write_u16le_at(&plain, 0x0019, 0x2345);
        return make_sony_makernote_ciphered_blob(0x9404, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9404c_ciphered()
    {
        std::vector<std::byte> plain(0x000E, std::byte { 0 });
        plain[0x0000] = std::byte { 17 };
        plain[0x0003] = std::byte { 1 };
        plain[0x000B] = std::byte { 11 };
        plain[0x000D] = std::byte { 13 };
        return make_sony_makernote_ciphered_blob(0x9404, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9404b_ciphered()
    {
        std::vector<std::byte> plain(0x0020, std::byte { 0 });
        plain[0x0000] = std::byte { 15 };
        plain[0x0003] = std::byte { 2 };
        plain[0x000C] = std::byte { 12 };
        plain[0x000E] = std::byte { 14 };
        write_u16le_at(&plain, 0x001E, 0x2345);
        return make_sony_makernote_ciphered_blob(0x9404, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9406_ciphered()
    {
        std::vector<std::byte> plain(0x0009, std::byte { 0 });
        plain[0x0005] = std::byte { 5 };
        plain[0x0006] = std::byte { 6 };
        plain[0x0007] = std::byte { 7 };
        plain[0x0008] = std::byte { 8 };
        return make_sony_makernote_ciphered_blob(0x9406, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag940c_ciphered()
    {
        std::vector<std::byte> plain(0x0016, std::byte { 0 });
        plain[0x0008] = std::byte { 8 };
        write_u16le_at(&plain, 0x0009, 0x0109);
        write_u16le_at(&plain, 0x000B, 0x020B);
        write_u16le_at(&plain, 0x000D, 0x030D);
        write_u16le_at(&plain, 0x0014, 0x0414);
        return make_sony_makernote_ciphered_blob(0x940C, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9050a_ciphered()
    {
        std::vector<std::byte> plain(0x01C1, std::byte { 0 });
        plain[0x0000] = std::byte { 1 };
        plain[0x0001] = std::byte { 2 };
        write_u16le_at(&plain, 0x0020, 10);
        write_u16le_at(&plain, 0x0022, 20);
        write_u16le_at(&plain, 0x0024, 30);
        plain[0x0031] = std::byte { 0x31 };
        write_u32le_at(&plain, 0x0032, 0x44332211U);
        write_u16le_at(&plain, 0x003A, 0x1234);
        write_u16le_at(&plain, 0x003C, 0x5678);
        plain[0x003F] = std::byte { 0x3F };
        write_u32le_at(&plain, 0x004C, 0x00ABCDEFU);
        plain[0x0051] = std::byte { 24 };
        plain[0x0052] = std::byte { 3 };
        plain[0x0053] = std::byte { 21 };
        plain[0x0054] = std::byte { 10 };
        plain[0x0055] = std::byte { 11 };
        plain[0x0056] = std::byte { 12 };
        plain[0x0067] = std::byte { 0x67 };
        plain[0x0105] = std::byte { 0x15 };
        plain[0x0106] = std::byte { 0x16 };
        write_u16le_at(&plain, 0x0107, 0x0107);
        write_u16le_at(&plain, 0x0109, 0x0109);
        plain[0x010B] = std::byte { 0x1B };
        plain[0x0114] = std::byte { 0x24 };
        write_u32le_at(&plain, 0x01A0, 0x00112233U);
        write_u32le_at(&plain, 0x01AA, 0x89ABCDEFU);
        write_u32le_at(&plain, 0x01BD, 0x10203040U);
        return make_sony_makernote_ciphered_blob(0x9050, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9050d_ciphered()
    {
        std::vector<std::byte> plain(0x003EU, std::byte { 0 });
        write_u32le_at(&plain, 0x000A, 0x00ABCDEFU);
        write_u16le_at(&plain, 0x001A, 0x1234U);
        write_u16le_at(&plain, 0x001C, 0x5678U);
        plain[0x001F] = std::byte { 0x1F };
        plain[0x0038] = std::byte { 1 };
        plain[0x0039] = std::byte { 2 };
        plain[0x003A] = std::byte { 3 };
        plain[0x003B] = std::byte { 4 };
        plain[0x003C] = std::byte { 5 };
        plain[0x003D] = std::byte { 6 };
        return make_sony_makernote_ciphered_blob(0x9050, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag9405a_ciphered()
    {
        std::vector<std::byte> plain(0x06EA, std::byte { 0 });
        plain[0x0600] = std::byte { 1 };
        plain[0x0601] = std::byte { 2 };
        plain[0x0603] = std::byte { 3 };
        plain[0x0604] = std::byte { 4 };
        write_u16le_at(&plain, 0x0605, 0x0605);
        write_u16le_at(&plain, 0x0608, 0x0608);
        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(30 + int(i));
            write_u16le_at(&plain, 0x064AU + i * 2U, static_cast<uint16_t>(v));
        }
        for (size_t i = 0; i < 32; ++i) {
            const int16_t v = static_cast<int16_t>(-20 + int(i));
            write_u16le_at(&plain, 0x066AU + i * 2U, static_cast<uint16_t>(v));
        }
        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(100 + int(i));
            write_u16le_at(&plain, 0x06CAU + i * 2U, static_cast<uint16_t>(v));
        }
        return make_sony_makernote_ciphered_blob(0x9405, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag940e_ciphered()
    {
        std::vector<std::byte> plain(0x1A14, std::byte { 0 });
        plain[0x1A06] = std::byte { 2 };
        plain[0x1A07] = std::byte { 3 };
        for (size_t i = 0; i < 12; ++i) {
            plain[0x1A08 + i] = std::byte { static_cast<uint8_t>(0xA0 + i) };
        }
        return make_sony_makernote_ciphered_blob(0x940E, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010b_ciphered()
    {
        std::vector<std::byte> plain(0x1A50, std::byte { 0 });
        write_u32le_at(&plain, 0x0000, 0x11223344U);
        write_u32le_at(&plain, 0x0004, 0x55667788U);
        write_u32le_at(&plain, 0x0008, 0x99AABBCCU);
        plain[0x0324] = std::byte { 0x24 };
        plain[0x1128] = std::byte { 0x28 };
        plain[0x112C] = std::byte { 0x2C };
        write_u16le_at(&plain, 0x113E, 0x113E);
        write_u16le_at(&plain, 0x1140, 0x1140);
        write_u16le_at(&plain, 0x1218, 0x1218);
        write_u16le_at(&plain, 0x114C, static_cast<uint16_t>(-7));
        write_u16le_at(&plain, 0x1180, 1);
        write_u16le_at(&plain, 0x1182, 2);
        write_u16le_at(&plain, 0x1184, 3);
        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(200 + int(i));
            write_u16le_at(&plain, 0x1A23U + i * 2U, static_cast<uint16_t>(v));
        }
        for (size_t i = 0; i < 0x798; ++i) {
            plain[0x04B4 + i] = std::byte { static_cast<uint8_t>(i) };
        }
        return make_sony_makernote_ciphered_blob(0x2010, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010e_ciphered()
    {
        std::vector<std::byte> plain(0x1A90, std::byte { 0 });
        write_u32le_at(&plain, 0x0000, 0xA1B2C3D4U);
        write_u32le_at(&plain, 0x0004, 0x10213243U);
        write_u32le_at(&plain, 0x0008, 0x55667788U);
        plain[0x021C] = std::byte { 0x21 };
        plain[0x0328] = std::byte { 0x32 };
        plain[0x115C] = std::byte { 0x5C };
        plain[0x1160] = std::byte { 0x60 };
        write_u16le_at(&plain, 0x1172, 0x1172);
        write_u16le_at(&plain, 0x1174, 0x1174);
        write_u16le_at(&plain, 0x1254, 0x1254);
        write_u16le_at(&plain, 0x1258, 0x1258);
        write_u16le_at(&plain, 0x1278, 0x1278);
        write_u16le_at(&plain, 0x127A, 0x127A);
        write_u16le_at(&plain, 0x127C, 0x127C);
        write_u16le_at(&plain, 0x1280, 0x1280);
        write_u16le_at(&plain, 0x1180, static_cast<uint16_t>(-9));
        write_u16le_at(&plain, 0x11B4, 4);
        write_u16le_at(&plain, 0x11B6, 5);
        write_u16le_at(&plain, 0x11B8, 6);
        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(300 + int(i));
            write_u16le_at(&plain, 0x1870U + i * 2U, static_cast<uint16_t>(v));
        }
        plain[0x1891] = std::byte { 0x91 };
        plain[0x1892] = std::byte { 0x92 };
        write_u16le_at(&plain, 0x1893, 0x1893);
        write_u16le_at(&plain, 0x1896, 0x1896);
        plain[0x192C] = std::byte { 0x2C };
        plain[0x1A88] = std::byte { 0x88 };
        for (size_t i = 0; i < 0x798; ++i) {
            plain[0x04B8 + i] = std::byte { static_cast<uint8_t>(0x80 + i) };
        }
        return make_sony_makernote_ciphered_blob(0x2010, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010c_ciphered()
    {
        std::vector<std::byte> plain(0x1300, std::byte { 0 });
        write_u32le_at(&plain, 0x0000, 0x01020304U);
        write_u32le_at(&plain, 0x0004, 0x11121314U);
        write_u32le_at(&plain, 0x0008, 0x21222324U);
        write_u16le_at(&plain, 0x0200, 0x0080);
        plain[0x0300] = std::byte { 0x30 };
        plain[0x1104] = std::byte { 0x04 };
        plain[0x1110] = std::byte { 0x10 };
        write_u16le_at(&plain, 0x111A, 0x111A);
        write_u16le_at(&plain, 0x1128, static_cast<uint16_t>(-4));
        write_u16le_at(&plain, 0x115C, 7);
        write_u16le_at(&plain, 0x115E, 8);
        write_u16le_at(&plain, 0x1160, 9);
        write_u16le_at(&plain, 0x11F4, 0x1234);
        for (size_t i = 0; i < 0x798; ++i) {
            plain[0x0490 + i] = std::byte { static_cast<uint8_t>(0x20 + i) };
        }
        return make_sony_makernote_ciphered_blob(0x2010, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010f_ciphered()
    {
        std::vector<std::byte> plain(0x1930, std::byte { 0 });
        write_u32le_at(&plain, 0x0004, 0x55667788U);
        plain[0x0050] = std::byte { 0x50 };
        plain[0x1014] = std::byte { 0x14 };
        plain[0x1018] = std::byte { 0x18 };
        write_u16le_at(&plain, 0x102A, 0x102A);
        write_u16le_at(&plain, 0x1038, static_cast<uint16_t>(-6));
        write_u16le_at(&plain, 0x106C, 11);
        write_u16le_at(&plain, 0x106E, 12);
        write_u16le_at(&plain, 0x1070, 13);
        write_u16le_at(&plain, 0x1134, 350);
        write_u16le_at(&plain, 0x1136, 240);
        write_u16le_at(&plain, 0x1138, 700);
        write_u16le_at(&plain, 0x113C, 0x113C);
        plain[0x192C] = std::byte { 2 };
        for (size_t i = 0; i < 0x798; ++i) {
            plain[0x01E0 + i] = std::byte { static_cast<uint8_t>(0x40 + i) };
        }
        return make_sony_makernote_ciphered_blob(0x2010, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010g_ciphered()
    {
        std::vector<std::byte> plain(0x1960, std::byte { 0 });
        write_u32le_at(&plain, 0x0004, 0x99AABBCCU);
        plain[0x0050] = std::byte { 0x50 };
        plain[0x020C] = std::byte { 0x0C };
        plain[0x0210] = std::byte { 0x10 };
        write_u16le_at(&plain, 0x0222, 0x0222);
        write_u16le_at(&plain, 0x0230, static_cast<uint16_t>(-8));
        write_u16le_at(&plain, 0x0264, 21);
        write_u16le_at(&plain, 0x0266, 22);
        write_u16le_at(&plain, 0x0268, 23);
        write_u16le_at(&plain, 0x032C, 240);
        write_u16le_at(&plain, 0x032E, 180);
        write_u16le_at(&plain, 0x0330, 360);
        write_u16le_at(&plain, 0x0344, 0x0344);
        plain[0x18BD] = std::byte { 1 };
        plain[0x18BE] = std::byte { 2 };
        write_u16le_at(&plain, 0x18BF, 0x18BF);
        write_u16le_at(&plain, 0x18C2, 0x18C2);
        plain[0x1958] = std::byte { 2 };
        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(400 + int(i));
            write_u16le_at(&plain, 0x189CU + i * 2U, static_cast<uint16_t>(v));
        }
        for (size_t i = 0; i < 0x798; ++i) {
            plain[0x0388 + i] = std::byte { static_cast<uint8_t>(0x60 + i) };
        }
        return make_sony_makernote_ciphered_blob(0x2010, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag2010h_ciphered()
    {
        std::vector<std::byte> plain(0x1930, std::byte { 0 });
        write_u32le_at(&plain, 0x0004, 0x01010101U);
        plain[0x0050] = std::byte { 0x50 };
        plain[0x020C] = std::byte { 0x0D };
        plain[0x0210] = std::byte { 0x11 };
        write_u16le_at(&plain, 0x0222, 0x0222);
        write_u16le_at(&plain, 0x0230, static_cast<uint16_t>(-10));
        write_u16le_at(&plain, 0x0264, 31);
        write_u16le_at(&plain, 0x0266, 32);
        write_u16le_at(&plain, 0x0268, 33);
        write_u16le_at(&plain, 0x032C, 500);
        write_u16le_at(&plain, 0x032E, 350);
        write_u16le_at(&plain, 0x0330, 700);
        write_u16le_at(&plain, 0x0346, 0x0346);
        plain[0x18ED] = std::byte { 1 };
        plain[0x18EE] = std::byte { 2 };
        write_u16le_at(&plain, 0x18EF, 0x18EF);
        write_u16le_at(&plain, 0x18F2, 0x18F2);
        plain[0x192C] = std::byte { 3 };
        for (size_t i = 0; i < 16; ++i) {
            const int16_t v = static_cast<int16_t>(500 + int(i));
            write_u16le_at(&plain, 0x18CCU + i * 2U, static_cast<uint16_t>(v));
        }
        for (size_t i = 0; i < 0x798; ++i) {
            plain[0x0398 + i] = std::byte { static_cast<uint8_t>(0x80 + i) };
        }
        return make_sony_makernote_ciphered_blob(0x2010, plain);
    }

    static std::vector<std::byte> make_sony_makernote_tag3000_shotinfo()
    {
        // Minimal Sony MakerNote containing ShotInfo (tag 0x3000). Within the
        // ShotInfo block, values are stored at offsets equal to the tag id.
        std::vector<std::byte> blob(0x44, std::byte { 0 });
        blob[0] = std::byte { 'I' };
        blob[1] = std::byte { 'I' };

        write_u16le_at(&blob, 0x0002, 94);

        const std::string_view dt = "2017:02:08 07:07:08";
        for (size_t i = 0; i < dt.size() && (0x0006 + i) < blob.size(); ++i) {
            blob[0x0006 + i] = std::byte { static_cast<uint8_t>(dt[i]) };
        }

        write_u16le_at(&blob, 0x001A, 5304);
        write_u16le_at(&blob, 0x001C, 7952);
        write_u16le_at(&blob, 0x0030, 2);
        write_u16le_at(&blob, 0x0032, 37);

        const std::string_view ver = "DC7303320222000";
        for (size_t i = 0; i < ver.size() && (0x0034 + i) < blob.size(); ++i) {
            blob[0x0034 + i] = std::byte { static_cast<uint8_t>(ver[i]) };
        }

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);  // entry count
        append_u16le(&mn, 0x3000);
        append_u16le(&mn, 7);  // UNDEFINED
        append_u32le(&mn, static_cast<uint32_t>(blob.size()));
        append_u32le(&mn, 0);  // value offset placeholder (patched by caller)
        append_u32le(&mn, 0);  // next IFD

        mn.insert(mn.end(), blob.begin(), blob.end());
        return mn;
    }

    static std::vector<std::byte>
    make_sony_makernote_tag3000_shotinfo_faceinfo2()
    {
        std::vector<std::byte> blob(0x0120, std::byte { 0 });
        blob[0] = std::byte { 'I' };
        blob[1] = std::byte { 'I' };

        write_u16le_at(&blob, 0x0002, 0x005E);

        const std::string_view dt = "2018:03:04 05:06:07";
        for (size_t i = 0; i < dt.size() && (0x0006 + i) < blob.size(); ++i) {
            blob[0x0006 + i] = std::byte { static_cast<uint8_t>(dt[i]) };
        }

        write_u16le_at(&blob, 0x001A, 4000);
        write_u16le_at(&blob, 0x001C, 6000);
        write_u16le_at(&blob, 0x0030, 5);
        write_u16le_at(&blob, 0x0032, 0x0025);

        const std::string_view ver = "DC7303320222000";
        for (size_t i = 0; i < ver.size() && (0x0034 + i) < blob.size(); ++i) {
            blob[0x0034 + i] = std::byte { static_cast<uint8_t>(ver[i]) };
        }

        for (size_t face = 0; face < 5; ++face) {
            const uint32_t base = 0x005EU + static_cast<uint32_t>(face) * 0x25U;
            write_u16le_at(&blob, base + 0, static_cast<uint16_t>(10 + face));
            write_u16le_at(&blob, base + 2, static_cast<uint16_t>(20 + face));
            write_u16le_at(&blob, base + 4, static_cast<uint16_t>(30 + face));
            write_u16le_at(&blob, base + 6, static_cast<uint16_t>(40 + face));
        }

        std::vector<std::byte> mn;
        append_u16le(&mn, 1);
        append_u16le(&mn, 0x3000);
        append_u16le(&mn, 7);
        append_u32le(&mn, static_cast<uint32_t>(blob.size()));
        append_u32le(&mn, 0);
        append_u32le(&mn, 0);

        mn.insert(mn.end(), blob.begin(), blob.end());
        return mn;
    }

}  // namespace

TEST(MakerNoteDecode, KeepsBothEntriesAndExpandsOneNotePerExifDirectory)
{
    const auto mn   = make_canon_makernote();
    const auto tiff = make_test_tiff_with_makernote("Canon", mn, true);
    MetaStore memory;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const auto decoded       = decode_exif_tiff(tiff, memory, {}, options);
    ASSERT_EQ(decoded.status, ExifDecodeStatus::Ok);
    MetaStore positional;
    const auto streamed = decode_makernote_callback(tiff, positional);
    ASSERT_TRUE(streamed.complete());
    ASSERT_EQ(streamed.decode.status, ExifDecodeStatus::Ok);
    for (MetaStore* store : { &memory, &positional }) {
        store->finalize();
        EXPECT_EQ(store->find_all(exif_key("exififd", 0x927CU)).size(), 2U);
        EXPECT_EQ(store->find_all(exif_key("mk_canon0", 0x0001U)).size(), 1U);
    }
}


TEST(MakerNoteDecode, DecodesCanonStyleMakerNoteIfdAtOffset0)
{
    const std::vector<std::byte> mn   = make_canon_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0x12345678U);
}


TEST(MakerNoteDecode, PreservesLittleEndianCanonDirectoryWithBigEndianExif)
{
    constexpr std::array<uint16_t, 3> tags { 0x7FFEU, 0x7FFFU, 0x7FFDU };
    std::vector<std::byte> maker_note;
    append_u16le(&maker_note, 3U);
    append_classic_ifd_entry_le(&maker_note, tags[0], 7U, 1U, 0x11U);
    append_classic_ifd_entry_le(&maker_note, tags[1], 7U, 1U, 0x22U);
    append_classic_ifd_entry_le(&maker_note, tags[2], 7U, 1U, 0x33U);
    append_u32le(&maker_note, 0U);
    const std::vector<std::byte> tiff
        = make_big_endian_tiff_with_little_endian_canon_makernote(maker_note);

    ExifDecodeOptions normal_options;
    normal_options.decode_makernote           = true;
    normal_options.limits.max_entries_per_ifd = 3U;

    MetaStore memory_store;
    std::array<ExifIfdRef, 8> memory_ifds {};
    const ExifDecodeResult memory_result
        = decode_exif_tiff(tiff, memory_store, memory_ifds, normal_options);
    ASSERT_EQ(memory_result.status, ExifDecodeStatus::Ok);
    memory_store.finalize();
    for (const uint16_t tag : tags) {
        EXPECT_EQ(memory_store.find_all(exif_key("mk_canon0", tag)).size(), 1U);
    }

    MetaStore positional_store;
    const ExifRandomAccessDecodeResult positional_result
        = decode_makernote_callback(tiff, positional_store,
                                    RandomAccessReadLimits {}, 4096U, 64U, 64U,
                                    UINT64_MAX, nullptr, std::byte { 0 },
                                    &normal_options);
    ASSERT_TRUE(positional_result.complete());
    ASSERT_EQ(positional_result.decode.status, ExifDecodeStatus::Ok);
    positional_store.finalize();
    for (const uint16_t tag : tags) {
        EXPECT_EQ(positional_store.find_all(exif_key("mk_canon0", tag)).size(),
                  1U);
    }

    ExifDecodeOptions limited_options          = normal_options;
    limited_options.limits.max_entries_per_ifd = 2U;
    MetaStore memory_limited_store;
    std::array<ExifIfdRef, 8> memory_limited_ifds {};
    const ExifDecodeResult memory_limited
        = decode_exif_tiff(tiff, memory_limited_store, memory_limited_ifds,
                           limited_options);
    EXPECT_EQ(memory_limited.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(memory_limited.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
    EXPECT_EQ(memory_limited.limit_ifd_offset, 62U);
    EXPECT_EQ(memory_limited.limit_tag, 0x927CU);
    memory_limited_store.finalize();
    EXPECT_TRUE(
        memory_limited_store.find_all(exif_key("mk_canon0", 0x7FFEU)).empty());

    MetaStore positional_limited_store;
    const ExifRandomAccessDecodeResult positional_limited
        = decode_makernote_callback(tiff, positional_limited_store,
                                    RandomAccessReadLimits {}, 4096U, 64U, 64U,
                                    UINT64_MAX, nullptr, std::byte { 0 },
                                    &limited_options);
    EXPECT_EQ(positional_limited.decode.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(positional_limited.decode.limit_reason,
              ExifLimitReason::MaxEntriesPerIfd);
    EXPECT_EQ(positional_limited.decode.limit_ifd_offset, 62U);
    EXPECT_EQ(positional_limited.decode.limit_tag, 0x927CU);
    positional_limited_store.finalize();
    EXPECT_TRUE(
        positional_limited_store.find_all(exif_key("mk_canon0", 0x7FFEU))
            .empty());
}

TEST(MakerNoteDecode, KeepsEntriesAfterAnOversizedCanonTable)
{
    // Newer Canon models store more vignetting words than a table may have
    // entries. The directory and the entries after it stay within the limit.
    constexpr uint32_t kWords = 9U;
    std::vector<std::byte> mn;
    append_u16le(&mn, 2U);
    append_classic_ifd_entry_le(&mn, 0x4011U, 7U, kWords * 2U, 30U);
    append_classic_ifd_entry_le(&mn, 0x4010U, 4U, 1U, 7U);
    append_u32le(&mn, 0U);
    ASSERT_EQ(mn.size(), 30U);
    for (uint32_t i = 0U; i < kWords; ++i) {
        append_u16le(&mn, static_cast<uint16_t>(i));
    }
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    for (const bool callback : { false, true }) {
        for (const uint32_t limit : { kWords, kWords - 1U }) {
            SCOPED_TRACE(testing::Message() << callback << limit);
            ExifDecodeOptions options;
            options.decode_makernote           = true;
            options.limits.max_entries_per_ifd = limit;
            MetaStore store;
            const ExifDecodeResult result
                = callback
                      ? decode_makernote_callback(tiff, store,
                                                  RandomAccessReadLimits {},
                                                  4096U, 64U, 64U, UINT64_MAX,
                                                  nullptr, std::byte { 0 },
                                                  &options)
                            .decode
                      : decode_exif_tiff(tiff, store, {}, options);
            EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
            EXPECT_EQ(result.limit_reason,
                      limit < kWords ? ExifLimitReason::MaxEntriesPerIfd
                                     : ExifLimitReason::None);
            store.finalize();
            EXPECT_NE(find_entry(store, "mk_canon0", 0x4011U), nullptr);
            EXPECT_NE(find_entry(store, "mk_canon0", 0x4010U), nullptr);
            uint32_t words = 0U;
            for (uint32_t tag = 0U; tag < kWords; ++tag) {
                words += find_entry(store, "mk_canon_vignettingcorr_0",
                                    static_cast<uint16_t>(tag))
                         != nullptr;
            }
            EXPECT_EQ(words != 0U, limit == kWords);
        }
    }
}

TEST(MakerNoteDecode, NamesUnknownCanonMainTagWithStablePlaceholder)
{
    const std::vector<std::byte> mn   = make_canon_makernote_unknown_main_tag();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x001F));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("Canon_0x001f"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Canon_0x001f"));
}

TEST(MakerNoteDecode, DecodesSonyMakerNoteByMakeString)
{
    std::vector<std::byte> mn   = make_sony_makernote();
    const std::string_view make = "Sony";
    const uint32_t maker_note_off
        = 57U + static_cast<uint32_t>(make.size());  // see builder layout
    const uint32_t value_off_abs = maker_note_off + 34U;
    write_u32le_at(&mn, 26U, value_off_abs);

    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x0102));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 7U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0xB020));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "Standard");
    }
}

TEST(MakerNoteDecode, RandomAccessDecodesSonyOuterTiffRelativeValues)
{
    std::vector<std::byte> mn     = make_sony_makernote();
    const std::string_view make   = "Sony";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    write_u32le_at(&mn, 26U, maker_note_off + 34U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony0", 0xB020));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
              "Standard");
}

TEST(MakerNoteDecode, MarksSonyMainCompatNamesForLegacyRxModel)
{
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    const std::vector<std::byte> mn = make_sony_makernote_main_compat_tags();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Sony", "DSC-RX10", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const struct {
        uint16_t tag;
        std::string_view compat;
    } kCases[] = {
        { 0x201BU, "Sony_0x201b" }, { 0x201CU, "Sony_0x201c" },
        { 0x201DU, "Sony_0x201d" }, { 0x2021U, "Sony_0x2021" },
        { 0xB042U, "Sony_0xb042" }, { 0xB043U, "Sony_0xb043" },
    };

    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", kCases[i].tag));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  kCases[i].compat);
    }
}

TEST(MakerNoteDecode, KeepsSonyMain201bAnd2021SemanticForModelNamePlaceholder)
{
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    const std::vector<std::byte> mn = make_sony_makernote_main_compat_tags();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Sony", "MODEL-NAME", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201BU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FocusMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201CU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Sony_0x201c"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201DU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Sony_0x201d"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201EU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Sony_0x201e"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x2021U));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("AFTracking"));
    }
}

TEST(MakerNoteDecode,
     KeepsSonyMainFocusAreaSemanticForSltModelBut201dPlaceholder)
{
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    const std::vector<std::byte> mn = make_sony_makernote_main_compat_tags();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Sony", "SLT-A58", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201BU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FocusMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201CU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("AFAreaModeSetting"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201DU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Sony_0x201d"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x2021U));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("AFTracking"));
    }
}

TEST(MakerNoteDecode, MarksSonyMain205cCompatPlaceholderForIlce7m5Model)
{
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    const std::vector<std::byte> mn = make_sony_makernote_main_compat_tags();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Sony", "ILCE-7M5", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x201CU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("AFAreaModeSetting"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony0", 0x205CU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Sony_0x205c"));
    }
}

TEST(MakerNoteDecode, DecodesSonyCipheredTag9050IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9050b_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050b_0", 0x0026));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Array);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U16);
        ASSERT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050b_0", 0x003A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x44332211U);
    }
}

TEST(MakerNoteDecode, DecodesSonyCipheredTag2010IntoDerivedIfd)
{
    const std::string_view make = "Sony";
    std::vector<std::byte> mn   = make_sony_makernote_tag2010i_ciphered();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010i_0", 0x0217));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.data.u64, 0x1234U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010i_0", 0x0252));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010i_0", 0x17D0));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 32U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9050cWhenModelMatchesNewerBodies)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7M4";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050c_0", 0x0026));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050c_0", 0x003A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x44332211U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9050cInternalSerialAt008aForIlce1Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-1";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9050c_0", 0x008A));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.count, 6U);
}

TEST(MakerNoteDecode, DecodesSonyTag9050bForIlce6500Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-6500";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050b_0", 0x0026));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050b_0", 0x0088));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 6U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9050dForIlce6700Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050d_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-6700";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050d_0", 0x001C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x5678U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050d_0", 0x0038));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 6U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag3000ShotInfoIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag3000_shotinfo();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 94U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x0006));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "2017:02:08 07:07:08");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x001A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 5304U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x001C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 7952U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x0030));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x0032));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 37U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_shotinfo_0", 0x0034));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "DC7303320222000");
    }
}

TEST(MakerNoteDecode, DecodesSonyTag3000FaceInfo2IntoDerivedIfd)
{
    std::vector<std::byte> mn = make_sony_makernote_tag3000_shotinfo_faceinfo2();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_faceinfo2_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_faceinfo2_0", 0x0025));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_faceinfo2_0", 0x006F));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_faceinfo2_0", 0x0094));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9400IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9400_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400c_0", 0x0012));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x11223344U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400c_0", 0x0053));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 231U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400c_0", 0x0029));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 5U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9400cReleaseYearAsU8)
{
    std::vector<std::byte> mn
        = make_sony_makernote_tag9400c_release_year_width_ciphered();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote_and_model(
        "Sony", "ILCE-6000", mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids
        = store.find_all(exif_key("mk_sony_tag9400c_0", 0x0053U));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 14U);
}

TEST(MakerNoteDecode, DecodesSonyTag9400bForNex3nModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9400b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "NEX-3N";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400b_0", 0x003F));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0123U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400b_0", 0x0024));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 3U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9400cShutterTypeForRx100m7Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9400_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "DSC-RX100M7";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9400c_0", 0x013F));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 7U);
}

TEST(MakerNoteDecode, DecodesSonyTag9400cForIlce7rm6Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9400_ciphered_with_v0(
        0x43);

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7RM6";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9400c_0", 0x0012));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0x11223344U);
}

TEST(MakerNoteDecode, DecodesSonyTag9401IsoInfoIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9401_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_isoinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_isoinfo_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 16U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_isoinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 32U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9405bIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9405b_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405b_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::URational);
        EXPECT_EQ(e.value.data.ur.numer, 1U);
        EXPECT_EQ(e.value.data.ur.denom, 250U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405b_0", 0x0024));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x12345678U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405b_0", 0x0064));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 16U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9405bLensZoomAndCorrectionsForRx100ivModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9405b_rx100m4_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "DSC-RX100M4";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_sony_tag9405b_0", 0x0342)).empty());
    EXPECT_TRUE(store.find_all(exif_key("mk_sony_tag9405b_0", 0x034E)).empty());
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9405b_0", 0x035A));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
}

TEST(MakerNoteDecode, DecodesSonyTag9416IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9416_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0x10U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x000C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::URational);
        EXPECT_EQ(e.value.data.ur.numer, 5U);
        EXPECT_EQ(e.value.data.ur.denom, 8U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x001D));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x89ABCDEFU);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x004F));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 16U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9416LegacyCorrectionOffsetsForIlce1Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9416_ilce1_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-1";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_sony_tag9416_0", 0x089D)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x088F));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 16U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x08B5));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x0914));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 32U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9416CorrectionOffsetsForIlce7rm6Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9416_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7RM6";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_sony_tag9416_0", 0x089D)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x0708));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 32U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x074F));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9416_0", 0x0843));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 32U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag202aIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag202a_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag202a_0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
}

TEST(MakerNoteDecode, DecodesSonyTag9402IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9402_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9402_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9402_0", 0x002D));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0x2DU);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9403IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9403_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9403_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9403_0", 0x0019));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x3456U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9404aIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9404a_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9404a_0", 0x000B));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 11U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9404a_0", 0x0019));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x2345U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9404cIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9404c_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9404c_0", 0x000D));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 13U);
}

TEST(MakerNoteDecode, DecodesSonyTag9404bForLunarModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9404b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "Lunar";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9404b_0", 0x000C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 12U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9404b_0", 0x001E));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x2345U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9404bForIlce7Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9404b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9404b_0", 0x000C));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 12U);
}

TEST(MakerNoteDecode, DecodesSonyTag9406IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag9406_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9406_0", 0x0008));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 8U);
}

TEST(MakerNoteDecode, MapsSonyTag94060005ToBatteryLevelForNewerModels)
{
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    std::vector<std::byte> mn = make_sony_makernote_tag9406_ciphered();
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Sony", "ILCE-7M5", mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9406_0", 0x0005));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("BatteryTemperature"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("BatteryLevel"));
}

TEST(MakerNoteDecode, KeepsSonyTag94060005AsBatteryTemperatureForOlderModels)
{
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    std::vector<std::byte> mn = make_sony_makernote_tag9406_ciphered();
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Sony", "ILCE-1", mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9406_0", 0x0005));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("BatteryTemperature"));
}

TEST(MakerNoteDecode, DecodesSonyTag940cIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_sony_makernote_tag940c_ciphered();
    const std::string_view make = "Sony";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag940c_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 8U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag940c_0", 0x0014));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0414U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9050aForLunarModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050a_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "Lunar";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050a_0", 0x0020));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050a_0", 0x0032));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x44332211U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9050a_0", 0x01AA));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x89ABCDEFU);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9050aForIlce7Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050a_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9050a_0", 0x0020));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Array);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.count, 3U);
    {
        const std::span<const EntryId> shutter_ids = store.find_all(
            exif_key("mk_sony_tag9050a_0", 0x004C));
        ASSERT_EQ(shutter_ids.size(), 1U);
        const Entry& shutter = store.entry(shutter_ids[0]);
        EXPECT_EQ(shutter.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(shutter.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(shutter.value.data.u64, 0x00ABCDEFU);
    }
    {
        const std::span<const EntryId> dt_ids = store.find_all(
            exif_key("mk_sony_tag9050a_0", 0x0051));
        ASSERT_EQ(dt_ids.size(), 1U);
        const Entry& dt = store.entry(dt_ids[0]);
        EXPECT_EQ(dt.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(dt.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(dt.value.count, 6U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9050aShutterCount3At01a0ForIlce5100Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9050a_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-5100";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9050a_0", 0x01A0));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0x00112233U);
}

TEST(MakerNoteDecode, DecodesSonyTag9405aForSltFamilyModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9405a_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "SLT-A99";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405a_0", 0x0605));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0605U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405a_0", 0x064A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 16U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405a_0", 0x066A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 32U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9405aForNex5tModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9405a_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "NEX-5T";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag9405a_0", 0x0601));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 2U);
}

TEST(MakerNoteDecode, SonyCameraSettingsUseExactLayoutsAndNativeTypes)
{
    const std::array<size_t, 7> sizes = { 280U,  364U,  332U, 1536U,
                                          2048U, 1536U, 333U };
    const std::array<std::string_view, 7> models
        = { "DSLR-A200", "DSLR-A900", "DSLR-A330", "SLT-A55V",
            "DSLR-A550", "NEX-3",     "DSLR-A330" };
    for (size_t i = 0U; i < sizes.size(); ++i) {
        std::vector<std::byte> raw(sizes[i], std::byte { 0 });
        if (i < 3U) {
            write_u16be_at(&raw, 0U, 0x1234U);
            write_u16be_at(&raw, (i < 2U ? 4U : 0x7eU) * 2U, 0xffabU);
            if (i == 2U) {
                write_u16be_at(&raw, 8U * 2U, 0x0102U);
                write_u16be_at(&raw, 8U * 2U + 2U, 0x0304U);
                write_u16be_at(&raw, 8U * 2U + 4U, 0x0506U);
            }
        } else if (i < 6U) {
            raw[0x10U] = std::byte { 0xffU };
            raw[0x32U] = std::byte { 7U };
            raw[0x99U] = std::byte { 1U };
            write_u16be_at(&raw, 0x19U, 0x0102U);
            write_u16be_at(&raw, 0x1bU, 0x0304U);
            write_u16be_at(&raw, 0x1dU, 0x0506U);
            write_u32le_at(&raw, 0x114U, 0x04000000U | (123U << 14U) | 456U);
            write_u16le_at(&raw, 0x314U, 0xc456U);
        }
        std::vector<std::byte> mn;
        append_u16le(&mn, 1U);
        append_u16le(&mn, 0x0114U);
        append_u16le(&mn, 7U);
        append_u32le(&mn, static_cast<uint32_t>(raw.size()));
        append_u32le(&mn, 0U);
        append_u32le(&mn, 0U);
        mn.insert(mn.end(), raw.begin(), raw.end());
        std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("SONY", models[i], mn);
        const size_t maker_offset = tiff.size() - mn.size();
        write_u32le_at(&tiff, maker_offset + 10U,
                       static_cast<uint32_t>(maker_offset + 18U));
        MetaStore span_store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote           = true;
        const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store,
                                                              ifds, options);
        ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);
        MetaStore callback_store;
        const ExifRandomAccessDecodeResult callback_result
            = decode_makernote_callback(
                tiff, callback_store, RandomAccessReadLimits {},
                mn.size() + raw.size());
        EXPECT_TRUE(callback_result.complete());
        EXPECT_EQ(callback_result.decode.status, span_result.status);
        EXPECT_EQ(callback_result.decode.entries_decoded,
                  span_result.entries_decoded);
        const std::string_view token     = i < 2U ? "mk_sony_camerasettings_0"
                                           : i == 2U ? "mk_sony_camerasettings2_0"
                                                     : "mk_sony_camerasettings3_0";
        std::array<MetaStore*, 2> stores = { &span_store, &callback_store };
        for (MetaStore* store : stores) {
            store->finalize();
            const std::span<const EntryId> ids = store->find_all(
                exif_key(token, 0U));
            if (i == 6U) {
                EXPECT_TRUE(ids.empty());
                continue;
            }
            ASSERT_EQ(ids.size(), 1U);
            if (i < 3U) {
                EXPECT_EQ(store->entry(ids[0]).value.elem_type,
                          MetaElementType::U16);
                EXPECT_EQ(store->entry(ids[0]).value.data.u64, 0x1234U);
                const std::span<const EntryId> drive = store->find_all(
                    exif_key(token, i < 2U ? 4U : 0x7eU));
                ASSERT_EQ(drive.size(), 1U);
                EXPECT_EQ(store->entry(drive[0]).value.data.u64, 0xabU);
            } else {
                const std::span<const EntryId> contrast = store->find_all(
                    exif_key(token, 0x10U));
                ASSERT_EQ(contrast.size(), 1U);
                EXPECT_EQ(store->entry(contrast[0]).value.elem_type,
                          MetaElementType::I8);
                EXPECT_EQ(store->entry(contrast[0]).value.data.i64, -1);
                EXPECT_EQ(store->find_all(exif_key(token, 0x32U)).empty(),
                          i == 4U);
                EXPECT_EQ(store->find_all(exif_key(token, 0x36U)).empty(),
                          i == 4U || i == 5U);
                if (i != 4U) {
                    const std::span<const EntryId> folder = store->find_all(
                        exif_key(token, 0x114U));
                    ASSERT_EQ(folder.size(), 1U);
                    EXPECT_EQ(store->entry(folder[0]).value.elem_type,
                              MetaElementType::U32);
                    EXPECT_EQ(store->entry(folder[0]).value.data.u64, 123U);
                }
            }
            if (i >= 2U) {
                const std::span<const EntryId> wb = store->find_all(
                    exif_key(token, i == 2U ? 8U : 0x19U));
                ASSERT_EQ(wb.size(), 1U);
                const Entry& entry = store->entry(wb[0]);
                ASSERT_EQ(entry.value.elem_type, MetaElementType::U16);
                ASSERT_EQ(entry.value.count, 3U);
                std::array<uint16_t, 3> words {};
                const std::span<const std::byte> bytes = store->arena().span(
                    entry.value.data.span);
                ASSERT_EQ(bytes.size(), sizeof(words));
                std::memcpy(words.data(), bytes.data(), bytes.size());
                EXPECT_EQ(words, (std::array<uint16_t, 3> { 0x0102U, 0x0304U,
                                                            0x0506U }));
            }
        }
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9405bForIlcaFamilyModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9405b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCA-77M2";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_sony_tag9405a_0", 0x0605)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405b_0", 0x005E));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 9U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9405b_0", 0x0060));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0ABCU);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag940eMeteringImageForNonSltModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag940e_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7M3";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag940e_0", 0x1A06));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag940e_0", 0x1A08));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 12U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag2010bForLunarModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010b_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "Lunar";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010b_0", 0x114C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), -7);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010b_0", 0x1180));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_meterinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 0x006CU);
    }
    EXPECT_TRUE(
        store.find_all(exif_key("mk_sony_meterinfo9_0", 0x0000)).empty());
}

TEST(MakerNoteDecode, DecodesSonyTag2010eForStellarModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010e_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "Stellar";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010e_0", 0x1180));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), -9);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010e_0", 0x11B4));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010e_0", 0x1870));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 16U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_meterinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 0x006CU);
    }
    EXPECT_TRUE(
        store.find_all(exif_key("mk_sony_meterinfo9_0", 0x0000)).empty());
}

TEST(MakerNoteDecode, DecodesSonyTag2010eSonyIsoForRx1rModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010e_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "DSC-RX1R";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sony_tag2010e_0", 0x1258));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 0x1258U);
}

TEST(MakerNoteDecode, DecodesSonyTag2010eFocalFieldsForNex3nModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010e_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "NEX-3N";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010e_0", 0x1278));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x1278U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010e_0", 0x1280));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x1280U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag2010cForSltA57Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010c_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "SLT-A57";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010c_0", 0x0200));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0080U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_meterinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 0x006CU);
    }
    EXPECT_TRUE(
        store.find_all(exif_key("mk_sony_meterinfo9_0", 0x0000)).empty());
}

TEST(MakerNoteDecode, DecodesSonyTag2010fForRx100M2Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010f_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "DSC-RX100M2";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010f_0", 0x1014));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0x14U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_meterinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 0x006CU);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag2010gForIlce7Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010g_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-7";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010g_0", 0x020C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0x0CU);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_meterinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 0x006CU);
    }
    EXPECT_TRUE(
        store.find_all(exif_key("mk_sony_meterinfo9_0", 0x0000)).empty());
}

TEST(MakerNoteDecode, DecodesSonyTag2010hForIlce6500Model)
{
    std::vector<std::byte> mn = make_sony_makernote_tag2010h_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCE-6500";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag2010h_0", 0x0346));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0346U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_meterinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 0x006CU);
    }
    EXPECT_TRUE(
        store.find_all(exif_key("mk_sony_meterinfo9_0", 0x0000)).empty());
}

TEST(MakerNoteDecode, DecodesSonyTag9400aForSltFamilyModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9400a_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "SLT-A99";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400a_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x01020304U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400a_0", 0x001A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x11223344U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400a_0", 0x0044));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 3000U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400a_0", 0x0052));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 23U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag9400cForIlcaFamilyModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag9400_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCA-99M2";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_sony_tag9400a_0", 0x0008)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400c_0", 0x0012));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x11223344U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_tag9400c_0", 0x0053));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 231U);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag940eAfInfoForSltFamilyModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag940e_afinfo_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "SLT-A99";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afinfo_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afinfo_0", 0x016E));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x12345678U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afstatus19_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), 100);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afstatus19_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), 102);
    }
}

TEST(MakerNoteDecode, DecodesSonyTag940eAfInfo79ForIlcaModel)
{
    std::vector<std::byte> mn = make_sony_makernote_tag940e_afinfo79_ciphered();

    const std::string_view make  = "Sony";
    const std::string_view model = "ILCA-77M2";
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, model, mn);
    ASSERT_TRUE(patch_sony_makernote_value_offset_in_tiff(&tiff));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afinfo_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 10U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afinfo_0", 0x0037));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 55U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afinfo_0", 0x0050));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I8);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), -2);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afstatus79_0", 0x000E));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), 107);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_sony_afstatus79_0", 0x00BC));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), 194);
    }
}

TEST(MakerNoteDecode, DecodesKonicaMinoltaMakerNoteByMakeString)
{
    const std::vector<std::byte> mn = make_minolta_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("KONICA MINOLTA", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_minolta0", 0x0100));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 13U);
}

TEST(MakerNoteDecode, RandomAccessMatchesMinoltaBinarySubdirectories)
{
    for (uint32_t representation = 0U; representation < 2U; ++representation) {
        const std::vector<std::byte> tiff
            = make_minolta_tiff_with_binary_subdirs(representation != 0U);

        MetaStore span_store;
        ExifDecodeOptions options;
        options.decode_makernote           = true;
        const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store,
                                                              {}, options);
        EXPECT_EQ(span_result.status, ExifDecodeStatus::Ok);

        MetaStore callback_store;
        const ExifRandomAccessDecodeResult callback_result
            = decode_makernote_callback(tiff, callback_store);
        EXPECT_TRUE(callback_result.complete());
        EXPECT_EQ(callback_result.decode.status, span_result.status);
        EXPECT_EQ(callback_result.decode.entries_decoded,
                  span_result.entries_decoded);

        span_store.finalize();
        callback_store.finalize();
        const std::span<const EntryId> ids = callback_store.find_all(
            exif_key("mk_minolta_camerasettings_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(callback_store.entry(ids[0]).value.data.u64, 0x12345678U);
        const std::span<const EntryId> span_5d = span_store.find_all(
            exif_key("mk_minolta_camerasettings5d_0", 0x0001));
        const std::span<const EntryId> callback_5d = callback_store.find_all(
            exif_key("mk_minolta_camerasettings5d_0", 0x0001));
        ASSERT_EQ(span_5d.size(), 1U);
        ASSERT_EQ(callback_5d.size(), 1U);
        EXPECT_EQ(span_store.entry(span_5d[0]).value.data.u64, 0x0304U);
        EXPECT_EQ(callback_store.entry(callback_5d[0]).value.data.u64, 0x0304U);
    }
}

TEST(MakerNoteDecode,
     MarksMinoltaImageSizeAsCompatPlaceholderForDiMAGEA200Model)
{
    using openmeta::EntryNameContextKind;
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    const std::vector<std::byte> mn = make_minolta_makernote_image_size();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("KONICA MINOLTA",
                                                  "DiMAGE A200", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_minolta0", 0x0103));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::MinoltaMainCompat);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("MinoltaImageSize"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Minolta_0x0103"));
}

TEST(MakerNoteDecode, MarksMinolta0103AsQualityForDiMAGE7HiModel)
{
    using openmeta::EntryNameContextKind;
    using openmeta::exif_entry_name;
    using openmeta::ExifTagNamePolicy;

    const std::vector<std::byte> mn = make_minolta_makernote_image_size();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Minolta Co., Ltd.",
                                                  "DiMAGE 7Hi", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_minolta0", 0x0103));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::MinoltaMainCompat);
    EXPECT_EQ(e.origin.name_context_variant, 2U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("MinoltaImageSize"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("MinoltaQuality"));
}

TEST(MakerNoteDecode,
     DecodesKonicaMinoltaMakerNoteBinarySubdirectoriesByMakeString)
{
    const std::vector<std::byte> tiff
        = make_minolta_tiff_with_binary_subdirs();

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_minolta_camerasettings_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x12345678U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_minolta_camerasettings7d_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x4444U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_minolta_camerasettings5d_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x0304U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}


TEST(MakerNoteDecode, DecodesCanonBinaryDataCameraSettingsIntoDerivedIfd)
{
    std::vector<std::byte> mn         = make_canon_camera_settings_makernote();
    const std::string_view make       = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerasettings_0", 0x0002));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 22U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, DecodesCanonBinaryDataCameraSettingsWithAdjustedBase)
{
    std::vector<std::byte> mn
        = make_canon_camera_settings_makernote_adjusted_base();
    const std::string_view make       = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerasettings_0", 0x0002));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 22U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, RandomAccessDecodesCanonAdjustedBaseAndDerivedTable)
{
    const std::vector<std::byte> mn
        = make_canon_camera_settings_makernote_adjusted_base();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerasettings_0", 0x0002));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 22U);
    EXPECT_TRUE(any(store.entry(ids[0]).flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, RandomAccessDecodesCanonExternalDerivedTable)
{
    const std::vector<std::byte> mn = make_canon_camera_settings_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
    const size_t maker_note_offset = tiff.size() - mn.size();
    uint16_t prefix_decoy = 0U;
    uint16_t relative_value = 0U;
    ASSERT_TRUE(read_u16le_at(tiff, 18U, &prefix_decoy));
    ASSERT_TRUE(read_u16le_at(tiff, maker_note_offset + 18U,
                               &relative_value));
    EXPECT_NE(prefix_decoy, relative_value);

    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore span_store;
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, {}, options);
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(result.input.ok());
    EXPECT_EQ(result.nested_payloads_skipped, 0U);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, span_result.status);
    EXPECT_EQ(result.decode.entries_decoded, span_result.entries_decoded);
    span_store.finalize();
    callback_store.finalize();
    const std::span<const EntryId> main_ids = callback_store.find_all(
        exif_key("mk_canon0", 0x0001));
    ASSERT_EQ(main_ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(main_ids[0]).value.count, 3U);
    const std::span<const EntryId> derived_ids = callback_store.find_all(
        exif_key("mk_canon_camerasettings_0", 0x0002));
    ASSERT_EQ(derived_ids.size(), 1U);
    const Entry& derived = callback_store.entry(derived_ids[0]);
    EXPECT_EQ(derived.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(derived.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(derived.value.data.u64, 22U);
    EXPECT_TRUE(any(derived.flags, EntryFlags::Derived));
    const std::span<const EntryId> span_derived_ids = span_store.find_all(
        exif_key("mk_canon_camerasettings_0", 0x0002));
    ASSERT_EQ(span_derived_ids.size(), 1U);
    EXPECT_EQ(span_store.entry(span_derived_ids[0]).value.data.u64,
              derived.value.data.u64);
}

TEST(MakerNoteDecode, RandomAccessDecodesCanonExternalColorDataTables)
{
    const std::vector<std::byte> mn = make_canon_colordata8_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));

    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore span_store;
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, {}, options);
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.input.ok());
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    span_store.finalize();
    callback_store.finalize();
    const Entry* callback_color_calib
        = find_entry(callback_store, "mk_canon_colorcalib_0", 0x0000U);
    const Entry* span_color_calib
        = find_entry(span_store, "mk_canon_colorcalib_0", 0x0000U);
    ASSERT_NE(callback_color_calib, nullptr);
    ASSERT_NE(span_color_calib, nullptr);
    EXPECT_EQ(callback_color_calib->value.data.u64, 100U);
    EXPECT_EQ(callback_color_calib->value.data.u64,
              span_color_calib->value.data.u64);
    EXPECT_TRUE(any(callback_color_calib->flags, EntryFlags::Derived));

    const Entry* callback_color_data
        = find_entry(callback_store, "mk_canon_colordata8_0", 0x0043U);
    const Entry* span_color_data
        = find_entry(span_store, "mk_canon_colordata8_0", 0x0043U);
    ASSERT_NE(callback_color_data, nullptr);
    ASSERT_NE(span_color_data, nullptr);
    EXPECT_EQ(callback_color_data->value.data.u64, 6100U);
    EXPECT_EQ(callback_color_data->value.data.u64,
              span_color_data->value.data.u64);
    EXPECT_TRUE(any(callback_color_data->flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, RandomAccessDecodesCanonExternalCameraInfo)
{
    const std::vector<std::byte> mn = make_canon_camera_info_psinfo_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));

    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore span_store;
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, {}, options);
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.input.ok());
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    span_store.finalize();
    callback_store.finalize();
    const Entry* callback_camera_info
        = find_entry(callback_store, "mk_canon_camerainfo_0", 0x0003U);
    const Entry* span_camera_info
        = find_entry(span_store, "mk_canon_camerainfo_0", 0x0003U);
    ASSERT_NE(callback_camera_info, nullptr);
    ASSERT_NE(span_camera_info, nullptr);
    EXPECT_EQ(callback_camera_info->value.data.u64, 42U);
    EXPECT_EQ(callback_camera_info->value.data.u64,
              span_camera_info->value.data.u64);

    const Entry* callback_psinfo
        = find_entry(callback_store, "mk_canon_psinfo_0", 0x0004U);
    const Entry* span_psinfo
        = find_entry(span_store, "mk_canon_psinfo_0", 0x0004U);
    ASSERT_NE(callback_psinfo, nullptr);
    ASSERT_NE(span_psinfo, nullptr);
    EXPECT_EQ(callback_psinfo->value.data.i64, 3);
    EXPECT_EQ(callback_psinfo->value.data.i64, span_psinfo->value.data.i64);
}

TEST(MakerNoteDecode, RandomAccessCanonCameraInfoHonorsValueScratchLimit)
{
    const std::vector<std::byte> mn = make_canon_camera_info_psinfo_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
    const uint32_t maker_offset=static_cast<uint32_t>(tiff.size()-mn.size());
    write_u32le_at(&tiff,maker_offset+10U,maker_offset+18U);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store, RandomAccessReadLimits {},
                                   128U);
    EXPECT_TRUE(result.input.ok());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::OutputTruncated);
    const uint64_t required_scratch
        = 18U + static_cast<uint64_t>(mn.size() - 18U);
    EXPECT_EQ(result.value_scratch_needed, required_scratch);
    EXPECT_EQ(result.maker_note_paths_skipped, 1U);
    EXPECT_TRUE(result.maker_note_path_location_known);
    EXPECT_EQ(result.maker_note_path_tag, 0x000dU);
    EXPECT_EQ(result.maker_note_path_offset,
              static_cast<uint64_t>(tiff.size() - mn.size() + 18U));
}

TEST(MakerNoteDecode, RandomAccessCanonValueRefillStopsAtValueEnd)
{
    const std::vector<std::byte> mn = make_canon_filterinfo_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    const uint32_t maker_note_offset
        = static_cast<uint32_t>(tiff.size() - mn.size());
    write_u32le_at(&tiff, maker_note_offset + 10U, maker_note_offset + 18U);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
    const uint64_t value_end = static_cast<uint64_t>(maker_note_offset) + 18U
                               + 48U;
    std::array<std::byte, 128U> pixel_tail {};
    tiff.insert(tiff.end(), pixel_tail.begin(), pixel_tail.end());

    bool touched_pixel_tail = false;
    MetaStore store;
    constexpr size_t kValueScratchBytes = 18U + 48U;
    const ExifRandomAccessDecodeResult result = decode_makernote_callback(
        tiff, store, RandomAccessReadLimits {}, kValueScratchBytes, 128U, 64U,
        value_end, &touched_pixel_tail);
    EXPECT_TRUE(result.input.ok());
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(result.value_scratch_needed, 0U);
    EXPECT_FALSE(touched_pixel_tail);

    store.finalize();
    const Entry* orientation
        = find_entry(store, "mk_canon_filterinfo_0", 0x0402U);
    ASSERT_NE(orientation, nullptr);
    EXPECT_EQ(orientation->value.data.u64, 2U);
}

TEST(MakerNoteDecode,
     RandomAccessCanonFilterInfoRelativeBoundaryMatchesMemory)
{
    const std::vector<std::byte> mn = make_canon_filterinfo_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));

    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore memory_store;
    const ExifDecodeResult memory_result
        = decode_exif_tiff(tiff, memory_store, {}, options);
    EXPECT_EQ(memory_result.status, ExifDecodeStatus::Ok);
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.input.ok());
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.maker_note_paths_skipped, 0U);

    memory_store.finalize();
    callback_store.finalize();
    EXPECT_EQ(memory_store.find_all(exif_key("mk_canon_filterinfo_0", 0x0402U))
                  .size(),
              1U);
    const Entry* orientation=find_entry(callback_store,"mk_canon_filterinfo_0",0x0402U);
    ASSERT_NE(orientation,nullptr);
    EXPECT_EQ(orientation->value.data.u64,2U);
}

TEST(MakerNoteDecode,
     RandomAccessCanonFilterInfoFetchesPaddedAlternateDirectory)
{
    std::vector<std::byte> mn = make_canon_filterinfo_makernote();
    // Padding moves the valid relative directory away from the exact IFD-end
    // tie-break. Both decoders must validate and follow the alternate signature.
    mn.insert(mn.begin()+18U,6U,std::byte{0});
    write_u32le_at(&mn,10U,24U);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));

    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore memory_store;
    const ExifDecodeResult memory_result
        = decode_exif_tiff(tiff, memory_store, {}, options);
    EXPECT_EQ(memory_result.status, ExifDecodeStatus::Ok);
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.input.ok());
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.maker_note_paths_skipped, 0U);
    EXPECT_FALSE(callback_result.maker_note_path_location_known);

    memory_store.finalize();
    callback_store.finalize();
    EXPECT_EQ(memory_store.find_all(exif_key("mk_canon_filterinfo_0", 0x0402U))
                  .size(),
              1U);
    const Entry* orientation
        = find_entry(callback_store, "mk_canon_filterinfo_0", 0x0402U);
    ASSERT_NE(orientation, nullptr);
    EXPECT_EQ(orientation->value.data.u64, 2U);
    const Entry* position
        = find_entry(callback_store, "mk_canon_filterinfo_0", 0x0403U);
    ASSERT_NE(position, nullptr);
    EXPECT_EQ(position->value.count, 2U);
    const std::span<const std::byte> position_bytes
        = callback_store.arena().span(position->value.data.span);
    ASSERT_EQ(position_bytes.size(), 8U);
    uint32_t values[2] {};
    std::memcpy(values, position_bytes.data(), position_bytes.size());
    EXPECT_EQ(values[0], 300U);
    EXPECT_EQ(values[1], 700U);
}

TEST(MakerNoteDecode,
     RandomAccessCanonAlternateDirectoryKeepsScratchAndIoBounds)
{
    std::vector<std::byte> mn = make_canon_filterinfo_makernote();
    mn.insert(mn.begin() + 18U, 6U, std::byte { 0 });
    write_u32le_at(&mn, 10U, 24U);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
    const uint64_t pixel_start = tiff.size();
    tiff.resize(tiff.size() + 128U, std::byte { 0xff });
    bool touched_pixels = false;
    MetaStore store;
    constexpr size_t kRequiredScratch = 18U + 48U;
    const ExifRandomAccessDecodeResult baseline = decode_makernote_callback(
        tiff, store, {}, kRequiredScratch, 64U, 0U, pixel_start,
        &touched_pixels);
    EXPECT_TRUE(baseline.complete());
    EXPECT_FALSE(touched_pixels);
    EXPECT_EQ(baseline.value_scratch_needed, 0U);
    store.finalize();
    ASSERT_NE(find_entry(store, "mk_canon_filterinfo_0", 0x0402U), nullptr);

    MetaStore limited_store;
    const ExifRandomAccessDecodeResult limited = decode_makernote_callback(
        tiff, limited_store, {}, 18U, 24U, 0U);
    EXPECT_FALSE(limited.complete());
    EXPECT_EQ(limited.value_scratch_needed, kRequiredScratch);
    EXPECT_EQ(limited.maker_note_paths_skipped, 1U);

    ASSERT_GT(baseline.input.requests_issued, 1U);
    RandomAccessReadLimits limits;
    limits.max_requests = baseline.input.requests_issued - 1U;
    MetaStore request_store;
    const ExifRandomAccessDecodeResult requests = decode_makernote_callback(
        tiff, request_store, limits, kRequiredScratch, 64U, 0U);
    EXPECT_EQ(requests.input.code, RandomAccessReadCode::RequestLimitExceeded);
    EXPECT_LE(requests.input.requests_issued, limits.max_requests);

    limits = {};
    limits.max_total_bytes = baseline.input.bytes_requested - 1U;
    MetaStore byte_store;
    const ExifRandomAccessDecodeResult bytes = decode_makernote_callback(
        tiff, byte_store, limits, kRequiredScratch, 64U, 0U);
    EXPECT_EQ(bytes.input.code, RandomAccessReadCode::ByteLimitExceeded);
    EXPECT_LE(bytes.input.bytes_requested, limits.max_total_bytes);

    MetaStore denied_store;
    bool touched_denied = false;
    const ExifRandomAccessDecodeResult denied = decode_makernote_callback(
        tiff, denied_store, {}, kRequiredScratch, 64U, 0U,
        pixel_start - 48U, &touched_denied);
    EXPECT_TRUE(touched_denied);
    EXPECT_EQ(denied.input.code, RandomAccessReadCode::IoError);
    EXPECT_FALSE(denied.complete());
    EXPECT_EQ(denied.maker_note_paths_skipped, 1U);
}

TEST(MakerNoteDecode,
     RandomAccessCanonInvalidAlternateSignatureRemainsExplicit)
{
    std::vector<std::byte> mn = make_canon_filterinfo_makernote();
    mn.insert(mn.begin() + 18U, 6U, std::byte { 0 });
    write_u32le_at(&mn, 10U, 24U);
    write_u32le_at(&mn, 24U, 44U);
    for (bool separate_directory : { false, true }) {
        SCOPED_TRACE(separate_directory);
        std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
        ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
        const size_t original_note_off = tiff.size() - mn.size();
        uint64_t expected_offset = original_note_off + 24U;
        if (separate_directory) {
            // Keep the original absolute-fallback assertion in a layout where
            // [24, 72) does not intersect the MakerNote directory. The original
            // layout starts its IFD at 62, so that same candidate overlaps it
            // and must now be rejected in favor of the relative address 86.
            ASSERT_EQ(original_note_off, 62U);
            tiff.insert(tiff.begin() + original_note_off,
                        128U - original_note_off, std::byte { 0 });
            write_u32le_at(&tiff, 54U, 128U);
            expected_offset = 24U;
        }
        MetaStore store;
        const ExifRandomAccessDecodeResult result
            = decode_makernote_callback(tiff, store, {}, 18U + 48U, 64U,
                                        0U);
        EXPECT_TRUE(result.input.ok());
        EXPECT_FALSE(result.complete());
        EXPECT_EQ(result.maker_note_paths_skipped, 1U);
        EXPECT_TRUE(result.maker_note_path_location_known);
        EXPECT_EQ(result.maker_note_path_offset, expected_offset);
        EXPECT_EQ(result.maker_note_path_tag, 0x4024U);
        store.finalize();
        EXPECT_EQ(find_entry(store, "mk_canon_filterinfo_0", 0x0402U), nullptr);
    }
}

TEST(MakerNoteDecode, RandomAccessCanonAfInfo2ScansOnlyDeclaredMakerNoteSpan)
{
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_with_scan_payload(32U, 30U, 200U);
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark II", mn);
    tiff.resize(tiff.size() + 168U, std::byte { 0 });

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.input.ok());
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.maker_note_paths_skipped, 0U);

    store.finalize();
    const std::span<const EntryId> selected_ids = store.find_all(
        exif_key("mk_canon_afinfo2_0", 0x000dU));
    ASSERT_EQ(selected_ids.size(), 1U);
    EXPECT_EQ(store.entry(selected_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(selected_ids[0]).value.elem_type,
              MetaElementType::I16);
    EXPECT_EQ(store.entry(selected_ids[0]).value.data.i64, 4);
    const std::span<const EntryId> alias_ids = store.find_all(
        exif_key("mk_canon_afinfo2_0", 0x260dU));
    ASSERT_EQ(alias_ids.size(), 1U);
    EXPECT_EQ(store.entry(alias_ids[0]).value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(store.entry(alias_ids[0]).value.elem_type, MetaElementType::I16);
    EXPECT_EQ(store.entry(alias_ids[0]).value.data.i64, 4);
}

TEST(MakerNoteDecode, RandomAccessCanonAfInfo2DoesNotScanPastDeclaredMakerNote)
{
    const std::vector<std::byte> canonical = make_canon_afinfo2_makernote();
    std::vector<std::byte> mn(canonical.begin(), canonical.begin() + 14U);
    write_u16le_at(&mn, 0U, 2U);
    write_u32le_at(&mn, 10U, 30U);
    append_classic_ifd_entry_le(&mn, 0x7FFEU, 3U, 48U, UINT32_MAX);
    append_u32le(&mn, 0U);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    const uint64_t maker_note_offset = static_cast<uint64_t>(tiff.size()
                                                             - mn.size());
    tiff.resize(tiff.size() + 96U, std::byte { 0 });
    tiff.insert(tiff.end(), canonical.begin() + 18U, canonical.end());
    bool touched_after_primary = false;
    MetaStore store;
    const ExifRandomAccessDecodeResult result = decode_makernote_callback(
        tiff, store, RandomAccessReadLimits {}, 4096U, 64U, 0U,
        maker_note_offset + 30U + 96U, &touched_after_primary);
    EXPECT_TRUE(result.input.ok());
    EXPECT_FALSE(touched_after_primary);
    EXPECT_FALSE(result.complete());
    EXPECT_EQ(result.maker_note_paths_skipped, 1U);
    EXPECT_TRUE(result.maker_note_path_location_known);
    EXPECT_EQ(result.maker_note_path_tag, 0x0026U);

    store.finalize();
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x0000U), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x2600U), nullptr);
}

TEST(MakerNoteDecode, RandomAccessCanonAfInfo2ScanWorkBudgetIsFinite)
{
    constexpr uint32_t kPayloadOffset = 8192U;
    constexpr uint32_t kPayloadBytes  = 96U;
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_with_scan_payload(
            kPayloadOffset, 30U, kPayloadOffset + kPayloadBytes + 212U);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
    tiff.resize(tiff.size() + 308U, std::byte { 0 });

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store, RandomAccessReadLimits {},
                                    10000U, 64U, 64U);
    EXPECT_TRUE(result.input.ok());
    EXPECT_FALSE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(result.decode.limit_reason, ExifLimitReason::ValueCountTooLarge);
    EXPECT_EQ(result.maker_note_paths_skipped, 1U);

    store.finalize();
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x0000U), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x2600U), nullptr);
}

TEST(MakerNoteDecode, RandomAccessCanonAfInfo2ScanReadLimitKeepsResidual)
{
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_with_scan_payload(32U, 30U, 200U, true);
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark II", mn);
    tiff.resize(tiff.size() + 168U, std::byte { 0 });
    const uint64_t maker_note_offset = static_cast<uint64_t>(tiff.size() - 168U
                                                             - mn.size());

    MetaStore baseline_store;
    const ExifRandomAccessDecodeResult baseline
        = decode_makernote_callback(tiff, baseline_store);
    ASSERT_TRUE(baseline.input.ok());
    ASSERT_TRUE(baseline.complete());
    ASSERT_GT(baseline.input.bytes_requested, 0U);

    RandomAccessReadLimits limits;
    limits.max_total_bytes = baseline.input.bytes_requested - 1U;
    MetaStore limited_store;
    const ExifRandomAccessDecodeResult limited
        = decode_makernote_callback(tiff, limited_store, limits);
    EXPECT_EQ(limited.input.code, RandomAccessReadCode::ByteLimitExceeded);
    EXPECT_FALSE(limited.input.ok());
    EXPECT_EQ(limited.input.failure_offset, maker_note_offset + 32U);
    EXPECT_EQ(limited.input.failure_request_bytes, 96U);
    EXPECT_EQ(limited.decode.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_FALSE(limited.complete());
    EXPECT_EQ(limited.maker_note_paths_skipped, 1U);
    EXPECT_TRUE(limited.maker_note_path_location_known);
    EXPECT_EQ(limited.maker_note_path_offset, maker_note_offset + 30U);
    EXPECT_EQ(limited.maker_note_path_tag, 0x0026U);

    limited_store.finalize();
    EXPECT_EQ(find_entry(limited_store, "mk_canon_afinfo2_0", 0x000dU),
              nullptr);
    EXPECT_EQ(find_entry(limited_store, "mk_canon_afinfo2_0", 0x260dU),
              nullptr);
}

TEST(MakerNoteDecode,
     RandomAccessCanonAfInfo2ScanStopsAfterEarlierScratchExhaustion)
{
    constexpr uint32_t kLargeIfd0ValueBytes = 512U;
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_with_scan_payload(32U, 30U, 200U);
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_large_ifd0_value(
            "Canon", mn, kLargeIfd0ValueBytes);
    tiff.resize(tiff.size() + 168U, std::byte { 0 });

    const std::vector<std::byte> valid_primary_mn
        = make_canon_afinfo2_makernote_with_scan_payload(32U, 32U, 200U);
    std::vector<std::byte> valid_primary_tiff
        = make_test_tiff_with_makernote_and_large_ifd0_value(
            "Canon", valid_primary_mn, kLargeIfd0ValueBytes);
    valid_primary_tiff.resize(valid_primary_tiff.size() + 168U,
                              std::byte { 0 });

    MetaStore control_store;
    const ExifRandomAccessDecodeResult control
        = decode_makernote_callback(valid_primary_tiff, control_store, {}, 256U,
                                    64U, 0U);
    ASSERT_TRUE(control.input.ok());
    ASSERT_EQ(control.value_scratch_needed, kLargeIfd0ValueBytes);
    ASSERT_EQ(control.maker_note_paths_skipped, 0U);
    ASSERT_GT(control.input.requests_issued, 0U);
    control_store.finalize();
    ASSERT_NE(find_entry(control_store, "mk_canon_afinfo2_0", 0x000cU),
              nullptr);

    RandomAccessReadLimits limits;
    limits.max_requests = control.input.requests_issued;

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store, limits, 256U, 64U, 0U);
    EXPECT_TRUE(result.input.ok());
    EXPECT_EQ(result.input.requests_issued, control.input.requests_issued);
    EXPECT_EQ(result.value_scratch_needed, kLargeIfd0ValueBytes);
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::OutputTruncated);
    EXPECT_FALSE(result.complete());
    EXPECT_EQ(result.maker_note_paths_skipped, 1U);
    EXPECT_TRUE(result.maker_note_path_location_known);
    EXPECT_EQ(result.maker_note_path_tag, 0x0026U);
    EXPECT_EQ(result.maker_note_path_offset,
              static_cast<uint64_t>(tiff.size() - 168U - mn.size() + 30U));

    store.finalize();
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x0000U), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x2600U), nullptr);
}


TEST(MakerNoteDecode, DecodesCanonCustomFunctions2IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_canon_custom_functions2_makernote();
    const std::string_view make = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0101));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode,
     RandomAccessCanonCustomFunctionsFetchesAlternateAndChecksSignature)
{
    for (uint32_t variant = 0U; variant < 3U; ++variant) {
        SCOPED_TRACE(variant);
        std::vector<std::byte> mn = make_canon_custom_functions2_makernote();
        mn.insert(mn.begin() + 18U, 6U, std::byte { 0 });
        write_u32le_at(&mn, 10U, 24U);
        if (variant == 1U) {
            write_u16le_at(&mn, 24U, 30U);
        } else if (variant == 2U) {
            write_u32le_at(&mn, 28U, 0x10001U);
        }
        std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon", mn);
        ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
        const uint64_t pixel_start = tiff.size();
        tiff.resize(tiff.size() + 128U, std::byte { 0xff });
        bool touched_pixels = false;
        MetaStore store;
        constexpr size_t kRequiredScratch = 18U + 32U;
        const ExifRandomAccessDecodeResult result = decode_makernote_callback(
            tiff, store, {}, kRequiredScratch, 64U, 0U, pixel_start,
            &touched_pixels);
        EXPECT_TRUE(result.input.ok());
        EXPECT_FALSE(touched_pixels);
        EXPECT_EQ(result.complete(), variant == 0U);
        EXPECT_EQ(result.maker_note_paths_skipped, variant == 0U ? 0U : 1U);
        store.finalize();
        const Entry* entry
            = find_entry(store, "mk_canoncustom_functions2_0", 0x0101U);
        if (variant == 0U) {
            ASSERT_NE(entry, nullptr);
            EXPECT_EQ(entry->value.data.u64, 0U);
        } else {
            EXPECT_EQ(entry, nullptr);
        }
    }
}

TEST(MakerNoteDecode,
     DecodesCanonCustomFunctions2IntoDerivedIfdWithBigEndianParent)
{
    const std::vector<std::byte> mn = make_canon_custom_functions2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_big_endian_parent("Canon", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0101));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, MarksCanonCustomFunctions2Tag0103IsoExpansionForScalar)
{
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_tag0103_makernote(1U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0103));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ISOSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ISOExpansion"));
}

TEST(MakerNoteDecode, MarksCanonCustomFunctions2Tag0103IsoSpeedRangeForArray)
{
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_tag0103_makernote(3U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0103));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ISOSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ISOSpeedRange"));
}

TEST(MakerNoteDecode, MarksCanonCustomFunctions2Tag010cPlaceholderForArray)
{
    static constexpr uint32_t kVals[] = {
        9216U, 0xfffff100U, 9216U, 0xfffff100U, 10752U, 0xfffff100U,
    };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x010CU, std::span<const uint32_t>(kVals));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS R10", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x010C));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions2010C);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ShutterSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("CanonCustom_Functions2_0x010c"));
}

TEST(MakerNoteDecode,
     MarksCanonCustomFunctions2Tag010cPlaceholderForR7CompatCohort)
{
    static constexpr uint32_t kVals[] = {
        9216U,
        0xfffff100U,
        9216U,
        0xfffff100U,
    };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x010CU, std::span<const uint32_t>(kVals));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS R7", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x010C));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions2010C);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ShutterSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("CanonCustom_Functions2_0x010c"));
}

TEST(MakerNoteDecode,
     MarksCanonCustomFunctions2Tag010cPlaceholderForR3CompatCohort)
{
    static constexpr uint32_t kVals[] = {
        9984U, 0xfffff100U, 12288U, 0xfffff100U, 12288U, 0xfffff100U,
    };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x010CU, std::span<const uint32_t>(kVals));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS R3", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x010C));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions2010C);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ShutterSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("CanonCustom_Functions2_0x010c"));
}

TEST(MakerNoteDecode,
     LeavesCanonCustomFunctions2Tag010cCompatCanonicalForRSeriesCohort)
{
    static constexpr uint32_t kVals[] = {
        9216U,
        0xfffff100U,
        9216U,
        0xfffff100U,
    };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x010CU, std::span<const uint32_t>(kVals));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS R", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x010C));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ShutterSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ShutterSpeedRange"));
}

TEST(MakerNoteDecode,
     LeavesCanonCustomFunctions2Tag010cCanonicalForThreeElementRange)
{
    static constexpr uint32_t kVals[] = { 0U, 160U, 16U };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x010CU, std::span<const uint32_t>(kVals));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 5DS", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x010C));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ShutterSpeedRange"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ShutterSpeedRange"));
}

TEST(MakerNoteDecode,
     MarksCanonCustomFunctions2Tag0510SuperimposedDisplayForDslrModel)
{
    static constexpr uint32_t kVal[] = { 0U };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x0510U, std::span<const uint32_t>(kVal));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 70D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0510));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions20510);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("VFDisplayIllumination"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("SuperimposedDisplay"));
}

TEST(MakerNoteDecode,
     MarksCanonCustomFunctions2Tag0701ShutterButtonForCompatModel)
{
    static constexpr uint32_t kVal[] = { 0U };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x0701U, std::span<const uint32_t>(kVal));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 40D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0701));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions20701);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("Shutter-AELock"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ShutterButtonAFOnButton"));
}

TEST(MakerNoteDecode,
     MarksCanonCustomFunctions2Tag0701ShutterButtonForRebelAliasModel)
{
    static constexpr uint32_t kVal[] = { 0U };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x0701U, std::span<const uint32_t>(kVal));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS REBEL T4i", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0701));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions20701);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ShutterButtonAFOnButton"));
}

TEST(MakerNoteDecode,
     MarksCanonCustomFunctions2Tag0701AfAndMeteringFor60dCohort)
{
    static constexpr uint32_t kVal[] = { 0U };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x0701U, std::span<const uint32_t>(kVal));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 60D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0701));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonCustomFunctions20701);
    EXPECT_EQ(e.origin.name_context_variant, 2U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("Shutter-AELock"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("AFAndMeteringButtons"));
}

TEST(MakerNoteDecode, LeavesCanonCustomFunctions2Tag0701CanonicalFor550dCohort)
{
    static constexpr uint32_t kVal[] = { 0U };
    const std::vector<std::byte> mn
        = make_canon_custom_functions2_single_entry_makernote(
            0x0701U, std::span<const uint32_t>(kVal));
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 550D",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions2_0", 0x0701));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Shutter-AELock"));
}

TEST(MakerNoteDecode, MarksCanonMainTag0038PlaceholderForByteBlob)
{
    const std::vector<std::byte> mn = make_canon_makernote_main_tag0038_bytes();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x0038));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("BatteryType"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Canon_0x0038"));
}

TEST(MakerNoteDecode, KeepsCanonMainTag0038BatteryTypeForLongByteBlob)
{
    const std::vector<std::byte> mn
        = make_canon_makernote_main_tag0038_long_bytes();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x0038));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("BatteryType"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("BatteryType"));
}

TEST(MakerNoteDecode, SelectsCanonCustom350dTableFromCountFallback)
{
    const std::vector<std::byte> mn
        = make_canon_custom_functions_0x000f_makernote(9U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canoncustom_functionsunknown_0", 0x0000))
            .empty());
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions350d_0", 0x0000));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("SetButtonCrossKeysFunc"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("SetButtonCrossKeysFunc"));
}

TEST(MakerNoteDecode, SelectsCanonCustom400dTableForXtiModel)
{
    const std::vector<std::byte> mn
        = make_canon_custom_functions_0x000f_makernote(11U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote_and_model(
        "Canon", "Canon EOS DIGITAL REBEL XTi", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canoncustom_functions350d_0", 0x0009))
            .empty());
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions400d_0", 0x0009));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("MagnifiedView"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("MagnifiedView"));
}

TEST(MakerNoteDecode, SelectsCanonCustomD30TableFromCountFallbackWithHeaderWord)
{
    const std::vector<std::byte> mn
        = make_canon_custom_functions_0x000f_with_size_header_makernote(16U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canoncustom_functionsunknown_0", 0x0000))
            .empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canoncustom_functionsd30_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("CanonCustom_FunctionsD30_0x0000"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("CanonCustom_FunctionsD30_0x0000"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canoncustom_functionsd30_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("LongExposureNoiseReduction"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("LongExposureNoiseReduction"));
    }
}

TEST(MakerNoteDecode, NamesUnknownCanonCustomFunctions5dTagWithPlaceholder)
{
    const std::vector<std::byte> mn
        = make_canon_custom_functions_0x000f_makernote(22U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 5D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canoncustom_functions5d_0", 0x0015));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("CanonCustom_Functions5D_0x0015"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("CanonCustom_Functions5D_0x0015"));
}

TEST(MakerNoteDecode,
     DecodesCanonCustomFunctions1DAndPersonalFunctionsIntoDerivedIfds)
{
    std::vector<std::byte> mn   = make_canon_custom_functions1d_makernote();
    const std::string_view make = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canoncustom_functions1d_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canoncustom_functions1d_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canoncustom_personalfuncs_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canoncustom_personalfuncvalues_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 63U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}


TEST(MakerNoteDecode, DecodesCanonMakernoteWithTruncatedDeclaredByteCount)
{
    std::vector<std::byte> mn   = make_canon_truncated_count_makernote();
    const std::string_view make = "Canon";
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    // Declare an unrealistically small MakerNote count to force the decoder
    // to rely on bounds checks against the full EXIF/TIFF buffer.
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 10));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x0006));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Text);
    EXPECT_EQ(e.value.text_encoding, TextEncoding::Ascii);
    EXPECT_FALSE(any(e.flags, EntryFlags::Derived));
}


TEST(MakerNoteDecode, DecodesCanonCameraInfoPictureStyleIntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_canon_camera_info_psinfo_makernote();
    const std::string_view make = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 42U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I32);
        EXPECT_EQ(e.value.data.i64, 3);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo_0", 0x00d8));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 129U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, RejectsPartialIfdCoincidenceInCanonCameraInfo)
{
    std::vector<std::byte> cam(0x0300U, std::byte { 0 });
    const size_t candidate = 140U;
    write_u16le_at(&cam, candidate, 8U);
    for (uint32_t i = 0U; i < 8U; ++i) {
        const size_t entry = candidate + 2U + i * 12U;
        write_u16le_at(&cam, entry, static_cast<uint16_t>(0xd100U + i));
        write_u16le_at(&cam, entry + 2U, i < 6U ? 3U : 2U);
        write_u32le_at(&cam, entry + 4U, i < 6U ? 1U : 100U);
        write_u32le_at(&cam, entry + 8U, i < 6U ? 42U : 0xffff0000U);
    }
    const char firmware[] = "1.0.7";
    std::memcpy(cam.data() + 0x019bU, firmware, sizeof(firmware));
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 1200D",
                                                  mn);
    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote      = true;
    const ExifDecodeResult result = decode_exif_tiff(tiff, store, ifds,
                                                     options);
    ASSERT_EQ(result.status, ExifDecodeStatus::Ok);
    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo600d_0", 0xd100U)).empty());
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerainfo600d_0", 0x019bU));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& entry = store.entry(ids[0]);
    ASSERT_EQ(entry.value.kind, MetaValueKind::Text);
    const std::span<const std::byte> raw = store.arena().span(
        entry.value.data.span);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                               raw.size()),
              "1.0.7");
    EXPECT_FALSE(store.find_all(exif_key("mk_canon0", 0x000dU)).empty());
}

TEST(MakerNoteDecode, CanonG9WbInfoDecodesExternalValuesAndKeepsSignedWordArrays)
{
    std::vector<std::byte> mn;
    append_u16le(&mn, 1U);
    append_u16le(&mn, 0x0029U);
    append_u16le(&mn, 1U);
    append_u32le(&mn, 2048U);
    append_u32le(&mn, 18U);
    append_u32le(&mn, 0U);
    mn.resize(18U + 2048U);
    const uint16_t tags[] = { 0x0002U, 0x000aU, 0x0012U, 0x001aU, 0x0022U,
                              0x002aU, 0x0032U, 0x003aU, 0x0042U, 0x004aU };
    for (uint16_t tag : tags) {
        for (uint32_t i = 0U; i < 4U; ++i) {
            write_u32le_at(&mn, 18U + tag * 4U + i * 4U,
                           i == 1U ? 0xffffffffU : 0x01020300U + i);
        }
    }
    std::vector<std::byte> tiff = make_test_tiff_with_makernote_and_model(
        "Canon", "Canon PowerShot G9", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 18U));
    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {}, options);
    ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result = decode_makernote_callback(tiff, callback_store);
    ASSERT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(callback_result.decode.entries_decoded, span_result.entries_decoded);
    for (MetaStore* store : { &span_store, &callback_store }) {
        store->finalize();
        for (uint16_t tag : tags) {
            const auto ids = store->find_all(exif_key("mk_canon_wbinfo_0", tag));
            ASSERT_EQ(ids.size(), 1U);
            const Entry& entry = store->entry(ids[0]);
            EXPECT_EQ(entry.value.elem_type, MetaElementType::I32);
            EXPECT_EQ(entry.value.count, 4U);
            const auto raw = store->arena().span(entry.value.data.span);
            ASSERT_EQ(raw.size(), 16U);
            std::array<int32_t, 4> levels {};
            std::memcpy(levels.data(), raw.data(), raw.size());
            EXPECT_EQ(levels[0], 0x01020300);
            EXPECT_EQ(levels[1], -1);
            EXPECT_EQ(levels[3], 0x01020303);
        }
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo450dSubIfdFromModel)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x0107, "1.2.3", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 450D",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x0107)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo450d_0", 0x0107));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "1.2.3");
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo1100dSubIfdFor1100dCohort)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x019b, "1.0.1", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 1100D",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x019b)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo1100d_0", 0x019b));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "1.0.1");
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo600dSubIfdForKissX70Alias)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x019b, "1.0.9", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS Kiss X70",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo650d_0", 0x019b)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo600d_0", 0x019b));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "1.0.9");
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo600dSubIfdForRebelT3iAlias)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x019b, "1.1.4", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS REBEL T3i", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo1100d_0", 0x019b)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo600d_0", 0x019b));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "1.1.4");
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo7dSubIfdFromModel)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x01ac, "1.2.0", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 7D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x01ac)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo7d_0", 0x01ac));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "1.2.0");
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo7dSubIfdFromCandidateTags)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ifd_ascii(0x01ac, "1.0.7", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x01ac)).empty());
    EXPECT_FALSE(
        store.find_all(exif_key("mk_canon_camerainfo7d_0", 0x01ac)).empty());
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo1dSubIfdFor1dsModel)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_u16(0x0048, 5300U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS-1DS", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x0048)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo1d_0", 0x0048));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 5300U);
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfoUnknownSubIfdFor5dsModel)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x016b, "1234567890ABCDEF",
                                                 16U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 5DS", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo5d_0", 0x016b)).empty());
    EXPECT_FALSE(
        store.find_all(exif_key("mk_canon_camerainfounknown_0", 0x016b))
            .empty());
}

TEST(MakerNoteDecode, SelectsCanonCameraInfoUnknownSubIfdForR1Model)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x05c1, "1.0.0", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS R1", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x05c1)).empty());
    EXPECT_FALSE(
        store.find_all(exif_key("mk_canon_camerainfounknown_0", 0x05c1))
            .empty());
}

TEST(MakerNoteDecode, SelectsCanonCameraInfoUnknown32SubIfdForPowerShotS1)
{
    const std::vector<std::byte> mn
        = make_canon_camera_info_u32_table_makernote(0x0048U, 0x0047U, 19U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon PowerShot S1 IS", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfounknown32_0", 0x0047));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 19U);
    }
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo6dSubIfdFromCandidateTags)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ifd_ascii(0x0256, "1.1.2", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x0256)).empty());
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerainfo6d_0", 0x0256));
    ASSERT_FALSE(ids.empty());
    bool found_text = false;
    for (size_t i = 0; i < ids.size(); ++i) {
        const Entry& e = store.entry(ids[i]);
        if (e.value.kind != MetaValueKind::Text) {
            continue;
        }
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        if (std::string_view(reinterpret_cast<const char*>(raw.data()),
                             raw.size())
            == "1.1.2") {
            found_text = true;
            break;
        }
    }
    EXPECT_TRUE(found_text);
}

TEST(MakerNoteDecode, SelectsCanonCameraInfo6dSubIfdFromModel)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_ascii(0x0256, "1.2.6", 6U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 6D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_canon_camerainfo_0", 0x0256)).empty());
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerainfo6d_0", 0x0256));
    ASSERT_FALSE(ids.empty());
    bool found_text = false;
    for (size_t i = 0; i < ids.size(); ++i) {
        const Entry& e = store.entry(ids[i]);
        if (e.value.kind != MetaValueKind::Text) {
            continue;
        }
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        if (std::string_view(reinterpret_cast<const char*>(raw.data()),
                             raw.size())
            == "1.2.6") {
            found_text = true;
            break;
        }
    }
    EXPECT_TRUE(found_text);
}

TEST(MakerNoteDecode, DecodesCanonCameraInfo1dMarkIiExtraFields)
{
    std::vector<std::byte> cam(static_cast<size_t>(0x0075) + 5U,
                               std::byte { 0 });
    cam[0x0066] = std::byte { 7 };
    std::memcpy(cam.data() + 0x0075, "0400", 4U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS-1D Mark II", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo1dmkii_0", 0x0066));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 7U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo1dmkii_0", 0x0075));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "0400");
    }
}

TEST(MakerNoteDecode, DecodesCanonCameraInfo1dMarkIinExtraFields)
{
    std::vector<std::byte> cam(static_cast<size_t>(0x0079) + 5U,
                               std::byte { 0 });
    cam[0x0074] = std::byte { 3 };
    std::memcpy(cam.data() + 0x0079, "0800", 4U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS-1D Mark II N", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo1dmkiin_0", 0x0074));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_camerainfo1dmkiin_0", 0x0079));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size()),
                  "0800");
    }
}

TEST(MakerNoteDecode, DecodesCanonCameraInfo5dTimestamp)
{
    const std::vector<std::byte> cam
        = make_canon_camera_info_blob_with_u32(0x011c, 0x01020304U);
    const std::vector<std::byte> mn = make_canon_camera_info_blob_makernote(
        cam);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 5D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_camerainfo5d_0", 0x011c));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0x01020304U);
}


TEST(MakerNoteDecode, DecodesCanonCameraInfoPictureStyle2IntoDerivedIfd)
{
    std::vector<std::byte> mn   = make_canon_camera_info_psinfo2_makernote();
    const std::string_view make = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo2_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I32);
        EXPECT_EQ(e.value.data.i64, 3);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo2_0", 0x0090));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I32);
        EXPECT_EQ(e.value.data.i64, 7);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo2_0", 0x00e4));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I32);
        EXPECT_EQ(e.value.data.i64, 2);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo2_0", 0x00f0));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 129U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, PrefersCanonCameraInfoPsinfoFor1000dCohort)
{
    std::vector<std::byte> mn = make_canon_camera_info_psinfo2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 1000D",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_canon_psinfo2_0", 0x0090)).empty());
    ASSERT_EQ(store.find_all(exif_key("mk_canon_psinfo_0", 0x0090)).size(), 1U);
}

TEST(MakerNoteDecode, PrefersCanonCameraInfoPsinfoFor7dCohort)
{
    std::vector<std::byte> mn = make_canon_camera_info_psinfo2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 7D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_canon_psinfo2_0", 0x0090)).empty());
    ASSERT_EQ(store.find_all(exif_key("mk_canon_psinfo_0", 0x0090)).size(), 1U);
}

TEST(MakerNoteDecode, PrefersCanonCameraInfoPsinfo2For5dMarkIiiCohort)
{
    std::vector<std::byte> mn = make_canon_camera_info_psinfo2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark III", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_canon_psinfo_0", 0x0090)).empty());
    ASSERT_EQ(store.find_all(exif_key("mk_canon_psinfo2_0", 0x0090)).size(),
              1U);
}

TEST(MakerNoteDecode, PrefersCanonCameraInfoPsinfo2ForKissX7iCohort)
{
    std::vector<std::byte> mn = make_canon_camera_info_psinfo2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS Kiss X7i",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_canon_psinfo_0", 0x0090)).empty());
    ASSERT_EQ(store.find_all(exif_key("mk_canon_psinfo2_0", 0x0090)).size(),
              1U);
}

TEST(MakerNoteDecode, PrefersCanonCameraInfoPsinfo2For1dXCohort)
{
    std::vector<std::byte> mn = make_canon_camera_info_psinfo2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS-1D X",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_canon_psinfo_0", 0x0090)).empty());
    ASSERT_EQ(store.find_all(exif_key("mk_canon_psinfo2_0", 0x0090)).size(),
              1U);
}

TEST(MakerNoteDecode,
     FallsBackToCanonCameraInfoPictureStyleWhenPsinfo2TailIsInvalid)
{
    std::vector<std::byte> mn
        = make_canon_camera_info_psinfo_with_invalid_psinfo2_tail_makernote();
    const std::string_view make       = "Canon";
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_canon_psinfo2_0", 0x0090)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I32);
        EXPECT_EQ(e.value.data.i64, 3);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_psinfo_0", 0x00d8));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 129U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}


TEST(MakerNoteDecode, DecodesCanonAfInfo2IntoDerivedIfd)
{
    std::vector<std::byte> mn         = make_canon_afinfo2_makernote();
    const std::string_view make       = "Canon";
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model(make, "Canon PowerShot G5",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afinfo2_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 9U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afinfo2_0", 0x2602));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 9U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afinfo2_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 9U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afinfo2_0", 0x000a));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 9U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afinfo2_0", 0x260a));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.count, 9U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const Entry* unknown_d = find_entry(store, "mk_canon_afinfo2unknown_0",
                                            0x000dU);
        ASSERT_NE(unknown_d, nullptr);
        EXPECT_EQ(unknown_d->value.kind, MetaValueKind::Array);
        EXPECT_EQ(unknown_d->value.elem_type, MetaElementType::I16);
        EXPECT_EQ(unknown_d->value.count, 2U);
        EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x000dU), nullptr);
        EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x260dU), nullptr);
        EXPECT_NE(exif_entry_name(store, *unknown_d,
                                  ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("AFPointsSelected"));
    }
    {
        const Entry* primary = find_entry(store, "mk_canon_afinfo2_0", 0x000eU);
        ASSERT_NE(primary, nullptr);
        EXPECT_EQ(primary->value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(primary->value.elem_type, MetaElementType::U16);
        EXPECT_EQ(primary->value.data.u64, 0U);
    }
}

TEST(MakerNoteDecode, CanonAfInfo2ModelClassificationIsScopedPerTiffAppend)
{
    const std::vector<std::byte> mn = make_canon_afinfo2_makernote();
    const std::vector<std::byte> eos_tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark II", mn);
    const std::vector<std::byte> no_model_tiff
        = make_test_tiff_with_makernote("Canon", mn);
    const std::vector<std::byte> powershot_tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon PowerShot G5",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote          = true;
    const ExifDecodeResult eos_result = decode_exif_tiff(eos_tiff, store, ifds,
                                                         options);
    ASSERT_EQ(eos_result.status, ExifDecodeStatus::Ok);
    const ExifDecodeResult no_model_result
        = decode_exif_tiff(no_model_tiff, store, ifds, options);
    ASSERT_EQ(no_model_result.status, ExifDecodeStatus::Ok);
    const ExifDecodeResult powershot_result
        = decode_exif_tiff(powershot_tiff, store, ifds, options);
    ASSERT_EQ(powershot_result.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(store.find_all(exif_key("mk_canon_afinfo2_0", 0x000dU)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_canon_afinfo2_0", 0x000eU)).size(),
              1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_canon_afinfo2unknown_0", 0x000dU)).size(),
        1U);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_eos
        = decode_makernote_callback(eos_tiff, callback_store);
    ASSERT_TRUE(callback_eos.input.ok());
    ASSERT_TRUE(callback_eos.complete());
    const ExifRandomAccessDecodeResult callback_no_model
        = decode_makernote_callback(no_model_tiff, callback_store);
    ASSERT_TRUE(callback_no_model.input.ok());
    ASSERT_TRUE(callback_no_model.complete());
    const ExifRandomAccessDecodeResult callback_powershot
        = decode_makernote_callback(powershot_tiff, callback_store);
    ASSERT_TRUE(callback_powershot.input.ok());
    ASSERT_TRUE(callback_powershot.complete());

    callback_store.finalize();
    EXPECT_EQ(
        callback_store.find_all(exif_key("mk_canon_afinfo2_0", 0x000dU)).size(),
        1U);
    EXPECT_EQ(
        callback_store.find_all(exif_key("mk_canon_afinfo2_0", 0x000eU)).size(),
        1U);
    EXPECT_EQ(callback_store
                  .find_all(exif_key("mk_canon_afinfo2unknown_0", 0x000dU))
                  .size(),
              1U);
}

TEST(MakerNoteDecode, CanonAfInfo2UsesModelSpecificMultwordLayouts)
{
    const std::vector<std::byte> g5_mn
        = make_canon_afinfo2_makernote_for_points(31U, false, 1U);
    const std::vector<std::byte> g5_tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon PowerShot G5",
                                                  g5_mn);
    MetaStore g5_store;
    std::array<ExifIfdRef, 8> g5_ifds {};
    ExifDecodeOptions options;
    options.decode_makernote         = true;
    const ExifDecodeResult g5_result = decode_exif_tiff(g5_tiff, g5_store,
                                                        g5_ifds, options);
    ASSERT_EQ(g5_result.status, ExifDecodeStatus::Ok);
    g5_store.finalize();

    const uint16_t geometry_tags[4] = { 0x0008U, 0x0009U, 0x000aU, 0x000bU };
    for (uint32_t i = 0U; i < 4U; ++i) {
        const Entry* geometry = find_entry(g5_store, "mk_canon_afinfo2_0",
                                           geometry_tags[i]);
        ASSERT_NE(geometry, nullptr);
        EXPECT_EQ(geometry->value.kind, MetaValueKind::Array);
        EXPECT_EQ(geometry->value.elem_type, MetaElementType::I16);
        EXPECT_EQ(geometry->value.count, 31U);
    }
    const int32_t geometry_starts[4] = { -100, -200, -300, 300 };
    const int32_t geometry_steps[4]  = { -1, -1, -1, 1 };
    for (uint32_t array_index = 0U; array_index < 4U; ++array_index) {
        const Entry* geometry = find_entry(g5_store, "mk_canon_afinfo2_0",
                                           geometry_tags[array_index]);
        ASSERT_NE(geometry, nullptr);
        for (uint32_t point = 0U; point < 31U; ++point) {
            int16_t actual = 0;
            ASSERT_TRUE(
                read_i16_array_element(g5_store, *geometry, point, &actual));
            EXPECT_EQ(actual, geometry_starts[array_index]
                                  + geometry_steps[array_index]
                                        * static_cast<int32_t>(point));
        }
    }
    int16_t width_first = 0;
    int16_t width_last  = 0;
    ASSERT_TRUE(read_i16_array_element(
        g5_store, *find_entry(g5_store, "mk_canon_afinfo2_0", 0x0008U), 0U,
        &width_first));
    ASSERT_TRUE(read_i16_array_element(
        g5_store, *find_entry(g5_store, "mk_canon_afinfo2_0", 0x0008U), 30U,
        &width_last));
    EXPECT_EQ(width_first, -100);
    EXPECT_EQ(width_last, -130);

    const Entry* g5_focus = find_entry(g5_store, "mk_canon_afinfo2_0", 0x000cU);
    const Entry* g5_unknown = find_entry(g5_store, "mk_canon_afinfo2unknown_0",
                                         0x000dU);
    ASSERT_NE(g5_focus, nullptr);
    ASSERT_NE(g5_unknown, nullptr);
    EXPECT_EQ(g5_focus->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(g5_focus->value.count, 2U);
    EXPECT_EQ(g5_unknown->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(g5_unknown->value.count, 3U);
    std::array<int16_t, 66U> mask_words {};
    ASSERT_TRUE(copy_i16_array(g5_store, *g5_focus, mask_words));
    for (uint32_t i = 0U; i < 2U; ++i) {
        EXPECT_EQ(mask_words[i], -32767 + static_cast<int32_t>(i));
    }
    ASSERT_TRUE(copy_i16_array(g5_store, *g5_unknown, mask_words));
    for (uint32_t i = 0U; i < 3U; ++i) {
        EXPECT_EQ(mask_words[i], -32768 + static_cast<int32_t>(i));
    }
    const Entry* g5_primary = find_entry(g5_store, "mk_canon_afinfo2_0",
                                         0x000eU);
    ASSERT_NE(g5_primary, nullptr);
    EXPECT_EQ(g5_primary->value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(g5_primary->value.elem_type, MetaElementType::U16);
    EXPECT_EQ(g5_primary->value.data.u64, 7U);
    EXPECT_EQ(find_entry(g5_store, "mk_canon_afinfo2_0", 0x000dU), nullptr);
    EXPECT_EQ(find_entry(g5_store, "mk_canon_afinfo2_0", 0x260dU), nullptr);

    MetaStore g5_callback_store;
    const ExifRandomAccessDecodeResult g5_callback
        = decode_makernote_callback(g5_tiff, g5_callback_store);
    ASSERT_TRUE(g5_callback.input.ok());
    ASSERT_TRUE(g5_callback.complete());
    g5_callback_store.finalize();
    const Entry* callback_focus = find_entry(g5_callback_store,
                                             "mk_canon_afinfo2_0", 0x000cU);
    const Entry* callback_unknown
        = find_entry(g5_callback_store, "mk_canon_afinfo2unknown_0", 0x000dU);
    ASSERT_NE(callback_focus, nullptr);
    ASSERT_NE(callback_unknown, nullptr);
    EXPECT_EQ(callback_focus->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(callback_focus->value.count, 2U);
    EXPECT_EQ(callback_unknown->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(callback_unknown->value.count, 3U);
    ASSERT_TRUE(copy_i16_array(g5_callback_store, *callback_focus, mask_words));
    EXPECT_EQ(mask_words[0], -32767);
    EXPECT_EQ(mask_words[1], -32766);
    ASSERT_TRUE(
        copy_i16_array(g5_callback_store, *callback_unknown, mask_words));
    EXPECT_EQ(mask_words[0], -32768);
    EXPECT_EQ(mask_words[2], -32766);

    const std::vector<std::byte> eos63_mn
        = make_canon_afinfo2_makernote_for_points(63U, true, 5U);
    const std::vector<std::byte> eos63_tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark IV",
                                                  eos63_mn);
    MetaStore eos63_store;
    std::array<ExifIfdRef, 8> eos63_ifds {};
    const ExifDecodeResult eos63_result
        = decode_exif_tiff(eos63_tiff, eos63_store, eos63_ifds, options);
    ASSERT_EQ(eos63_result.status, ExifDecodeStatus::Ok);
    eos63_store.finalize();
    for (uint32_t i = 0U; i < 4U; ++i) {
        const Entry* geometry = find_entry(eos63_store, "mk_canon_afinfo2_0",
                                           geometry_tags[i]);
        ASSERT_NE(geometry, nullptr);
        EXPECT_EQ(geometry->value.elem_type, MetaElementType::I16);
        EXPECT_EQ(geometry->value.count, 63U);
        for (uint32_t point = 0U; point < 63U; ++point) {
            int16_t actual = 0;
            ASSERT_TRUE(
                read_i16_array_element(eos63_store, *geometry, point, &actual));
            EXPECT_EQ(actual,
                      geometry_starts[i]
                          + geometry_steps[i] * static_cast<int32_t>(point));
        }
    }
    const Entry* eos63_focus    = find_entry(eos63_store, "mk_canon_afinfo2_0",
                                             0x000cU);
    const Entry* eos63_selected = find_entry(eos63_store, "mk_canon_afinfo2_0",
                                             0x000dU);
    ASSERT_NE(eos63_focus, nullptr);
    ASSERT_NE(eos63_selected, nullptr);
    EXPECT_EQ(eos63_focus->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(eos63_focus->value.count, 4U);
    EXPECT_EQ(eos63_selected->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(eos63_selected->value.count, 4U);
    ASSERT_TRUE(copy_i16_array(eos63_store, *eos63_focus, mask_words));
    for (uint32_t i = 0U; i < 4U; ++i) {
        EXPECT_EQ(mask_words[i], -32767 + static_cast<int32_t>(i));
    }
    ASSERT_TRUE(copy_i16_array(eos63_store, *eos63_selected, mask_words));
    for (uint32_t i = 0U; i < 4U; ++i) {
        EXPECT_EQ(mask_words[i], -16383 + static_cast<int32_t>(i));
    }
    EXPECT_EQ(find_entry(eos63_store, "mk_canon_afinfo2_0", 0x000eU), nullptr);
    EXPECT_EQ(find_entry(eos63_store, "mk_canon_afinfo2_0", 0x260eU), nullptr);

    const std::vector<std::byte> r5_mn
        = make_canon_afinfo2_makernote_for_points(1053U, true, 67U);
    const std::vector<std::byte> r5_tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS R5",
                                                  r5_mn);
    MetaStore r5_store;
    std::array<ExifIfdRef, 8> r5_ifds {};
    const ExifDecodeResult r5_result = decode_exif_tiff(r5_tiff, r5_store,
                                                        r5_ifds, options);
    ASSERT_EQ(r5_result.status, ExifDecodeStatus::Ok);
    r5_store.finalize();
    for (uint32_t i = 0U; i < 4U; ++i) {
        const Entry* geometry = find_entry(r5_store, "mk_canon_afinfo2_0",
                                           geometry_tags[i]);
        ASSERT_NE(geometry, nullptr);
        EXPECT_EQ(geometry->value.elem_type, MetaElementType::I16);
        EXPECT_EQ(geometry->value.count, 1053U);
        for (uint32_t point = 0U; point < 1053U; ++point) {
            int16_t actual = 0;
            ASSERT_TRUE(
                read_i16_array_element(r5_store, *geometry, point, &actual));
            const uint32_t pattern_index = point % 1000U;
            EXPECT_EQ(actual, geometry_starts[i]
                                  + geometry_steps[i]
                                        * static_cast<int32_t>(pattern_index));
        }
    }
    int16_t r5_width_last = 0;
    ASSERT_TRUE(read_i16_array_element(
        r5_store, *find_entry(r5_store, "mk_canon_afinfo2_0", 0x0008U), 1052U,
        &r5_width_last));
    EXPECT_EQ(r5_width_last, -152);
    const Entry* r5_focus = find_entry(r5_store, "mk_canon_afinfo2_0", 0x000cU);
    const Entry* r5_selected = find_entry(r5_store, "mk_canon_afinfo2_0",
                                          0x000dU);
    ASSERT_NE(r5_focus, nullptr);
    ASSERT_NE(r5_selected, nullptr);
    EXPECT_EQ(r5_focus->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(r5_focus->value.count, 66U);
    EXPECT_EQ(r5_selected->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(r5_selected->value.count, 66U);
    ASSERT_TRUE(copy_i16_array(r5_store, *r5_focus, mask_words));
    for (uint32_t i = 0U; i < 66U; ++i) {
        EXPECT_EQ(mask_words[i], -32767 + static_cast<int32_t>(i));
    }
    ASSERT_TRUE(copy_i16_array(r5_store, *r5_selected, mask_words));
    for (uint32_t i = 0U; i < 66U; ++i) {
        EXPECT_EQ(mask_words[i], -16383 + static_cast<int32_t>(i));
    }
    EXPECT_EQ(find_entry(r5_store, "mk_canon_afinfo2_0", 0x000eU), nullptr);

    const Entry* r5_parent = find_entry(r5_store, "mk_canon0", 0x0026U);
    ASSERT_NE(r5_parent, nullptr);
    EXPECT_EQ(r5_parent->value.kind, MetaValueKind::Array);
    EXPECT_EQ(r5_parent->value.elem_type, MetaElementType::U16);
    EXPECT_EQ(r5_parent->value.count, 4419U);
}

TEST(MakerNoteDecode, CanonAfInfo2TruncatedMaskDoesNotEmitPartialArray)
{
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_for_points(31U, true, 0U, 135U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark IV", mn);
    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote      = true;
    const ExifDecodeResult result = decode_exif_tiff(tiff, store, ifds,
                                                     options);
    EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
    store.finalize();

    const Entry* focus = find_entry(store, "mk_canon_afinfo2_0", 0x000cU);
    ASSERT_NE(focus, nullptr);
    EXPECT_EQ(focus->value.elem_type, MetaElementType::I16);
    EXPECT_EQ(focus->value.count, 2U);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x000dU), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x260dU), nullptr);

    MetaStore callback_store;
    const auto callback = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback.input.ok());
    EXPECT_FALSE(callback.complete());
    EXPECT_EQ(callback.maker_note_paths_skipped, 1U);
    EXPECT_EQ(callback.maker_note_path_tag, 0x0026U);
    callback_store.finalize();
    EXPECT_EQ(
        callback_store.find_all(exif_key("mk_canon_afinfo2_0", 0x000cU)).size(),
        1U);
    EXPECT_EQ(find_entry(callback_store, "mk_canon_afinfo2_0", 0x000dU),
              nullptr);
    EXPECT_EQ(find_entry(callback_store, "mk_canon_afinfo2_0", 0x260dU),
              nullptr);
}

TEST(MakerNoteDecode, CanonAfInfo2TreatsMultipleModelEvidenceAsUnknown)
{
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_for_points(31U, false, 1U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_duplicate_models_and_makernote(
            "Canon", "Canon EOS 5D Mark II", "Canon PowerShot G5", mn);
    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote      = true;
    const ExifDecodeResult result = decode_exif_tiff(tiff, store, ifds,
                                                     options);
    EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
    store.finalize();

    EXPECT_NE(find_entry(store, "mk_canon_afinfo2_0", 0x000cU), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x000dU), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x000eU), nullptr);
    EXPECT_EQ(find_entry(store, "mk_canon_afinfo2unknown_0", 0x000dU), nullptr);
}

TEST(MakerNoteDecode,
     CanonAfInfo2ConservativelySuppressesPrimaryWhenAfInfo3IsPresent)
{
    for (uint32_t afinfo3_first = 0U; afinfo3_first < 2U; ++afinfo3_first) {
        const std::vector<std::byte> mn
            = make_canon_afinfo2_makernote_with_afinfo3_entry(afinfo3_first
                                                              != 0U);
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("Canon",
                                                      "Canon PowerShot G5", mn);
        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote      = true;
        const ExifDecodeResult result = decode_exif_tiff(tiff, store, ifds,
                                                         options);
        ASSERT_EQ(result.status, ExifDecodeStatus::Ok);
        store.finalize();
        EXPECT_NE(find_entry(store, "mk_canon_afinfo2unknown_0", 0x000dU),
                  nullptr);
        EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x000eU), nullptr);
        EXPECT_EQ(find_entry(store, "mk_canon_afinfo2_0", 0x260eU), nullptr);
    }

    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_with_afinfo3_entry(false);
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon PowerShot G5",
                                                  mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 30U));
    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback.input.ok());
    EXPECT_TRUE(callback.complete());
    callback_store.finalize();
    EXPECT_NE(find_entry(callback_store, "mk_canon_afinfo2unknown_0", 0x000dU),
              nullptr);
    EXPECT_EQ(find_entry(callback_store, "mk_canon_afinfo2_0", 0x000eU),
              nullptr);
}

TEST(MakerNoteDecode, DecodesCanonAfInfo2FromScannedFallback)
{
    const std::vector<std::byte> mn
        = make_canon_afinfo2_makernote_with_bad_primary_offset();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon",
                                                  "Canon EOS 5D Mark II", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    ASSERT_GT(res.decode_work_bytes, 1U);
    options.limits.max_total_decode_work_bytes = res.decode_work_bytes - 1U;
    MetaStore capped;
    const auto limited = decode_exif_tiff(tiff, capped, ifds, options);
    EXPECT_EQ(limited.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_LE(limited.decode_work_bytes,
              options.limits.max_total_decode_work_bytes);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_afinfo2_0", 0x000d));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
    EXPECT_EQ(e.value.data.i64, 4);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("AFPointsSelected"));
}

TEST(MakerNoteDecode, MarksCanonMainTag0000AsFocalTypeForCamcorderCohort)
{
    const std::vector<std::byte> mn = make_canon_main_tag0000_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon DC410", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x0000));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind, EntryNameContextKind::CanonMain0000);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("Canon_0x0000"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("FocalType"));
}

TEST(MakerNoteDecode, MarksCanonMainTag0000AsAfInfoSizeForCinemaEosCohort)
{
    const std::vector<std::byte> mn = make_canon_main_tag0000_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS C300",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon0", 0x0000));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind, EntryNameContextKind::CanonMain0000);
    EXPECT_EQ(e.origin.name_context_variant, 2U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("Canon_0x0000"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("AFInfoSize"));
}

TEST(MakerNoteDecode, DecodesCanonColorData8AndColorCalibIntoDerivedIfds)
{
    const std::vector<std::byte> mn   = make_canon_colordata8_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colorcalib_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 100U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colordata8_0", 0x0043));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 6100U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, DecodesCanonColorData4ByCountAndEmbeddedColorCoefs)
{
    const std::vector<std::byte> mn
        = make_canon_colordata_counted_makernote(1338U, 7U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_colorcoefs_0", 0x0022));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 6207U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, DecodesCanonColorData7ByCountAndEmbeddedColorCalib)
{
    const std::vector<std::byte> mn
        = make_canon_colordata_counted_makernote(1312U, 10U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_colordata7_0", 0x003f));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 1710U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));

    const std::span<const EntryId> calib_ids = store.find_all(
        exif_key("mk_canon_colorcalib_0", 0x0038));
    ASSERT_EQ(calib_ids.size(), 1U);
    const Entry& calib = store.entry(calib_ids[0]);
    EXPECT_EQ(calib.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(calib.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(calib.value.data.u64, 410U);
    EXPECT_TRUE(any(calib.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, MarksCanonColorData4Tag00daAsPsinfoFor7DCompat)
{
    std::vector<std::byte> mn = make_canon_colordata_counted_makernote(1338U,
                                                                       7U);
    write_u16le_at(&mn, 18U + 0x00DAU * 2U, 447U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS 7D", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_colordata4_0", 0x00DA));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::CanonColorData4PSInfo);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view());
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("UserDef2PictureStyle"));
}

TEST(MakerNoteDecode, MarksCanonColorData7Psinfo2TailForCompatModels)
{
    std::vector<std::byte> mn = make_canon_colordata_counted_makernote(1312U,
                                                                       10U);
    write_u16le_at(&mn, 18U + 0x00E4U * 2U, 2800U);
    write_u16le_at(&mn, 18U + 0x00E8U * 2U, 2400U);
    write_u16le_at(&mn, 18U + 0x00ECU * 2U, 2047U);
    write_u16le_at(&mn, 18U + 0x00F0U * 2U, 0U);
    write_u16le_at(&mn, 18U + 0x00F2U * 2U, 0U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Canon", "Canon EOS Kiss X7i",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const struct {
        uint16_t tag;
        std::string_view compat;
        uint8_t variant;
    } kCases[] = {
        { 0x00E4U, "ColorToneUserDef3", 1U },
        { 0x00E8U, "FilterEffectUserDef3", 2U },
        { 0x00ECU, "ToningEffectUserDef3", 3U },
        { 0x00F0U, "UserDef1PictureStyle", 4U },
        { 0x00F2U, "UserDef2PictureStyle", 5U },
    };
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colordata7_0", kCases[i].tag));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::CanonColorData7PSInfo2);
        EXPECT_EQ(e.origin.name_context_variant, kCases[i].variant);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view());
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  kCases[i].compat);
    }
}

TEST(MakerNoteDecode, DecodesCanonColorData12For3778CountAndVersion65)
{
    const std::vector<std::byte> mn
        = make_canon_colordata_counted_makernote(3778U, 65U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_colordata12_0", 0x0073));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 2765U);
    EXPECT_TRUE(any(e.flags, EntryFlags::Derived));

    const std::span<const EntryId> calib_ids = store.find_all(
        exif_key("mk_canon_colorcalib_0", 0x0038));
    ASSERT_EQ(calib_ids.size(), 1U);
    const Entry& calib = store.entry(calib_ids[0]);
    EXPECT_EQ(calib.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(calib.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(calib.value.data.u64, 710U);
    EXPECT_TRUE(any(calib.flags, EntryFlags::Derived));
}

TEST(MakerNoteDecode, DecodesCanonUndefinedColorData5VersionMinus3)
{
    const std::vector<std::byte> mn
        = make_canon_colordata_undefined_makernote(5120U, 0xfffdU);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colordata5_0", 0x0569));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 16010U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colorcoefs_0", 0x0037));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 6303U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colorcalib2_0", 0x0037));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 703U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, DecodesCanonUndefinedColorData5VersionMinus4)
{
    const std::vector<std::byte> mn
        = make_canon_colordata_undefined_makernote(5120U, 0xfffcU);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colordata5_0", 0x0569));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 16010U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colorcoefs2_0", 0x0057));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 6404U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_colorcalib2_0", 0x0037));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 704U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, DecodesCanonFilterInfoBinaryDirectoryIntoDerivedIfd)
{
    const std::vector<std::byte> mn   = make_canon_filterinfo_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_filterinfo_0", 0x0402));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_filterinfo_0", 0x0403));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.count, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));

        const std::span<const std::byte> got = store.arena().span(
            e.value.data.span);
        ASSERT_GE(got.size(), 8U);
        uint32_t vals[2] = {};
        std::memcpy(vals, got.data(), sizeof(vals));
        EXPECT_EQ(vals[0], 300U);
        EXPECT_EQ(vals[1], 700U);
    }
}

TEST(MakerNoteDecode,
     DecodesCanonFilterInfoBinaryDirectoryIntoDerivedIfdWithBigEndianParent)
{
    const std::vector<std::byte> mn = make_canon_filterinfo_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_big_endian_parent("Canon", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_canon_filterinfo_0", 0x0402));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 2U);
}

TEST(MakerNoteDecode, DecodesCanonTimeInfoIntoDerivedIfd)
{
    const std::vector<std::byte> mn   = make_canon_timeinfo_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_timeinfo_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 540U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_timeinfo_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 1234U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_timeinfo_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode,
     DecodesCanonAfInfoAspectLightingAndAfConfigIntoDerivedIfds)
{
    const std::vector<std::byte> mn   = make_canon_extended_tables_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afinfo_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 6000U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_aspectinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 50U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_lightingopt_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 11U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_canon_afconfig_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I32);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), -2);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}


TEST(MakerNoteDecode, DecodesCasioType2MakerNoteQvcDirectory)
{
    const std::vector<std::byte> mn   = make_casio_type2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("CASIO",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_casio_type2_0", 0x0002));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Array);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.count, 2U);
}

TEST(MakerNoteDecode, DecodesCasioType2MakerNoteFr10VariantLeDirectory)
{
    const std::vector<std::byte> mn = make_casio_type2_makernote_fr10_variant();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("CASIO",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_casio_type2_0", 0x0002));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Array);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.count, 2U);
}

TEST(MakerNoteDecode, RandomAccessMatchesCasioType2LeDirectory)
{
    const std::vector<std::byte> mn = make_casio_type2_makernote_fr10_variant();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("CASIO",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_casio_type2_0", 0x0002));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(ids[0]).value.count, 2U);
}

TEST(MakerNoteDecode, RandomAccessPreservesCasioZeroCountVendorEntry)
{
    std::vector<std::byte> mn;
    append_bytes(&mn, "QVC");
    mn.push_back(std::byte { 0 });
    append_u32be(&mn, 1U);
    append_u16be(&mn, 0U);
    append_u16be(&mn, 0U);  // Casio vendor type with an empty payload.
    append_u32be(&mn, 0U);
    append_u32be(&mn, 0U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("CASIO",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_casio_type2_0", 0x0000));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(ids[0]).value.kind, MetaValueKind::Empty);
}

TEST(MakerNoteDecode, MarksCasioLegacyType2CompatNames)
{
    const std::vector<std::byte> mn   = make_casio_type2_legacy_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("CASIO",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::CasioType2Legacy);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("PreviewImageSize"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Quality"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::CasioType2Legacy);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("QualityMode"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x0008"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x0E00));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::CasioType2Legacy);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("PrintIM"));
    }
}

TEST(MakerNoteDecode, MarksCasioLegacyType2CompatNamesOnGenericRoute)
{
    const std::vector<std::byte> mn = make_casio_type2_legacy_ifd_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("CASIO", "QV-2100", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::CasioType2Legacy);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Quality"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x0008"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x0E00));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("PrintIM"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x001C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x001c"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x001D));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x001d"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x001A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x001a"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x001E));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x001e"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_type2_0", 0x2023));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Casio_0x2023"));
    }
}


TEST(MakerNoteDecode, DecodesCasioType2MakerNoteOutOfLineTiffRelativeOffsets)
{
    // Layout is deterministic based on make_test_tiff_with_makernote():
    // maker_note_off = 57 + strlen(make), maker_note_size = 8 + 12 = 20.
    const std::string_view make    = "CASIO";
    const uint32_t maker_note_off  = 57U + static_cast<uint32_t>(make.size());
    const uint32_t maker_note_size = 20U;
    const uint32_t payload_off     = maker_note_off + maker_note_size;

    std::vector<std::byte> mn = make_casio_type2_makernote_out_of_line(
        payload_off);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_EQ(tiff.size(), payload_off);

    const std::byte payload[6] = {
        std::byte { 0xAA }, std::byte { 0xBB }, std::byte { 0xCC },
        std::byte { 0xDD }, std::byte { 0xEE }, std::byte { 0xFF },
    };
    tiff.insert(tiff.end(), payload, payload + 6);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_casio_type2_0", 0x2000));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
    const std::span<const std::byte> got = store.arena().span(
        e.value.data.span);
    ASSERT_GE(got.size(), 6U);
    EXPECT_EQ(got[0], payload[0]);
    EXPECT_EQ(got[1], payload[1]);
    EXPECT_EQ(got[2], payload[2]);
    EXPECT_EQ(got[3], payload[3]);
    EXPECT_EQ(got[4], payload[4]);
    EXPECT_EQ(got[5], payload[5]);
}


TEST(MakerNoteDecode, DecodesCasioFaceInfo1IntoDerivedIfd)
{
    const std::string_view make    = "CASIO";
    const uint32_t maker_note_off  = 57U + static_cast<uint32_t>(make.size());
    const uint32_t maker_note_size = 20U;
    const uint32_t payload_off     = maker_note_off + maker_note_size;
    const uint32_t payload_bytes   = 32U;

    std::vector<std::byte> mn
        = make_casio_type2_makernote_faceinfo1(payload_off, payload_bytes);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_EQ(tiff.size(), payload_off);

    std::vector<std::byte> payload(payload_bytes, std::byte { 0 });
    // FaceInfo1: [0]=FacesDetected, [1..4]=big-endian frame size (640x480).
    payload[0] = std::byte { 1 };
    payload[1] = std::byte { 0x02 };
    payload[2] = std::byte { 0x80 };
    payload[3] = std::byte { 0x01 };
    payload[4] = std::byte { 0xE0 };
    tiff.insert(tiff.end(), payload.begin(), payload.end());

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_faceinfo1_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_faceinfo1_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
        const std::span<const std::byte> dim_bytes = store.arena().span(
            e.value.data.span);
        ASSERT_GE(dim_bytes.size(), 4U);
        uint16_t w = 0;
        uint16_t h = 0;
        std::memcpy(&w, dim_bytes.data() + 0, 2);
        std::memcpy(&h, dim_bytes.data() + 2, 2);
        EXPECT_EQ(w, 640U);
        EXPECT_EQ(h, 480U);
    }
}

TEST(MakerNoteDecode, DecodesCasioFaceInfo2IntoDerivedIfdForDciAlias)
{
    const std::string_view make    = "CASIO";
    const uint32_t maker_note_off  = 57U + static_cast<uint32_t>(make.size());
    const uint32_t maker_note_size = 20U;
    const uint32_t payload_off     = maker_note_off + maker_note_size;
    const uint32_t payload_bytes   = 0x54U;

    std::vector<std::byte> mn
        = make_casio_type2_makernote_faceinfo2(payload_off, payload_bytes);
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_EQ(tiff.size(), payload_off);

    std::vector<std::byte> payload(payload_bytes, std::byte { 0 });
    payload[0] = std::byte { 0x02 };
    payload[1] = std::byte { 0x01 };
    payload[2] = std::byte { 2 };

    write_u16le_at(&payload, 0x0004, 640U);
    write_u16le_at(&payload, 0x0006, 480U);
    payload[0x0008] = std::byte { 7 };

    write_u16le_at(&payload, 0x0018, 10U);
    write_u16le_at(&payload, 0x001A, 20U);
    write_u16le_at(&payload, 0x001C, 30U);
    write_u16le_at(&payload, 0x001E, 40U);

    write_u16le_at(&payload, 0x004C, 50U);
    write_u16le_at(&payload, 0x004E, 60U);
    write_u16le_at(&payload, 0x0050, 70U);
    write_u16le_at(&payload, 0x0052, 80U);

    tiff.insert(tiff.end(), payload.begin(), payload.end());

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_faceinfo2_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_faceinfo2_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
        const std::span<const std::byte> dim_bytes = store.arena().span(
            e.value.data.span);
        ASSERT_GE(dim_bytes.size(), 4U);
        uint16_t w = 0;
        uint16_t h = 0;
        std::memcpy(&w, dim_bytes.data() + 0, 2);
        std::memcpy(&h, dim_bytes.data() + 2, 2);
        EXPECT_EQ(w, 640U);
        EXPECT_EQ(h, 480U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_faceinfo2_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 7U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_casio_faceinfo2_0", 0x0018));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}


TEST(MakerNoteDecode, DecodesMultipleCasioFaceInfoBlocksAcrossStoreGrowth)
{
    const std::string_view make = "CASIO";
    const uint32_t payload_off = 57U + static_cast<uint32_t>(make.size()) + 32U;
    const uint32_t payload_bytes = 0x54U;
    std::vector<std::byte> mn;
    append_bytes(&mn, "DCI");
    mn.push_back(std::byte { 0 });
    append_u32be(&mn, 2);
    for (uint32_t i = 0; i < 2; ++i) {
        append_u16be(&mn, 0x2089);
        append_u16be(&mn, 7);
        append_u32be(&mn, payload_bytes);
        append_u32be(&mn, payload_off + i * payload_bytes);
    }
    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    ASSERT_EQ(tiff.size(), payload_off);
    for (uint32_t i = 0; i < 2; ++i) {
        std::vector<std::byte> payload(payload_bytes, std::byte { 0 });
        payload[0] = std::byte { 0x02 };
        payload[1] = std::byte { 0x01 };
        payload[2] = static_cast<std::byte>(i + 1U);
        write_u16le_at(&payload, 0x0004, 640U);
        write_u16le_at(&payload, 0x0006, 480U);
        payload[0x0008] = static_cast<std::byte>(7U + i);
        for (uint32_t face = 0; face <= i; ++face) {
            for (uint32_t k = 0; k < 4; ++k) {
                write_u16le_at(&payload, 0x0018U + face * 0x34U + k * 2U,
                               static_cast<uint16_t>(100U * i + 10U * face + k));
            }
        }
        tiff.insert(tiff.end(), payload.begin(), payload.end());
    }

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote = true;
    ASSERT_EQ(decode_exif_tiff(tiff, store, ifds, options).status,
              ExifDecodeStatus::Ok);
    store.finalize();
    static constexpr std::string_view tables[] = { "mk_casio_faceinfo2_0",
                                                   "mk_casio_faceinfo2_1" };
    for (uint32_t i = 0; i < 2; ++i) {
        const std::span<const EntryId> counts = store.find_all(
            exif_key(tables[i], 0x0002));
        ASSERT_EQ(counts.size(), 1U);
        EXPECT_EQ(store.entry(counts[0]).value.data.u64, i + 1U);
        const std::span<const EntryId> values = store.find_all(
            exif_key(tables[i], 0x0008));
        ASSERT_EQ(values.size(), 1U);
        EXPECT_EQ(store.entry(values[0]).value.data.u64, 7U + i);
        for (uint32_t face = 0; face <= i; ++face) {
            const std::span<const EntryId> positions = store.find_all(
                exif_key(tables[i],
                         static_cast<uint16_t>(0x0018U + face * 0x34U)));
            ASSERT_EQ(positions.size(), 1U);
            const Entry& e = store.entry(positions[0]);
            ASSERT_EQ(e.value.kind, MetaValueKind::Array);
            ASSERT_EQ(e.value.elem_type, MetaElementType::U16);
            ASSERT_EQ(e.value.count, 4U);
            const std::span<const std::byte> raw = store.arena().span(
                e.value.data.span);
            ASSERT_EQ(raw.size(), 8U);
            uint16_t actual[4];
            std::memcpy(actual, raw.data(), sizeof(actual));
            for (uint32_t k = 0; k < 4; ++k) {
                EXPECT_EQ(actual[k], 100U * i + 10U * face + k);
            }
        }
    }
}


TEST(MakerNoteDecode, DecodesCasioQvciApp1Block)
{
    // Minimal JPEG with a single APP1 "QVCI" segment and EOI.
    std::vector<std::byte> jpg;
    jpg.push_back(std::byte { 0xFF });
    jpg.push_back(std::byte { 0xD8 });  // SOI
    jpg.push_back(std::byte { 0xFF });
    jpg.push_back(std::byte { 0xE1 });  // APP1

    std::vector<std::byte> payload(0x90, std::byte { 0 });
    payload[0]    = std::byte { 'Q' };
    payload[1]    = std::byte { 'V' };
    payload[2]    = std::byte { 'C' };
    payload[3]    = std::byte { 'I' };
    payload[0x2c] = std::byte { 3 };  // CasioQuality
    // DateTimeOriginal at 0x4d, "YYYY.MM.DD.HH.MM.SS" (20 bytes).
    const char dt[20] = "2025.01.02.03.04.05";
    std::memcpy(payload.data() + 0x4d, dt, 20);
    const char model[7] = "QV7000";
    std::memcpy(payload.data() + 0x62, model, 6);

    const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2U);
    append_u16be(&jpg, seg_len);
    jpg.insert(jpg.end(), payload.begin(), payload.end());
    jpg.push_back(std::byte { 0xFF });
    jpg.push_back(std::byte { 0xD9 });  // EOI

    MetaStore store;
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::array<std::byte, 1024> scratch {};
    std::array<uint32_t, 64> scratch_idx {};

    ExifDecodeOptions exif_options;
    exif_options.decode_makernote = true;
    PayloadOptions payload_options;
    const SimpleMetaResult res
        = simple_meta_read(std::span<const std::byte>(jpg.data(), jpg.size()),
                           store, blocks, ifds, scratch, scratch_idx,
                           exif_options, payload_options);
    EXPECT_EQ(res.scan.status, ScanStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_casio_qvci_0", 0x002c));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
    EXPECT_EQ(e.value.data.u64, 3U);
}


TEST(MakerNoteDecode, DecodesFujiMakerNoteWithSignatureAndOffset)
{
    const std::vector<std::byte> mn   = make_fuji_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_fuji0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 0x42U);
}

TEST(MakerNoteDecode, NamesFujiMakerNoteTag1200LikeExifTool)
{
    const std::vector<std::byte> mn   = make_fuji_makernote_tag_1200();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_fuji0", 0x1200));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("FujiFilm_0x1200"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("FujiFilm_0x1200"));
}

TEST(MakerNoteDecode, DecodesFujiMakerNoteWithMultipleValueKinds)
{
    const std::vector<std::byte> mn   = make_fuji_makernote_extended();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view got(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(got, "0130");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", 0x1000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", 0x1023));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        ASSERT_EQ(raw.size(), 6U);
        uint16_t v0 = 0;
        uint16_t v1 = 0;
        uint16_t v2 = 0;
        ASSERT_TRUE(read_u16le_at(raw, 0U, &v0));
        ASSERT_TRUE(read_u16le_at(raw, 2U, &v1));
        ASSERT_TRUE(read_u16le_at(raw, 4U, &v2));
        EXPECT_EQ(v0, 100U);
        EXPECT_EQ(v1, 200U);
        EXPECT_EQ(v2, 300U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", 0x1438));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 321U);
    }
}

TEST(MakerNoteDecode, RandomAccessCallbackMatchesFujiMakerNoteValues)
{
    const std::vector<std::byte> mn = make_fuji_makernote_extended();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_trailing_exif_tag("FUJIFILM", mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_fuji0", 0x1023));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& entry = callback_store.entry(ids[0]);
    EXPECT_EQ(entry.value.kind, MetaValueKind::Array);
    EXPECT_EQ(entry.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(entry.value.count, 3U);

    const std::span<const EntryId> color_ids = callback_store.find_all(
        exif_key("exififd", 0xA001));
    ASSERT_EQ(color_ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(color_ids[0]).value.data.u64, 1U);
}

TEST(MakerNoteDecode, MarksFujifilm1304PlaceholderForFujifilmMake)
{
    const std::vector<std::byte> mn = make_fuji_ge2_makernote_extended();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("FUJIFILM", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_fuji0", 0x1304));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::FujifilmMain1304);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("GEImageSize"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("FujiFilm_0x1304"));
}

TEST(MakerNoteDecode, LeavesFujifilm1304CanonicalForGeneralImagingMake)
{
    const std::vector<std::byte> mn = make_fuji_ge2_makernote_extended();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("GENERAL IMAGING", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_fuji0", 0x1304));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("GEImageSize"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("GEImageSize"));
}

TEST(MakerNoteDecode, MarksFujifilmCompatPlaceholdersForOpaqueMainTags)
{
    const std::vector<std::byte> mn = make_fuji_makernote_placeholder_fields();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("FUJIFILM", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    const struct {
        uint16_t tag;
        std::string_view canonical;
        std::string_view compat;
    } checks[] = {
        { 0x1051U, "CropFlag", "FujiFilm_0x1051" },
        { 0x1150U, "CompositeImageMode", "FujiFilm_0x1150" },
        { 0x1151U, "CompositeImageCount1", "FujiFilm_0x1151" },
        { 0x1152U, "CompositeImageCount2", "FujiFilm_0x1152" },
        { 0x144AU, "WBRed", "FujiFilm_0x144a" },
    };
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", checks[i].tag));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::FujifilmMain1304);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  checks[i].canonical);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  checks[i].compat);
    }
}

TEST(MakerNoteDecode, DecodesFujiGeType2MakerNote)
{
    const std::vector<std::byte> mn   = make_fuji_ge2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_fuji0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 0x42U);
}

TEST(MakerNoteDecode, DecodesFujiGeType2MakerNoteWithMultipleTags)
{
    const std::vector<std::byte> mn   = make_fuji_ge2_makernote_extended();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 0x42U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_fuji0", 0x1304));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x11223344U);
    }
}

TEST(MakerNoteDecode, RandomAccessCallbackMatchesFujiGeType2Layout)
{
    const std::vector<std::byte> mn = make_fuji_ge2_makernote_extended();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("GENERAL IMAGING", mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_fuji0", 0x1304));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& entry = callback_store.entry(ids[0]);
    EXPECT_EQ(entry.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(entry.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(entry.value.data.u64, 0x11223344U);
}

TEST(MakerNoteDecode, KodakLegacyCameraInfoPrefersCompleteRecordedRoot)
{
    std::vector<std::byte> note;
    append_u16le(&note, 3U);
    append_classic_ifd_entry_le(&note, 0xff00U, 4U, 1U, 0U);
    append_classic_ifd_entry_le(&note, 0x0f00U, 7U, 8U, 0U);
    append_classic_ifd_entry_le(&note, 0x0f03U, 1U, 1U, 0U);
    append_u32le(&note, 0U);
    auto tiff = make_test_tiff_with_makernote_and_model(
        "EASTMAN KODAK COMPANY", "KODAK P880 ZOOM DIGITAL CAMERA", note);
    const size_t root     = tiff.size() - note.size();
    const size_t external = tiff.size();
    tiff.insert(tiff.end(), 8U, std::byte { 0x5a });
    const size_t child = tiff.size();
    append_u16le(&tiff, 4U);
    for (uint16_t i = 0U; i < 4U; ++i) {
        append_classic_ifd_entry_le(&tiff, static_cast<uint16_t>(0xf900U + i),
                                    3U, 1U, 1234U + i);
    }
    append_u32le(&tiff, 0U);
    write_u32le_at(&tiff, root + 10U, static_cast<uint32_t>(child));
    write_u32le_at(&tiff, root + 22U, static_cast<uint32_t>(external));
    // Nearby directories can be larger, but must not replace this exact
    // complete CameraInfo pointer. Keep the decoy on the same byte parity.
    append_u16le(&tiff, 8U);
    for (uint16_t i = 0U; i < 8U; ++i) {
        append_classic_ifd_entry_le(&tiff, static_cast<uint16_t>(0xfa00U + i),
                                    3U, 1U, 9000U + i);
    }
    append_u32le(&tiff, 0U);
    for (bool callback : { false, true }) {
        MetaStore store;
        ExifDecodeOptions options;
        options.decode_makernote = true;
        const auto result        = callback
                                       ? decode_makernote_callback(tiff, store).decode
                                       : decode_exif_tiff(tiff, store, {}, options);
        EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
        store.finalize();
        const auto ids = store.find_all(
            exif_key("mk_kodak_camerainfo_0", 0xf900U));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 1234U);
        EXPECT_TRUE(store.find_all(exif_key("mk_kodak_camerainfo_0", 0xfa00U))
                        .empty());
        const auto payload = store.find_all(
            exif_key("mk_kodak_type8_0", 0x0f00U));
        ASSERT_EQ(payload.size(), 1U);
        const Entry& opaque = store.entry(payload[0]);
        EXPECT_EQ(opaque.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(opaque.value.count, 8U);
        const auto preserved = store.arena().span(opaque.value.data.span);
        ASSERT_EQ(preserved.size(), 8U);
        for (std::byte byte : preserved)
            EXPECT_EQ(byte, std::byte { 0x5a });
    }
}

TEST(MakerNoteDecode, KodakPrivateIfdProcessingKeepsNativeWhiteBalanceWords)
{
    for (bool le : { true, false }) {
        std::vector<std::byte> tiff;
        append_bytes(&tiff, le ? "II" : "MM");
        if (le) {
            append_u16le(&tiff, 42U);
            append_u32le(&tiff, 8U);
            append_u16le(&tiff, 1U); append_u16le(&tiff, 0x8290U);
            append_u16le(&tiff, 4U); append_u32le(&tiff, 1U);
            append_u32le(&tiff, 26U); append_u32le(&tiff, 0U);
            append_u16le(&tiff, 1U); append_u16le(&tiff, 0x03fdU);
            append_u16le(&tiff, 7U); append_u32le(&tiff, 72U);
            append_u32le(&tiff, 44U); append_u32le(&tiff, 0U);
        } else {
            append_u16be(&tiff, 42U); append_u32be(&tiff, 8U);
            append_u16be(&tiff, 1U); append_u16be(&tiff, 0x8290U);
            append_u16be(&tiff, 4U); append_u32be(&tiff, 1U);
            append_u32be(&tiff, 26U); append_u32be(&tiff, 0U);
            append_u16be(&tiff, 1U); append_u16be(&tiff, 0x03fdU);
            append_u16be(&tiff, 7U); append_u32be(&tiff, 72U);
            append_u32be(&tiff, 44U); append_u32be(&tiff, 0U);
        }
        tiff.resize(44U + 40U);
        for (const auto word : std::array<uint16_t, 3> { 0x0102U, 0x0304U, 0x0506U }) {
            if (le) append_u16le(&tiff, word); else append_u16be(&tiff, word);
        }
        tiff.resize(44U + 72U);
        MetaStore span_store;
        ExifDecodeOptions options;
        options.decode_makernote = true;
        const auto span_result = decode_exif_tiff(tiff, span_store, {}, options);
        ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);
        MetaStore callback_store;
        const auto callback_result = decode_makernote_callback(tiff, callback_store);
        ASSERT_TRUE(callback_result.complete());
        EXPECT_EQ(callback_result.decode.entries_decoded, span_result.entries_decoded);
        for (MetaStore* store : { &span_store, &callback_store }) {
            store->finalize();
            const auto ids = store->find_all(exif_key("mk_kodak_processing_0", 0x0014U));
            ASSERT_EQ(ids.size(), 1U);
            const Entry& entry = store->entry(ids[0]);
            EXPECT_EQ(entry.value.elem_type, MetaElementType::U16);
            EXPECT_EQ(entry.value.count, 3U);
            const auto raw = store->arena().span(entry.value.data.span);
            ASSERT_EQ(raw.size(), 6U);
            std::array<uint16_t, 3> words {};
            std::memcpy(words.data(), raw.data(), raw.size());
            EXPECT_EQ(words[0], 0x0102U); EXPECT_EQ(words[1], 0x0304U); EXPECT_EQ(words[2], 0x0506U);
        }
        MetaStore disabled_store;
        options.decode_makernote = false;
        EXPECT_EQ(decode_exif_tiff(tiff, disabled_store, {}, options).entries_decoded, 1U);
    }
}

TEST(MakerNoteDecode, PentaxAndSamsungDngPrivateOffsetsUseTheWholeBlock)
{
    for (bool samsung : { false, true }) {
        for (bool le : { true, false }) {
            std::vector<std::byte> block;
            append_bytes(&block, samsung ? "SAMSUNG" : "PENTAX ");
            block.push_back(std::byte { 0 });
            append_bytes(&block, le ? "II" : "MM");
            if (le) {
                append_u16le(&block, 2U); append_u16le(&block, 0x0008U);
                append_u16le(&block, 4U); append_u32le(&block, 2U);
                append_u32le(&block, 40U);
                append_u16le(&block, 0x03ffU); append_u16le(&block, 7U);
                append_u32le(&block, 8192U); append_u32le(&block, 48U);
                append_u32le(&block, 0U);
                append_u32le(&block, 0x01020304U); append_u32le(&block, 0x05060708U);
            } else {
                append_u16be(&block, 2U); append_u16be(&block, 0x0008U);
                append_u16be(&block, 4U); append_u32be(&block, 2U);
                append_u32be(&block, 40U);
                append_u16be(&block, 0x03ffU); append_u16be(&block, 7U);
                append_u32be(&block, 8192U); append_u32be(&block, 48U);
                append_u32be(&block, 0U);
                append_u32be(&block, 0x01020304U); append_u32be(&block, 0x05060708U);
            }
            block.resize(48U + 8192U);
            std::vector<std::byte> tiff;
            append_bytes(&tiff, "II"); append_u16le(&tiff, 42U); append_u32le(&tiff, 8U);
            append_u16le(&tiff, 1U); append_u16le(&tiff, 0xc634U);
            append_u16le(&tiff, 1U); append_u32le(&tiff, static_cast<uint32_t>(block.size()));
            append_u32le(&tiff, 26U); append_u32le(&tiff, 0U);
            tiff.insert(tiff.end(), block.begin(), block.end());
            MetaStore span_store;
            ExifDecodeOptions options; options.decode_makernote = true;
            const auto span_result = decode_exif_tiff(tiff, span_store, {}, options);
            ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);
            MetaStore callback_store;
            const auto callback_result = decode_makernote_callback(tiff, callback_store, {}, 16384U);
            ASSERT_TRUE(callback_result.complete());
            EXPECT_EQ(callback_result.decode.entries_decoded, span_result.entries_decoded);
            for (MetaStore* store : { &span_store, &callback_store }) {
                store->finalize();
                const auto ids = store->find_all(exif_key("mk_pentax0", 0x0008U));
                ASSERT_EQ(ids.size(), 1U);
                const Entry& entry = store->entry(ids[0]);
                const auto raw = store->arena().span(entry.value.data.span);
                ASSERT_EQ(raw.size(), 8U);
                std::array<uint32_t, 2> words {};
                std::memcpy(words.data(), raw.data(), raw.size());
                EXPECT_EQ(words[0], 0x01020304U); EXPECT_EQ(words[1], 0x05060708U);
                EXPECT_TRUE(store->find_all(exif_key("mk_pentax_tempinfo_0", 0x000cU)).empty());
                const auto unknown = store->find_all(exif_key("mk_pentax0", 0x03ffU));
                ASSERT_EQ(unknown.size(), 1U);
                EXPECT_EQ(store->entry(unknown[0]).value.count, 8192U);
            }
        }
    }
}

TEST(MakerNoteDecode, DecodesKodakKdkMakerNote)
{
    const std::vector<std::byte> mn   = make_kodak_kdk_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("KODAK",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_kodak0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "CX6330");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_kodak0", 0x000c));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 800U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_kodak0", 0x0014));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "03:04:05.06");
    }
}


TEST(MakerNoteDecode, RandomAccessCallbackMatchesKodakKdkMakerNote)
{
    const std::vector<std::byte> mn   = make_kodak_kdk_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("KODAK",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_kodak0", 0x000c));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(ids[0]).value.data.u64, 800U);
}


TEST(MakerNoteDecode, RandomAccessKodakFallbackSurvivesPoisonedWindowRefills)
{
    const std::vector<std::byte> mn
        = make_kodak_tiff_header_fallback_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("KODAK",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, {}, options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback_with_poisoned_scratch(
            tiff, callback_store, 256U, 16U, 16U);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_GT(callback_result.input.requests_issued, 1U);
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    span_store.finalize();
    callback_store.finalize();
    const std::span<const EntryId> span_ids = span_store.find_all(
        exif_key("mk_kodak_type8_0", 0x0104U));
    const std::span<const EntryId> callback_ids = callback_store.find_all(
        exif_key("mk_kodak_type8_0", 0x0104U));
    ASSERT_EQ(span_ids.size(), 1U);
    ASSERT_EQ(callback_ids.size(), 1U);
    const Entry& span_entry = span_store.entry(span_ids[0]);
    const Entry& callback_entry = callback_store.entry(callback_ids[0]);
    EXPECT_EQ(span_entry.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(callback_entry.value.kind, span_entry.value.kind);
    EXPECT_EQ(callback_entry.value.elem_type, span_entry.value.elem_type);
    EXPECT_EQ(callback_entry.value.data.u64, 9U);
    EXPECT_EQ(callback_entry.value.data.u64, span_entry.value.data.u64);
}


TEST(MakerNoteDecode, RandomAccessDecodesKodakOuterTiffValue)
{
    std::vector<std::byte> mn;
    append_u16le(&mn, 4U);
    append_classic_ifd_entry_le(&mn, 0x0104U, 3U, 1U, 9U);
    append_classic_ifd_entry_le(&mn, 0x0200U, 3U, 1U, 1U);
    append_classic_ifd_entry_le(&mn, 0x0203U, 3U, 1U, 2U);
    append_classic_ifd_entry_le(&mn, 0x0F02U, 3U, 4U, 0U);
    append_u32le(&mn, 0U);

    std::vector<std::byte> tiff = make_test_tiff_with_makernote_and_model(
        "KODAK", "KODAK P712 ZOOM DIGITAL CAMERA", mn);
    const size_t maker_note_off = tiff.size() - mn.size();
    const uint32_t value_off    = static_cast<uint32_t>(tiff.size());
    append_u16le(&tiff, 11U);
    append_u16le(&tiff, 22U);
    append_u16le(&tiff, 33U);
    append_u16le(&tiff, 44U);
    write_u32le_at(&tiff, maker_note_off + 2U + 3U * 12U + 8U, value_off);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    // The outer camera directory has three entries. Only the nested
    // Kodak directory reaches four, so this exercises its own limit.
    options.limits.max_entries_per_ifd = 3U;
    MetaStore capped;
    const auto limited = decode_exif_tiff(tiff, capped, {}, options);
    EXPECT_EQ(limited.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(limited.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
    std::array<std::byte, 256U> read_buffer {};
    std::array<std::byte, 256U> value_buffer {};
    ExifRandomAccessScratch scratch;
    scratch.read_window = read_buffer;
    scratch.value       = value_buffer;
    MetaStore capped_source;
    const auto source_limit = decode_exif_tiff_random_access(
        make_random_access_source_range(make_memory_random_access_source(tiff)),
        capped_source, {}, scratch, options);
    EXPECT_EQ(source_limit.decode.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(source_limit.decode.limit_reason,
              ExifLimitReason::MaxEntriesPerIfd);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_kodak_type8_0", 0x0F02U));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(ids[0]).value.kind, MetaValueKind::Array);
    EXPECT_EQ(callback_store.entry(ids[0]).value.elem_type,
              MetaElementType::U16);
    EXPECT_EQ(callback_store.entry(ids[0]).value.count, 4U);
}


TEST(MakerNoteDecode, KodakMarkedChildRequiresPackedLocalValues)
{
    // Only the last half of the last rational lies outside 0x927C.
    for (const bool local : { false, true }) {
        SCOPED_TRACE(local);
        std::vector<std::byte> mn;
        append_u16le(&mn, 4U);
        append_classic_ifd_entry_le(&mn, 0x0104U, 3U, 1U, 9U);
        append_classic_ifd_entry_le(&mn, 0x0200U, 3U, 1U, 1U);
        append_classic_ifd_entry_le(&mn, 0x0203U, 3U, 1U, 2U);
        append_classic_ifd_entry_le(&mn, 0xFC04U, 4U, 1U, 0U);
        append_u32le(&mn, 0U);
        const auto relative = static_cast<uint32_t>(mn.size());
        append_bytes(&mn, "II");
        append_u16le(&mn, 3U);
        for (uint16_t tag = 1U; tag <= 3U; ++tag)
            append_classic_ifd_entry_le(&mn, tag, 5U, 1U, 0U);
        for (uint32_t i = 0; i < 3U; ++i) {
            append_u32le(&mn, i + 1U);
            if (i != 2U)
                append_u32le(&mn, 125U);
        }

        auto tiff = make_test_tiff_with_makernote_and_model(
            "KODAK", "KODAK P712 ZOOM DIGITAL CAMERA", mn);
        const auto root      = static_cast<uint32_t>(tiff.size() - mn.size());
        const uint32_t child = root + relative;
        write_u32le_at(&tiff, root + 46U, child);
        for (uint32_t i = 0; i < 3U; ++i) {
            const uint32_t raw = (local ? 0U : child) + 40U + i * 8U;
            write_u32le_at(&tiff, child + 12U + i * 12U, raw);
        }
        append_u32le(&tiff, 250U);
        const size_t end = tiff.size();
        append_bytes(&tiff, "unrelated suffix");
        for (const bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            MetaStore store;
            ExifDecodeOptions options;
            options.decode_makernote = true;
            if (callback) {
                const auto result
                    = decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                      store);
                ASSERT_TRUE(result.complete());
                ASSERT_EQ(result.decode.status, ExifDecodeStatus::Ok);
            } else {
                ASSERT_EQ(decode_exif_tiff(tiff, store, {}, options).status,
                          ExifDecodeStatus::Ok);
            }
            store.finalize();
            const Entry* first = find_entry(store, "mk_kodak_subifd4_0", 1U);
            ASSERT_NE(first, nullptr);
            EXPECT_EQ(first->maker_note_record, child + 4U);
            EXPECT_EQ(first->origin.maker_note_offset, child + 40U);
            const auto key = exif_key("mk_kodak_subifd4_0", 3U);
            const auto ids = store.find_all(key);
            ASSERT_EQ(ids.size(), 1U);
            const Entry& last = store.entry(ids.front());
            EXPECT_EQ(last.maker_note_record, child + 28U);
            EXPECT_EQ(last.origin.maker_note_offset, child + 56U);
            EXPECT_EQ(last.value.data.ur.denom, 250U);

            PrepareTransferRequest request;
            request.include_xmp_app1   = false;
            request.include_iptc_app13 = false;
            request.include_icc_app2   = false;
            PreparedTransferBundle bundle;
            const auto prepared = prepare_metadata_for_target(store, request,
                                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
            ASSERT_EQ(bundle.blocks.size(), 1U);
            const auto payload
                = std::span(bundle.blocks.front().payload).subspan(6U);
            ASSERT_EQ(payload.size(), end);
            EXPECT_TRUE(std::equal(payload.begin() + root, payload.end(),
                                   tiff.begin() + root));
            MetaStore reread;
            ASSERT_EQ(decode_exif_tiff(payload, reread, {}, options).status,
                      ExifDecodeStatus::Ok);
            reread.finalize();
            const auto again = reread.find_all(key);
            ASSERT_EQ(again.size(), 1U);
            EXPECT_EQ(reread.entry(again.front()).value.data.ur.denom, 250U);
        }
    }
}


TEST(MakerNoteDecode, RandomAccessKodakNearbyIfdRejectsInvalidTypeDecoy)
{
    std::vector<std::byte> mn;
    append_u16le(&mn, 4U);
    append_classic_ifd_entry_le(&mn, 0x0104U, 3U, 1U, 9U);
    append_classic_ifd_entry_le(&mn, 0x0200U, 3U, 1U, 1U);
    append_classic_ifd_entry_le(&mn, 0x0203U, 3U, 1U, 2U);
    append_classic_ifd_entry_le(&mn, 0xFF00U, 4U, 1U, 0U);
    append_u32le(&mn, 0U);

    std::vector<std::byte> tiff = make_test_tiff_with_makernote_and_model(
        "KODAK", "KODAK P850 ZOOM DIGITAL CAMERA", mn);
    const size_t maker_note_off = tiff.size() - mn.size();
    while (tiff.size() < 4096U) {
        tiff.push_back(std::byte { 0U });
    }

    append_u16le(&tiff, 10U);
    for (uint16_t i = 0U; i < 10U; ++i) {
        append_classic_ifd_entry_le(&tiff, static_cast<uint16_t>(0x7000U + i),
                                    0U, 0U, 0U);
    }
    append_u32le(&tiff, 0U);

    const uint32_t camera_ifd_off = static_cast<uint32_t>(tiff.size());
    append_u16le(&tiff, 6U);
    for (uint16_t i = 0U; i < 6U; ++i) {
        append_classic_ifd_entry_le(&tiff, static_cast<uint16_t>(0x0200U + i),
                                    3U, 1U, static_cast<uint32_t>(10U + i));
    }
    append_u32le(&tiff, 0U);
    write_u32le_at(&tiff, maker_note_off + 2U + 3U * 12U + 8U, camera_ifd_off);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_kodak_camerainfo_0", 0x0205U));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(ids[0]).value.data.u64, 15U);
}


TEST(MakerNoteDecode, RandomAccessKodakOuterValueReportsScratchRequirement)
{
    static constexpr uint32_t kPayloadBytes = 5000U;
    std::vector<std::byte> mn;
    append_u16le(&mn, 4U);
    append_classic_ifd_entry_le(&mn, 0x0104U, 3U, 1U, 9U);
    append_classic_ifd_entry_le(&mn, 0x0200U, 3U, 1U, 1U);
    append_classic_ifd_entry_le(&mn, 0x0203U, 3U, 1U, 2U);
    append_classic_ifd_entry_le(&mn, 0x0F02U, 7U, kPayloadBytes, 0U);
    append_u32le(&mn, 0U);

    std::vector<std::byte> tiff = make_test_tiff_with_makernote_and_model(
        "KODAK", "KODAK P880 ZOOM DIGITAL CAMERA", mn);
    const size_t maker_note_off = tiff.size() - mn.size();
    const uint32_t value_off    = static_cast<uint32_t>(tiff.size());
    tiff.insert(tiff.end(), kPayloadBytes, std::byte { 0x5AU });
    write_u32le_at(&tiff, maker_note_off + 2U + 3U * 12U + 8U, value_off);

    const uint64_t required_scratch
        = static_cast<uint64_t>(mn.size()) + kPayloadBytes;
    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.input.ok());
    EXPECT_EQ(result.value_scratch_needed, required_scratch);
    EXPECT_EQ(result.nested_payloads_skipped, 0U);
    EXPECT_FALSE(result.complete());

    MetaStore retry_store;
    const ExifRandomAccessDecodeResult retry
        = decode_makernote_callback(tiff, retry_store, {},
                                    static_cast<size_t>(required_scratch));
    EXPECT_TRUE(retry.complete());
    EXPECT_EQ(retry.value_scratch_needed, 0U);
}


TEST(MakerNoteDecode, DecodesKodakType2MakerNoteIntoTypedTable)
{
    const std::vector<std::byte> mn   = make_kodak_type2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("KODAK",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_kodak_type2_0", 0x0028));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("KodakModel"));
}


TEST(MakerNoteDecode, DecodesKodakSerialOnlyMakerNoteIntoType7Table)
{
    std::vector<std::byte> mn;
    append_bytes(&mn, "C33000641478");
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("KODAK",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_kodak_type7_0", 0x0000));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("SerialNumber"));
}


TEST(MakerNoteDecode, DecodesKodakType5MakerNoteIntoTypedTable)
{
    const std::vector<std::byte> mn = make_kodak_type5_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("KODAK", "CX4200", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_kodak_type5_0", 0x0014));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ExposureTime"));
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 33333U);
}


TEST(MakerNoteDecode, KeepsKodakAbsoluteLegacyPCohortInType8Table)
{
    static constexpr const char* kModels[] = {
        "KODAK P712 ZOOM DIGITAL CAMERA",
        "KODAK P850 ZOOM DIGITAL CAMERA",
        "KODAK P880 ZOOM DIGITAL CAMERA",
    };

    for (const char* model : kModels) {
        const std::vector<std::byte> mn = make_kodak_absolute_ifd_makernote();
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("KODAK", model, mn);

        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote   = true;
        const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds,
                                                      options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok) << model;

        store.finalize();
        const std::span<const EntryId> type8_ids = store.find_all(
            exif_key("mk_kodak_type8_0", 0x0200));
        ASSERT_EQ(type8_ids.size(), 1U) << model;
        EXPECT_EQ(store.entry(type8_ids[0]).value.data.u64, 1U) << model;
    }
}


TEST(MakerNoteDecode, KeepsKodakAbsolutePixproModelsInType8Table)
{
    const std::vector<std::byte> mn = make_kodak_absolute_ifd_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("KODAK", "PIXPRO AZ251", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> type8_ids = store.find_all(
        exif_key("mk_kodak_type8_0", 0x0200));
    ASSERT_EQ(type8_ids.size(), 1U);
    EXPECT_EQ(store.entry(type8_ids[0]).value.data.u64, 1U);

    const std::span<const EntryId> camerainfo_ids = store.find_all(
        exif_key("mk_kodak_camerainfo_0", 0x0200));
    EXPECT_TRUE(camerainfo_ids.empty());
}


TEST(MakerNoteDecode, RoutesKodakAbsolutePixproType11CohortIntoType11Table)
{
    static constexpr const char* kModels[] = {
        "PIXPRO 4KVR360",
        "KODAK PIXPRO SL10",
        "KODAK PIXPRO SP360",
    };

    for (const char* model : kModels) {
        const std::vector<std::byte> mn = make_kodak_absolute_ifd_makernote();
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("KODAK", model, mn);

        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote   = true;
        const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds,
                                                      options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok) << model;

        store.finalize();
        const std::span<const EntryId> type11_ids = store.find_all(
            exif_key("mk_kodak_type11_0", 0x0200));
        ASSERT_EQ(type11_ids.size(), 1U) << model;
        EXPECT_EQ(store.entry(type11_ids[0]).value.data.u64, 1U) << model;

        const std::span<const EntryId> type8_ids = store.find_all(
            exif_key("mk_kodak_type8_0", 0x0200));
        EXPECT_TRUE(type8_ids.empty()) << model;
    }
}


TEST(MakerNoteDecode, DecodesNikonMakerNoteWithEmbeddedTiffHeader)
{
    const std::vector<std::byte> mn   = make_nikon_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 0x01020304U);
}

static ExifDecodeResult
decode_with_outer_refs(std::span<const std::byte> tiff, MetaStore& store,
                       std::span<ExifIfdRef> refs,
                       const ExifDecodeOptions& options, bool callback)
{
    if (!callback) {
        return decode_exif_tiff(tiff, store, refs, options);
    }
    MakerNoteCallbackState state;
    state.bytes = tiff;
    const RandomAccessSource source = make_callback_random_access_source(
        tiff.size(), &state, maker_note_read_at);
    std::array<std::byte, 32> window {};
    std::array<std::byte, 512> values {};
    ExifRandomAccessScratch scratch;
    scratch.read_window = window;
    scratch.value       = values;
    const ExifRandomAccessDecodeResult result = decode_exif_tiff_random_access(
        make_random_access_source_range(source), store, refs, scratch, options);
    EXPECT_TRUE(result.complete());
    return result.decode;
}


TEST(MakerNoteDecode, CanonUsesFirstUsableImageTypeWhenModelIsAbsent)
{
    const std::vector<std::byte> main = make_canon_main_tag0000_makernote();
    constexpr char image_type[]       = "Canon DC410";
    std::vector<std::byte> mn;
    append_u16le(&mn, 4U);
    append_classic_ifd_entry_le(&mn, 0x0006U, 3U, 1U, 1U);
    append_classic_ifd_entry_le(&mn, 0x0006U, 2U, 1U, 0U);
    append_classic_ifd_entry_le(&mn, 0x0006U, 2U, sizeof(image_type), 54U);
    append_classic_ifd_entry_le(&mn, 0x0000U, 3U, 6U, 54U + sizeof(image_type));
    append_u32le(&mn, 0U);
    for (const char c : image_type) {
        mn.push_back(static_cast<std::byte>(c));
    }
    mn.insert(mn.end(), main.begin() + 18U, main.end());

    for (bool explicit_model : { false, true }) {
        const std::vector<std::byte> tiff
            = explicit_model
                  ? make_test_tiff_with_makernote_and_model("Canon",
                                                            "Canon EOS C300",
                                                            mn)
                  : make_test_tiff_with_makernote("Canon", mn);
        for (bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            SCOPED_TRACE(explicit_model);
            ExifDecodeOptions options;
            options.decode_makernote = true;
            MetaStore store;
            std::array<ExifIfdRef, 8> ifds {};
            const ExifDecodeResult res
                = decode_with_outer_refs(tiff, store, ifds, options, callback);
            ASSERT_EQ(res.status, ExifDecodeStatus::Ok);
            store.finalize();
            EXPECT_EQ(store.find_all(exif_key("mk_canon0", 0x0006U)).size(),
                      3U);
            const auto ids = store.find_all(exif_key("mk_canon0", 0x0000U));
            ASSERT_EQ(ids.size(), 1U);
            const Entry& e = store.entry(ids[0]);
            EXPECT_EQ(e.origin.name_context_kind,
                      EntryNameContextKind::CanonMain0000);
            EXPECT_EQ(e.origin.name_context_variant, explicit_model ? 2U : 1U);
        }
    }
}


TEST(MakerNoteDecode, CanonTextScoringChargesOnlyTheInspectedPrefix)
{
    uint64_t firmware_work = 0U;
    for (uint16_t tag : { uint16_t(0x0007U), uint16_t(0x1234U) }) {
        SCOPED_TRACE(tag);
        uint64_t previous = 0U;
        for (uint32_t size : { 48U, 256U, 384U }) {
            SCOPED_TRACE(size);
            uint64_t byte_work = 0U;
            for (uint16_t type : { uint16_t(7U), uint16_t(2U) }) {
                std::vector<std::byte> mn;
                append_u16le(&mn, 1U);
                append_classic_ifd_entry_le(&mn, tag, type, size, 18U);
                append_u32le(&mn, 0U);
                mn.resize(18U + size, std::byte { 'A' });
                mn.back()       = std::byte { 0 };
                const auto tiff = make_test_tiff_with_makernote("Canon", mn);
                MetaStore store;
                std::array<ExifIfdRef, 8> ifds {};
                ExifDecodeOptions options;
                options.decode_makernote      = true;
                const ExifDecodeResult result = decode_exif_tiff(tiff, store,
                                                                 ifds, options);
                ASSERT_EQ(result.status, ExifDecodeStatus::Ok);
                store.finalize();
                const auto ids = store.find_all(exif_key("mk_canon0", tag));
                ASSERT_EQ(ids.size(), 1U);
                if (type == 7U) {
                    byte_work = result.decode_work_bytes;
                    continue;
                }
                const Entry& entry = store.entry(ids[0]);
                EXPECT_EQ(entry.value.kind, MetaValueKind::Text);
                EXPECT_EQ(entry.value.data.span.size, size - 1U);
                ASSERT_GT(result.decode_work_bytes, byte_work);
                const uint64_t extra = result.decode_work_bytes - byte_work;
                if (size <= 256U) {
                    EXPECT_GT(extra, previous);
                } else {
                    EXPECT_EQ(extra, previous);
                }
                previous = extra;

                MetaStore limited;
                options.limits.max_total_decode_work_bytes = byte_work;
                const ExifDecodeResult stopped
                    = decode_exif_tiff(tiff, limited, ifds, options);
                EXPECT_EQ(stopped.status, ExifDecodeStatus::LimitExceeded);
                EXPECT_LE(stopped.decode_work_bytes, byte_work);
                EXPECT_EQ(stopped.limit_reason,
                          ExifLimitReason::MaxTotalDecodeWorkBytes);
                EXPECT_EQ(stopped.limit_tag, tag);
            }
        }
        if (tag == 0x0007U) {
            firmware_work = previous;
        } else {
            // Firmware takes part in both the signature and generic passes.
            EXPECT_GT(firmware_work, previous);
        }
    }
}


TEST(MakerNoteDecode, WorkLimitDoesNotPublishAnUnfinishedValue)
{
    std::vector<std::byte> kodak;
    append_bytes(&kodak, "II");
    append_u16le(&kodak, 42U);
    append_u32le(&kodak, 8U);
    append_u16le(&kodak, 2U);
    append_u16le(&kodak, 0U);  // Kodak padded IFD
    append_classic_ifd_entry_le(&kodak, 0x0104U, 3U, 1U, 9U);
    append_classic_ifd_entry_le(&kodak, 0x0200U, 3U, 1U, 1U);
    append_u32le(&kodak, 0U);
    struct Sample {
        std::string_view make;
        std::vector<std::byte> note;
    };
    const Sample samples[] = {
        { "CASIO", make_casio_type2_makernote() },
        { "SAMSUNG", make_samsung_stmn_makernote() },
        { "SAMSUNG", make_samsung_type2_makernote() },
        { "PENTAX", make_pentax_makernote() },
        { "KODAK", kodak },
        { "RICOH", make_ricoh_type2_makernote() },
        { "RICOH", make_ricoh_classic_makernote() },
    };
    for (const Sample& sample : samples) {
        SCOPED_TRACE(std::string(sample.make));
        SCOPED_TRACE(sample.note.size());
        const auto tiff = make_test_tiff_with_makernote(sample.make,
                                                        sample.note);
        for (bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            ExifDecodeOptions options;
            options.decode_makernote = true;
            std::array<ExifIfdRef, 8> refs {};
            MetaStore full;
            const auto control = decode_with_outer_refs(tiff, full, refs,
                                                        options, callback);
            ASSERT_EQ(control.status, ExifDecodeStatus::Ok);
            ASSERT_GT(control.decode_work_bytes, 1U);
            ASSERT_GT(control.entries_decoded, 3U);
            options.limits.max_total_decode_work_bytes
                = control.decode_work_bytes - 1U;
            MetaStore limited;
            const auto stopped = decode_with_outer_refs(tiff, limited, refs,
                                                        options, callback);
            EXPECT_EQ(stopped.status, ExifDecodeStatus::LimitExceeded);
            EXPECT_EQ(stopped.limit_reason,
                      ExifLimitReason::MaxTotalDecodeWorkBytes);
            EXPECT_LE(stopped.decode_work_bytes,
                      options.limits.max_total_decode_work_bytes);
            EXPECT_EQ(stopped.entries_decoded, limited.entries().size());
            for (const Entry& entry : limited.entries())
                EXPECT_NE(entry.value.kind, MetaValueKind::Empty);
        }
    }
}


TEST(MakerNoteDecode, LaterSubdirectoriesSurviveOneLargeValue)
{
    // Old Olympus directories can point outside the MakerNote's own span.
    // Equipment is a 78-byte external directory followed by CameraSettings.
    constexpr std::string_view olympus = "OLYMPUS";
    constexpr uint32_t equipment       = 57U + 7U + 38U;
    std::vector<std::byte> om;
    append_bytes(&om, "OLYMP");
    om.push_back(std::byte { 0 });
    append_u16le(&om, 1U);
    append_u16le(&om, 2U);
    append_classic_ifd_entry_le(&om, 0x2010U, 7U, 78U, equipment);
    append_classic_ifd_entry_le(&om, 0x2020U, 4U, 1U, equipment + 78U);
    append_u32le(&om, 0U);
    auto olympus_tiff = make_test_tiff_with_makernote(olympus, om);
    ASSERT_EQ(olympus_tiff.size(), equipment);
    append_u16le(&olympus_tiff, 6U);
    for (uint16_t i = 1U; i <= 6U; ++i)
        append_classic_ifd_entry_le(&olympus_tiff, i, 3U, 1U, i);
    append_u32le(&olympus_tiff, 0U);
    append_u16le(&olympus_tiff, 1U);
    append_classic_ifd_entry_le(&olympus_tiff, 0x0100U, 3U, 1U, 42U);
    append_u32le(&olympus_tiff, 0U);

    // The Ricoh camera-info directory holds an out-of-line value before a
    // small inline field. Both values are present in the original TIFF.
    constexpr uint32_t ricoh_subdir = 57U + 5U + 26U;
    std::vector<std::byte> ricoh(8U);
    append_u16le(&ricoh, 1U);
    append_classic_ifd_entry_le(&ricoh, 0x2001U, 4U, 1U, ricoh_subdir);
    append_u32le(&ricoh, 0U);
    auto ricoh_tiff = make_test_tiff_with_makernote("RICOH", ricoh);
    ASSERT_EQ(ricoh_tiff.size(), ricoh_subdir);
    append_bytes(&ricoh_tiff, "[Ricoh Camera Info]");
    ricoh_tiff.push_back(std::byte { 0 });
    append_u16be(&ricoh_tiff, 2U);
    append_u16be(&ricoh_tiff, 0x0101U);
    append_u16be(&ricoh_tiff, 7U);
    append_u32be(&ricoh_tiff, 78U);
    append_u32be(&ricoh_tiff, ricoh_subdir + 50U);
    append_u16be(&ricoh_tiff, 0x0100U);
    append_u16be(&ricoh_tiff, 3U);
    append_u32be(&ricoh_tiff, 1U);
    append_u16be(&ricoh_tiff, 42U);
    append_u16be(&ricoh_tiff, 0U);
    append_u32be(&ricoh_tiff, 0U);
    ricoh_tiff.resize(ricoh_tiff.size() + 78U, std::byte { 1 });

    for (bool is_olympus : { true, false }) {
        SCOPED_TRACE(is_olympus);
        const auto& tiff            = is_olympus ? olympus_tiff : ricoh_tiff;
        const std::string_view name = is_olympus ? "mk_olympus_camerasettings_0"
                                                 : "mk_ricoh_subdir_0";
        for (bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            for (uint32_t cap : { 78U, 76U }) {
                SCOPED_TRACE(cap);
                ExifDecodeOptions options;
                options.decode_makernote       = true;
                options.limits.max_value_bytes = cap;
                std::array<ExifIfdRef, 8> refs {};
                MetaStore store;
                const auto result = decode_with_outer_refs(tiff, store, refs,
                                                           options, callback);
                EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
                EXPECT_EQ(result.limit_reason,
                          cap == 78U ? ExifLimitReason::None
                                     : ExifLimitReason::ValueCountTooLarge);
                store.finalize();
                const auto ids = store.find_all(exif_key(name, 0x0100U));
                EXPECT_EQ(ids.size(), 1U);
                if (!ids.empty()) {
                    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 42U);
                }
            }
        }
    }
}


TEST(MakerNoteDecode, OuterIfdReferencesExcludePrivateDirectories)
{
    const std::vector<std::byte> mn = make_nikon_makernote();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon", mn);
    // Follow the nested note with an ordinary thumbnail directory.
    const uint32_t thumbnail = static_cast<uint32_t>(tiff.size());
    write_u32le_at(&tiff, 34U, thumbnail);
    append_u16le(&tiff, 1U);
    append_u16le(&tiff, 0x0100U);
    append_u16le(&tiff, 4U);
    append_u32le(&tiff, 1U);
    append_u32le(&tiff, 160U);
    append_u32le(&tiff, 0U);
    ExifDecodeOptions options;
    options.decode_makernote = true;
    options.limits.max_ifds  = 4U;
    const ExifDecodeResult size = measure_exif_tiff(tiff, options);
    ASSERT_EQ(size.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(size.ifds_needed, 3U);
    EXPECT_EQ(size.ifds_written, 0U);

    constexpr size_t sizes[] = { 0U, 1U, 3U, 4U, 64U };
    for (bool callback : { false, true }) {
        for (size_t capacity : sizes) {
            SCOPED_TRACE(capacity);
            MetaStore store;
            std::array<ExifIfdRef, 64> refs {};
            const ExifDecodeResult r = decode_with_outer_refs(
                tiff, store, std::span<ExifIfdRef>(refs).first(capacity),
                options, callback);
            EXPECT_EQ(r.status, capacity == 1U
                                    ? ExifDecodeStatus::OutputTruncated
                                    : ExifDecodeStatus::Ok);
            EXPECT_EQ(r.ifds_needed, 3U);
            EXPECT_EQ(r.ifds_written, std::min(capacity, size_t { 3 }));
            if (capacity > 0U) {
                EXPECT_EQ(refs[0].offset, 8U);
            }
            if (capacity >= 3U) {
                EXPECT_EQ(refs[1].kind, ExifIfdKind::ExifIfd);
                EXPECT_EQ(refs[1].offset, 44U);
                EXPECT_EQ(refs[2].kind, ExifIfdKind::Ifd);
                EXPECT_EQ(refs[2].offset, thumbnail);
            }
            EXPECT_EQ(refs[3].block, kInvalidBlockId);
            store.finalize();
            EXPECT_NE(find_entry(store, "mk_nikon0", 0x0001U), nullptr);
            EXPECT_NE(find_entry(store, "ifd1", 0x0100U), nullptr);
        }
        // The private directory still consumes one visit at any capacity.
        ExifDecodeOptions tight = options;
        tight.limits.max_ifds   = 3U;
        MetaStore store;
        const ExifDecodeResult stopped
            = decode_with_outer_refs(tiff, store, {}, tight, callback);
        EXPECT_EQ(stopped.status, ExifDecodeStatus::LimitExceeded);
        EXPECT_EQ(stopped.limit_reason, ExifLimitReason::MaxIfds);
        EXPECT_EQ(stopped.ifds_written, 0U);
        EXPECT_EQ(stopped.ifds_needed, 2U);
    }
}


TEST(MakerNoteDecode, SnapshotReportsOnlyReturnedTiffDirectories)
{
    const std::vector<std::byte> mn = make_nikon_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("Nikon", mn);
    MakerNoteCallbackState state;
    state.bytes = tiff;
    const RandomAccessSource source = make_callback_random_access_source(
        tiff.size(), &state, maker_note_read_at);
    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 2> refs {};
    std::array<uint32_t, 8> indices {};
    std::array<std::byte, 64> window {};
    std::array<std::byte, 512> payload {};
    std::array<std::byte, 512> value {};
    ReadTransferSourceSnapshotRandomAccessScratch scratch;
    scratch.blocks          = blocks;
    scratch.ifds            = refs;
    scratch.payload_indices = indices;
    scratch.read_window     = window;
    scratch.payload         = payload;
    scratch.value           = value;
    ReadTransferSourceSnapshotRandomAccessOptions options;
    options.decode_makernote = true;
    const auto result = read_transfer_source_snapshot_random_access(
        make_random_access_source_range(source), ContainerFormat::Tiff,
        scratch, options);
    ASSERT_TRUE(result.complete());
    EXPECT_EQ(result.read.exif.ifds_written, refs.size());
    EXPECT_EQ(result.read.exif.ifds_needed, refs.size());
    EXPECT_EQ(refs[0].kind, ExifIfdKind::Ifd);
    EXPECT_EQ(refs[1].kind, ExifIfdKind::ExifIfd);
    EXPECT_NE(find_entry(result.snapshot.store, "mk_nikon0", 0x0001U), nullptr);
}


TEST(MakerNoteDecode, OversizedNestedTiffSkipsOnlyTheNote)
{
    const auto mn = make_nikon_makernote_with_binary_subdirs();
    const auto tiff = make_test_tiff_with_makernote("Nikon", mn);
    ExifDecodeOptions options;
    options.decode_makernote = true;
    options.limits.max_entries_per_ifd = 2U;
    for (bool callback : { false, true }) {
        MetaStore store;
        const auto result
            = decode_with_outer_refs(tiff, store, {}, options, callback);
        EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
        EXPECT_EQ(result.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
        EXPECT_EQ(result.limit_tag, 0x927CU);
        EXPECT_EQ(result.ifds_needed, 2U);
        EXPECT_EQ(result.ifds_written, 0U);
        store.finalize();
        EXPECT_NE(find_entry(store, "exififd", 0x927CU), nullptr);
        EXPECT_EQ(find_entry(store, "mk_nikon0", 0x0001U), nullptr);
    }
}


TEST(MakerNoteDecode, NestedTiffUsesTheOuterStoreLimitOnce)
{
    const std::vector<std::byte> mn = make_nikon_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("Nikon", mn);
    for (bool callback : { false, true }) {
        ExifDecodeOptions options;
        options.decode_makernote = true;
        MetaStore reference;
        const ExifDecodeResult count
            = decode_with_outer_refs(tiff, reference, {}, options, callback);
        ASSERT_EQ(count.status, ExifDecodeStatus::Ok);
        const uint32_t n = static_cast<uint32_t>(reference.entries().size());
        ASSERT_GT(n, 3U);

        options.limits.max_total_entries = n;
        MetaStore exact;
        const ExifDecodeResult ok
            = decode_with_outer_refs(tiff, exact, {}, options, callback);
        EXPECT_EQ(ok.status, ExifDecodeStatus::Ok);
        EXPECT_EQ(exact.entries().size(), n);
        EXPECT_FALSE(exact.resource_limit_exceeded());

        options.limits.max_total_entries = n - 1U;
        MetaStore short_store;
        const ExifDecodeResult limited = decode_with_outer_refs(
            tiff, short_store, {}, options, callback);
        EXPECT_EQ(limited.status, ExifDecodeStatus::LimitExceeded);
        EXPECT_EQ(limited.limit_reason, ExifLimitReason::MaxTotalEntries);
        EXPECT_LE(short_store.entries().size(), n - 1U);

        options.limits.max_total_entries = n + 1U;
        MetaStore spare;
        const ExifDecodeResult decoded
            = decode_with_outer_refs(tiff, spare, {}, options, callback);
        EXPECT_EQ(decoded.status, ExifDecodeStatus::Ok);
        EXPECT_NE(spare.add_entry(Entry {}), kInvalidEntryId);
        EXPECT_EQ(spare.add_entry(Entry {}), kInvalidEntryId);
    }
}


TEST(MakerNoteDecode, RandomAccessDecodesNikonEmbeddedTiff)
{
    const std::vector<std::byte> mn   = make_nikon_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult span_result
        = decode_exif_tiff(tiff, span_store, {}, options);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback_with_poisoned_scratch(
            tiff, store, 256U, 16U, 16U);
    EXPECT_TRUE(result.complete());
    EXPECT_GT(result.input.requests_issued, 1U);
    EXPECT_EQ(result.decode.status, span_result.status);
    EXPECT_EQ(result.decode.entries_decoded, span_result.entries_decoded);

    span_store.finalize();
    store.finalize();
    const std::span<const EntryId> span_value_ids = span_store.find_all(
        exif_key("mk_nikon0", 0x0001U));
    ASSERT_EQ(span_value_ids.size(), 1U);
    EXPECT_EQ(span_store.entry(span_value_ids[0]).value.data.u64,
              0x01020304U);

    const std::span<const EntryId> value_ids = store.find_all(
        exif_key("mk_nikon0", 0x0001U));
    ASSERT_EQ(value_ids.size(), 1U);
    EXPECT_EQ(store.entry(value_ids[0]).value.data.u64,
              span_store.entry(span_value_ids[0]).value.data.u64);

    const std::span<const EntryId> span_ids = span_store.find_all(
        exif_key("mk_nikon0", 0x001FU));
    ASSERT_EQ(span_ids.size(), 1U);
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x001FU));
    ASSERT_EQ(ids.size(), 1U);
    ASSERT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Bytes);
    ASSERT_EQ(span_store.entry(span_ids[0]).value.kind, MetaValueKind::Bytes);
    const std::span<const std::byte> span_raw = span_store.arena().span(
        span_store.entry(span_ids[0]).value.data.span);
    const std::span<const std::byte> callback_raw = store.arena().span(
        store.entry(ids[0]).value.data.span);
    ASSERT_EQ(callback_raw.size(), span_raw.size());
    EXPECT_TRUE(std::equal(callback_raw.begin(), callback_raw.end(),
                           span_raw.begin()));
}


TEST(MakerNoteDecode, RandomAccessNikonNestedValueReportsScratchRequirement)
{
    static constexpr uint32_t kNestedValueOffset = 512U;
    static constexpr uint32_t kNestedValueBytes  = 128U;
    const std::vector<std::byte> mn
        = make_nikon_v1_makernote_with_large_external_value();
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("Nikon", mn);
    const size_t maker_note_off = tiff.size() - mn.size();
    const size_t nested_value_off = maker_note_off + 8U
                                   + kNestedValueOffset;
    if (tiff.size() < nested_value_off + kNestedValueBytes) {
        tiff.resize(nested_value_off + kNestedValueBytes,
                    std::byte { 0x37 });
    }
    const uint64_t required_scratch
        = static_cast<uint64_t>(mn.size()) + kNestedValueBytes;

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback_with_poisoned_scratch(
            tiff, store, 64U, 16U, 16U);
    EXPECT_TRUE(result.input.ok());
    EXPECT_EQ(result.value_scratch_needed, required_scratch);
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::OutputTruncated);
    EXPECT_FALSE(result.complete());
}

TEST(MakerNoteDecode, RandomAccessNikonRecursionHonorsAggregateReadBudgets)
{
    const std::vector<std::byte> mn   = make_nikon_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore baseline_store;
    const ExifRandomAccessDecodeResult baseline
        = decode_makernote_callback(tiff, baseline_store);
    ASSERT_TRUE(baseline.complete());
    ASSERT_GT(baseline.input.requests_issued, 1U);
    ASSERT_GT(baseline.input.bytes_requested, 1U);

    RandomAccessReadLimits request_limits;
    request_limits.max_requests = baseline.input.requests_issued - 1U;
    MetaStore request_store;
    const ExifRandomAccessDecodeResult request_limited
        = decode_makernote_callback(tiff, request_store, request_limits);
    EXPECT_EQ(request_limited.input.code,
              RandomAccessReadCode::RequestLimitExceeded);
    EXPECT_LE(request_limited.input.requests_issued,
              request_limits.max_requests);
    EXPECT_EQ(request_limited.decode.status, ExifDecodeStatus::LimitExceeded);

    RandomAccessReadLimits byte_limits;
    byte_limits.max_total_bytes = baseline.input.bytes_requested - 1U;
    MetaStore byte_store;
    const ExifRandomAccessDecodeResult byte_limited
        = decode_makernote_callback(tiff, byte_store, byte_limits);
    EXPECT_EQ(byte_limited.input.code, RandomAccessReadCode::ByteLimitExceeded);
    EXPECT_LE(byte_limited.input.bytes_requested, byte_limits.max_total_bytes);
    EXPECT_EQ(byte_limited.decode.status, ExifDecodeStatus::LimitExceeded);
}

TEST(MakerNoteDecode, RandomAccessDecodesNikonType1OuterTiffIfd)
{
    std::vector<std::byte> mn;
    append_bytes(&mn, std::string_view("Nikon\0", 6U));
    append_u16le(&mn, 1U);
    append_u16le(&mn, 1U);
    append_u16le(&mn, 0x0001U);
    append_u16le(&mn, 4U);
    append_u32le(&mn, 1U);
    append_u32le(&mn, 0x01020304U);
    append_u32le(&mn, 0U);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);
    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x01020304U);
}

TEST(MakerNoteDecode, GenericEmbeddedTiffPrecedesBareDirectoryScan)
{
    // The private TIFF starts ten bytes into the note. A bare directory
    // scan would resolve offset 32 against the marker prefix instead.
    std::vector<std::byte> note(10U, std::byte { 0x53 });
    append_bytes(&note, "II");
    append_u16le(&note, 42U);
    append_u32le(&note, 8U);
    append_u16le(&note, 1U);
    append_classic_ifd_entry_le(&note, 0x0200U, 7U, 8U, 32U);
    append_u32le(&note, 0U);
    note.resize(42U);
    append_bytes(&note, "abcdefgh");
    auto tiff = make_test_tiff_with_makernote("Generic", note);
    for (const uint32_t declared : { 50U, 42U }) {
        ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, declared));
        if (declared == 42U) {
            // An invalid private next-directory link must not turn
            // otherwise readable outer EXIF into a malformed TIFF.
            write_u32le_at(&tiff, tiff.size() - note.size() + 32U, 0xFFFFFFFFU);
        }
        MetaStore span;
        MetaStore callback;
        ExifDecodeOptions options;
        options.decode_makernote = true;
        ASSERT_EQ(decode_exif_tiff(tiff, span, {}, options).status,
                  ExifDecodeStatus::Ok);
        const auto result
            = decode_makernote_callback_with_poisoned_scratch(tiff, callback);
        ASSERT_TRUE(result.complete());
        ASSERT_EQ(result.decode.status, ExifDecodeStatus::Ok);
        for (MetaStore* store : { &span, &callback }) {
            store->finalize();
            const auto ids = store->find_all(exif_key("mkifd0", 0x0200U));
            ASSERT_EQ(ids.size(), 1U);
            const Entry& entry = store->entry(ids.front());
            ASSERT_EQ(entry.value.kind, MetaValueKind::Bytes);
            const auto bytes = store->arena().span(entry.value.data.span);
            ASSERT_EQ(bytes.size(), 8U);
            EXPECT_EQ(std::memcmp(bytes.data(), "abcdefgh", 8U), 0);
            EXPECT_EQ(entry.origin.maker_note_offset, tiff.size() - 8U);
        }
    }

    ExifDecodeOptions limited;
    limited.limits.max_ifds = 2U;
    MetaStore stopped;
    const auto exhausted = decode_makernote_callback(tiff, stopped, {}, 4096U,
                                                     64U, 32U, UINT64_MAX,
                                                     nullptr, std::byte {},
                                                     &limited);
    EXPECT_EQ(exhausted.decode.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(exhausted.decode.limit_reason, ExifLimitReason::MaxIfds);
}


TEST(MakerNoteDecode, DecodesEmbeddedTiffMakerNoteValuesBeyondDeclaredCount)
{
    // Embedded TIFF header with an out-of-line value stored beyond the declared
    // MakerNote byte count.
    std::vector<std::byte> mn;
    append_bytes(&mn, "II");
    append_u16le(&mn, 42);
    append_u32le(&mn, 8);  // IFD0 offset
    append_u16le(&mn, 1);  // entry count
    append_u16le(&mn, 0x0E22);
    append_u16le(&mn, 3);    // SHORT
    append_u32le(&mn, 4);    // count
    append_u32le(&mn, 100);  // value offset
    append_u32le(&mn, 0);

    while (mn.size() < 100U) {
        mn.push_back(std::byte { 0 });
    }
    append_u16le(&mn, 1);
    append_u16le(&mn, 2);
    append_u16le(&mn, 3);
    append_u16le(&mn, 4);
    EXPECT_GE(mn.size(), 108U);

    std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon", mn);
    ASSERT_TRUE(patch_makernote_count_in_tiff(&tiff, 32));

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x0E22));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Array);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.count, 4U);
    EXPECT_FALSE(any(e.flags, EntryFlags::Derived));

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);
    callback_store.finalize();
    const std::span<const EntryId> callback_ids = callback_store.find_all(
        exif_key("mk_nikon0", 0x0E22));
    ASSERT_EQ(callback_ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(callback_ids[0]).value.count, 4U);
}

TEST(MakerNoteDecode, DecodesNikonBinarySubdirectories)
{
    const std::vector<std::byte> mn   = make_nikon_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_vrinfo_0", 0x0006));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_vrinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "0101");
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, DecodesNikonBinarySubdirectoriesExtended)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_binary_subdirs();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_distortinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0106_0", 0x0006));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.count, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0106_0", 0x0009));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_multiexposure_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 3U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_afinfo2v0100_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        ASSERT_EQ(raw.size(), 5U);
        EXPECT_EQ(raw[0], std::byte { 0xaa });
        EXPECT_EQ(raw[1], std::byte { 0xbb });
        EXPECT_EQ(raw[2], std::byte { 0xcc });
        EXPECT_EQ(raw[3], std::byte { 0xdd });
        EXPECT_EQ(raw[4], std::byte { 0xee });
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_afinfo2v0100_0", 0x001c));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_fileinfo_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 99U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_retouchinfo_0", 0x0005));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I8);
        EXPECT_EQ(static_cast<int64_t>(e.value.data.i64), -1);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, NikonD300SyntheticCipherMatchesReferenceVector)
{
    std::vector<std::byte> plain(9U, std::byte { 0 });
    std::memcpy(plain.data(), "0210", 4U);
    std::memcpy(plain.data() + 4U, "1.10B", 5U);

    const std::vector<std::byte> cipher
        = encrypt_nikon_d300_synthetic(plain);
    static constexpr uint8_t kExpectedCipher[5] = {
        0x36U, 0x06U, 0x3BU, 0x9DU, 0x53U,
    };
    for (size_t i = 0; i < sizeof(kExpectedCipher) / sizeof(kExpectedCipher[0]);
         ++i) {
        EXPECT_EQ(static_cast<uint8_t>(cipher[4U + i]), kExpectedCipher[i]);
    }
}

TEST(MakerNoteDecode, NikonD3000210ShotInfoLengthSelectsMatchingLayout)
{
    {
        const std::vector<std::byte> mn = make_nikon_d300_makernote(5291U);
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D300",
                                                       mn);
        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote = true;
        const ExifDecodeResult res
            = decode_exif_tiff(tiff, store, ifds, options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
        store.finalize();

        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300a_0", 0x0279U));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U32);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x01020304U);
        }
        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300a_0", 0x02d1U));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U16);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x2345U);
        }
        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300a_0", 0x025cU));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U8);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x12U);
        }
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300a_0", 0x0004U))
                        .empty());
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300a_0", 0x0265U))
                        .empty());
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300a_0", 0x0284U))
                        .empty());
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300a_0", 0x02dcU))
                        .empty());
        {
            const std::span<const EntryId> ids = store.find_all(exif_key(
                "mk_nikoncustom_settingsd3_0", 0x000bU));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x11U);
        }
    }

    {
        const std::vector<std::byte> mn = make_nikon_d300_makernote(5303U);
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D300",
                                                       mn);
        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote = true;
        const ExifDecodeResult res
            = decode_exif_tiff(tiff, store, ifds, options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
        store.finalize();

        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300b_0", 0x0284U));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U32);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 7213U);
        }
        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300b_0", 0x02dcU));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U16);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0U);
        }
        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300b_0", 0x0265U));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.elem_type, MetaElementType::U8);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x34U);
        }
        {
            const std::span<const EntryId> ids = store.find_all(
                exif_key("mk_nikon_shotinfod300b_0", 0x0004U));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Text);
            EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
                      "1.10B");
        }
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300b_0", 0x025cU))
                        .empty());
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300b_0", 0x0279U))
                        .empty());
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300b_0", 0x02d1U))
                        .empty());
        EXPECT_TRUE(store.find_all(
                        exif_key("mk_nikon_shotinfod300b_0", 0x04d2U))
                        .empty());
        {
            const std::span<const EntryId> ids = store.find_all(exif_key(
                "mk_nikoncustom_settingsd3_0", 0x000bU));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x22U);
        }
    }
}

TEST(MakerNoteDecode, NikonD3000210UnknownShotInfoLengthStaysOpaque)
{
    const std::vector<std::byte> mn = make_nikon_d300_makernote(5292U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D300", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    store.finalize();

    const std::span<const EntryId> raw_ids
        = store.find_all(exif_key("mk_nikon0", 0x0091U));
    ASSERT_EQ(raw_ids.size(), 1U);
    const Entry& raw = store.entry(raw_ids[0]);
    ASSERT_EQ(raw.value.kind, MetaValueKind::Bytes);
    EXPECT_EQ(store.arena().span(raw.value.data.span).size(), 5292U);

    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_shotinfo_0", 0x0000U)).empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfod300a_0", 0x0279U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfod300b_0", 0x0284U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikoncustom_settingsd3_0", 0x000bU))
                    .empty());
}

TEST(MakerNoteDecode, NikonD3000214ShotInfoStaysOpaque)
{
    const std::vector<std::byte> mn
        = make_nikon_d300_makernote(5303U, "0214");
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D300", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    store.finalize();

    const std::span<const EntryId> raw_ids
        = store.find_all(exif_key("mk_nikon0", 0x0091U));
    ASSERT_EQ(raw_ids.size(), 1U);
    EXPECT_EQ(store.arena().span(store.entry(raw_ids[0]).value.data.span).size(),
              5303U);
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfod300b_0", 0x0000U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfo_0", 0x0000U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikoncustom_settingsd3_0", 0x000bU))
                    .empty());
}

TEST(MakerNoteDecode, NikonD300S0210ShotInfoStaysOpaque)
{
    const std::vector<std::byte> mn = make_nikon_d300_makernote(5303U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D300S", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    store.finalize();

    const std::span<const EntryId> raw_ids
        = store.find_all(exif_key("mk_nikon0", 0x0091U));
    ASSERT_EQ(raw_ids.size(), 1U);
    EXPECT_EQ(store.arena().span(store.entry(raw_ids[0]).value.data.span).size(),
              5303U);
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfod300a_0", 0x0000U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfod300b_0", 0x0000U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfo_0", 0x0000U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfod3a_0", 0x0000U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikoncustom_settingsd3_0", 0x000bU))
                    .empty());
}

TEST(MakerNoteDecode, NikonD50Decrypts0205ShotInfoAndColorBalance)
{
    const std::vector<std::byte> shotinfo_plain
        = make_nikon_d50_shotinfo_plain();
    const std::vector<std::byte> shotinfo
        = encrypt_nikon_d50_synthetic(shotinfo_plain);
    static constexpr uint8_t kExpectedCipherPrefix[5] = {
        0xF5U, 0x75U, 0x8EU, 0x6DU, 0xD0U,
    };
    ASSERT_GE(shotinfo.size(), 9U);
    for (size_t i = 0U;
         i < sizeof(kExpectedCipherPrefix) / sizeof(kExpectedCipherPrefix[0]);
         ++i) {
        EXPECT_EQ(static_cast<uint8_t>(shotinfo[4U + i]),
                  kExpectedCipherPrefix[i]);
    }

    const std::vector<std::byte> colorbalance_plain
        = make_nikon_d50_colorbalance_plain();
    const std::vector<std::byte> colorbalance
        = encrypt_nikon_d50_synthetic(colorbalance_plain);
    const std::vector<std::byte> mn = make_nikon_d50_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D50", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);
    store.finalize();

    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_shotinfo_0", 0x0000U));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value),
                  "0205");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_shotinfo_0", 0x0157U));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 2846U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_shotinfo_0", 0x01AEU));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 0U);
    }
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfo_0", 0x0004U))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfo_0", 0x006AU))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfo_0", 0x006EU))
                    .empty());
    EXPECT_TRUE(store.find_all(
                    exif_key("mk_nikon_shotinfo_0", 0x02D1U))
                    .empty());
    {
        const std::span<const EntryId> ids = store.find_all(exif_key(
            "mk_nikon_colorbalance2_0", 0x0000U));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Array);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U16);
        ASSERT_EQ(e.value.count, 4U);
        const std::span<const std::byte> array_bytes
            = store.arena().span(e.value.data.span);
        ASSERT_EQ(array_bytes.size(), sizeof(uint16_t) * 4U);
        uint16_t levels[4] {};
        std::memcpy(levels, array_bytes.data(), array_bytes.size());
        EXPECT_EQ(levels[0], 538U);
        EXPECT_EQ(levels[1], 256U);
        EXPECT_EQ(levels[2], 256U);
        EXPECT_EQ(levels[3], 379U);
    }

    const std::span<const EntryId> shotinfo_raw
        = store.find_all(exif_key("mk_nikon0", 0x0091U));
    ASSERT_EQ(shotinfo_raw.size(), 1U);
    const std::span<const std::byte> retained_shotinfo
        = store.arena().span(store.entry(shotinfo_raw[0]).value.data.span);
    ASSERT_EQ(retained_shotinfo.size(), shotinfo.size());
    for (size_t i = 0U; i < shotinfo.size(); ++i) {
        EXPECT_EQ(static_cast<uint8_t>(retained_shotinfo[i]),
                  static_cast<uint8_t>(shotinfo[i]));
    }

    const std::span<const EntryId> colorbalance_raw
        = store.find_all(exif_key("mk_nikon0", 0x0097U));
    ASSERT_EQ(colorbalance_raw.size(), 1U);
    const std::span<const std::byte> retained_colorbalance
        = store.arena().span(
            store.entry(colorbalance_raw[0]).value.data.span);
    ASSERT_EQ(retained_colorbalance.size(), colorbalance.size());
    for (size_t i = 0U; i < colorbalance.size(); ++i) {
        EXPECT_EQ(static_cast<uint8_t>(retained_colorbalance[i]),
                  static_cast<uint8_t>(colorbalance[i]));
    }
}

TEST(MakerNoteDecode, DecodesNikonFlashInfo0108Using0107Layout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_flashinfo_0108();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0000)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0028)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0029)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x002a)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0011)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0012)).size(),
        2U);
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0014)).empty());
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0107_0", 0x0015)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0107_0", 0x0011));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(e.origin.name_context_variant, 5U);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FlashGroupAControlMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0107_0", 0x0012));
        ASSERT_EQ(ids.size(), 2U);
        const Entry& group_b = store.entry(ids[0]);
        EXPECT_EQ(group_b.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(group_b.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(group_b.value.data.u64, 3U);
        EXPECT_TRUE(any(group_b.flags, EntryFlags::ContextualName));
        EXPECT_EQ(group_b.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(group_b.origin.name_context_variant, 6U);
        EXPECT_EQ(exif_entry_name(store, group_b,
                                  ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FlashGroupBControlMode"));

        const Entry& group_c = store.entry(ids[1]);
        EXPECT_EQ(group_c.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(group_c.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(group_c.value.data.u64, 4U);
        EXPECT_TRUE(any(group_c.flags, EntryFlags::ContextualName));
        EXPECT_EQ(group_c.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(group_c.origin.name_context_variant, 7U);
        EXPECT_EQ(exif_entry_name(store, group_c,
                                  ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FlashGroupCControlMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0107_0", 0x0028));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(e.origin.name_context_variant, 1U);
    }
}

TEST(MakerNoteDecode, DecodesNikonFlashInfo0102UsingLegacyLayout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_flashinfo_0102();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0000)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0010)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0011)).size(),
        2U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0012)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0013)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0014)).size(),
        1U);
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0102_0", 0x0015)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0102_0", 0x0012));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0102_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 5U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0102_0", 0x0011));
        ASSERT_EQ(ids.size(), 2U);
        const Entry& first  = store.entry(ids[0]);
        const Entry& second = store.entry(ids[1]);
        EXPECT_TRUE(any(first.flags, EntryFlags::ContextualName));
        EXPECT_TRUE(any(second.flags, EntryFlags::ContextualName));
        EXPECT_EQ(first.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(second.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(first.origin.name_context_variant, 6U);
        EXPECT_EQ(second.origin.name_context_variant, 7U);
    }
}

TEST(MakerNoteDecode, DecodesNikonFlashInfo0101UsingLegacyLayout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_flashinfo_0101();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0100_0", 0x000a)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0100_0", 0x0011)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0100_0", 0x0012)).size(),
        1U);
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0100_0", 0x000a));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 8U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0100_0", 0x0011));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0100_0", 0x0012));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 3U);
    }
}

TEST(MakerNoteDecode, DecodesNikonFlashInfo0103UsingLegacyLayout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_flashinfo_0103();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0103_0", 0x0011)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0103_0", 0x0012)).size(),
        2U);
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0103_0", 0x0011));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 5U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0103_0", 0x0012));
        ASSERT_EQ(ids.size(), 2U);
        const Entry& first  = store.entry(ids[0]);
        const Entry& second = store.entry(ids[1]);
        EXPECT_TRUE(any(first.flags, EntryFlags::ContextualName));
        EXPECT_TRUE(any(second.flags, EntryFlags::ContextualName));
        EXPECT_EQ(first.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(second.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(first.origin.name_context_variant, 6U);
        EXPECT_EQ(second.origin.name_context_variant, 7U);
    }
}

TEST(MakerNoteDecode, RenamesNikonMainZTagsForZFamilyModels)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_main_long_tag(0x002E, 3008U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 5", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x002E));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind, EntryNameContextKind::NikonMainZ);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("AFAreaXPosition"));
}

TEST(MakerNoteDecode, LeavesNikonMainLegacyNamesForNonZModels)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_main_long_tag(0x002E, 0U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D850", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x002E));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_NE(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("AFAreaXPosition"));
}

TEST(MakerNoteDecode, RenamesNikonMainTagsForLegacyCompactType2Models)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_main_long_tag(0x000A, 0U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "E700", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x000A));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonMainCompactType2);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("DigitalZoom"));
}

TEST(MakerNoteDecode, LeavesNikonMainCompactType2NamesCanonicalForDslrModels)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_main_long_tag(0x000A, 0U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D850", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikon0", 0x000A));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Nikon_0x000a"));
}

TEST(MakerNoteDecode, DecodesNikonFlashInfo0300Using0300Layout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_flashinfo_0300();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0000)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0021)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0025)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0026)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0028)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0011)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0012)).size(),
        2U);
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0300_0", 0x0014)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0300_0", 0x0011));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 2U);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(e.origin.name_context_variant, 5U);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FlashGroupAControlMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0300_0", 0x0012));
        ASSERT_EQ(ids.size(), 2U);
        const Entry& group_b = store.entry(ids[0]);
        EXPECT_EQ(group_b.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(group_b.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(group_b.value.data.u64, 3U);
        EXPECT_TRUE(any(group_b.flags, EntryFlags::ContextualName));
        EXPECT_EQ(group_b.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(group_b.origin.name_context_variant, 6U);
        EXPECT_EQ(exif_entry_name(store, group_b,
                                  ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FlashGroupBControlMode"));

        const Entry& group_c = store.entry(ids[1]);
        EXPECT_EQ(group_c.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(group_c.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(group_c.value.data.u64, 4U);
        EXPECT_TRUE(any(group_c.flags, EntryFlags::ContextualName));
        EXPECT_EQ(group_c.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(group_c.origin.name_context_variant, 7U);
        EXPECT_EQ(exif_entry_name(store, group_c,
                                  ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("FlashGroupCControlMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0300_0", 0x0028));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoGroups);
        EXPECT_EQ(e.origin.name_context_variant, 1U);
    }
}

TEST(MakerNoteDecode, DecodesNikonFlashInfo0106UsingLegacyLayout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_flashinfo_0106();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0027)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0028)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0029)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x002a)).size(),
        1U);
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0012)).empty());
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0013)).empty());
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0014)).empty());
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_flashinfo0106_0", 0x0015)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_flashinfo0106_0", 0x0027));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonFlashInfoLegacy);
        EXPECT_EQ(e.origin.name_context_variant, 1U);
    }
}

TEST(MakerNoteDecode, DecodesNikonLensData0100UsingLegacyLayout)
{
    std::vector<std::byte> raw(13U, std::byte { 0 });
    raw[0]  = std::byte { '0' };
    raw[1]  = std::byte { '1' };
    raw[2]  = std::byte { '0' };
    raw[3]  = std::byte { '0' };
    raw[6]  = std::byte { 101 };
    raw[7]  = std::byte { 68 };
    raw[8]  = std::byte { 96 };
    raw[9]  = std::byte { 152 };
    raw[10] = std::byte { 52 };
    raw[11] = std::byte { 60 };
    raw[12] = std::byte { 107 };

    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_main_bytes_tag(0x0098, raw);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_lensdata0100_0", 0x0006)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_lensdata0100_0", 0x000B)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_lensdata0100_0", 0x000C)).size(),
              1U);
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_lensdata0100_0", 0x000A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 52U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_lensdata0100_0", 0x000C));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 107U);
    }
}

TEST(MakerNoteDecode, DecodesNikonLensData0101UsingLegacyLayout)
{
    std::vector<std::byte> raw(31U, std::byte { 0 });
    raw[0]  = std::byte { '0' };
    raw[1]  = std::byte { '1' };
    raw[2]  = std::byte { '0' };
    raw[3]  = std::byte { '1' };
    raw[4]  = std::byte { 23 };
    raw[5]  = std::byte { 52 };
    raw[8]  = std::byte { 44 };
    raw[9]  = std::byte { 15 };
    raw[10] = std::byte { 120 };
    raw[11] = std::byte { 33 };
    raw[12] = std::byte { 68 };
    raw[13] = std::byte { 24 };
    raw[14] = std::byte { 70 };
    raw[15] = std::byte { 121 };
    raw[16] = std::byte { 52 };
    raw[17] = std::byte { 60 };
    raw[18] = std::byte { 107 };

    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_main_bytes_tag(0x0098, raw);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_lensdata0101_0", 0x0004)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_lensdata0101_0", 0x0011)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_lensdata0101_0", 0x0012)).size(),
              1U);
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_lensdata0101_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 52U);
    }
}

TEST(MakerNoteDecode,
     DecodesNikonPictureControlWorldTimeIsoHdrAndLocationBlocks)
{
    const std::vector<std::byte> mn   = make_nikon_makernote_with_info_blocks();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Canon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_picturecontrol2_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "NEUTRAL");
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_picturecontrol2_0", 0x0041));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 15U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon0", 0x0024));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        const std::span<const std::byte> got = store.arena().span(
            e.value.data.span);
        ASSERT_GE(got.size(), 4U);
        EXPECT_EQ(got[0], std::byte { 0xE4 });
        EXPECT_EQ(got[1], std::byte { 0xFD });
        EXPECT_EQ(got[2], std::byte { 0x01 });
        EXPECT_EQ(got[3], std::byte { 0x02 });
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_worldtime_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I16);
        EXPECT_EQ(e.value.data.i64, -540);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_isoinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 400U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_hdrinfo_0", 0x0007));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 4U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_locationinfo_0", 0x0009));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Bytes);
        const std::span<const std::byte> got = store.arena().span(
            e.value.data.span);
        ASSERT_GE(got.size(), 8U);
        EXPECT_EQ(got[0], std::byte { 'T' });
        EXPECT_EQ(got[1], std::byte { 'O' });
        EXPECT_EQ(got[2], std::byte { 'K' });
        EXPECT_EQ(got[3], std::byte { 'Y' });
        EXPECT_EQ(got[4], std::byte { 'O' });
        EXPECT_EQ(got[5], std::byte { '-' });
        EXPECT_EQ(got[6], std::byte { 'J' });
        EXPECT_EQ(got[7], std::byte { 'P' });
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, DecodesNikonPreviewSettingsAndAFTuneBlocks)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_preview_settings_and_aftune();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_preview_0", 0x0103));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 6U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_preview_0", 0x0202));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x1234U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikonsettings_main_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 6400U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikonsettings_main_0", 0x0046));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U8);
        EXPECT_EQ(e.value.data.u64, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_aftune_0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I8);
        EXPECT_EQ(e.value.count, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_aftune_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::I8);
        EXPECT_EQ(e.value.count, 1U);
        EXPECT_TRUE(any(e.flags, EntryFlags::Derived));
    }
}

TEST(MakerNoteDecode, DecodesNikonColorBalanceCBlock)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_colorbalancec_0104();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_colorbalancec_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Text);
        EXPECT_EQ(
            std::string_view(reinterpret_cast<const char*>(
                                 store.arena().span(e.value.data.span).data()),
                             store.arena().span(e.value.data.span).size()),
            std::string_view("0104"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_colorbalancec_0", 0x0020));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Scalar);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 200U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_colorbalancec_0", 0x0038));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Array);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U32);
        ASSERT_EQ(e.value.count, 4U);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        uint32_t v0 = 0;
        uint32_t v3 = 0;
        ASSERT_TRUE(read_u32le_at(raw, 0, &v0));
        ASSERT_TRUE(read_u32le_at(raw, 12, &v3));
        EXPECT_EQ(v0, 888U);
        EXPECT_EQ(v3, 792U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_colorbalancec_0", 0x0114));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Array);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U32);
        ASSERT_EQ(e.value.count, 4U);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        uint32_t v0 = 0;
        uint32_t v1 = 0;
        uint32_t v2 = 0;
        uint32_t v3 = 0;
        ASSERT_TRUE(read_u32le_at(raw, 0, &v0));
        ASSERT_TRUE(read_u32le_at(raw, 4, &v1));
        ASSERT_TRUE(read_u32le_at(raw, 8, &v2));
        ASSERT_TRUE(read_u32le_at(raw, 12, &v3));
        EXPECT_EQ(v0, 842U);
        EXPECT_EQ(v1, 512U);
        EXPECT_EQ(v2, 513U);
        EXPECT_EQ(v3, 818U);
    }
}

TEST(MakerNoteDecode, DecodesNikonAfInfo2Version0101Layout)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_afinfo2_0101();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(
        store.find_all(exif_key("mk_nikon_afinfo2v0101_0", 0x0014)).empty());
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_afinfo2v0101_0", 0x004a));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Scalar);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 120U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikon_afinfo2v0101_0", 0x0030));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Bytes);
        EXPECT_EQ(e.value.count, 7U);
    }
}

TEST(MakerNoteDecode, DecodesNikonAfInfo2Version0301Into0300Table)
{
    const std::vector<std::byte> mn = make_nikon_makernote_with_afinfo2_0301();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Nikon",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_afinfo2v0300_0", 0x0000)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_afinfo2v0300_0", 0x002a)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_afinfo2v0300_0", 0x002c)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_afinfo2v0300_0", 0x002e)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_afinfo2v0300_0", 0x0031)).size(),
              1U);
    EXPECT_EQ(store.find_all(exif_key("mk_nikon_afinfo2v0300_0", 0x0032)).size(),
              1U);
}

TEST(MakerNoteDecode, MarksNikonSettings0001PlaceholderForD780)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x0001, 33U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D780", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ISOAutoHiLimit"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x0001"));
}

TEST(MakerNoteDecode, LeavesNikonSettings0001CanonicalForD6)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x0001, 37U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D6", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ISOAutoHiLimit"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ISOAutoHiLimit"));
}

TEST(MakerNoteDecode, MarksNikonSettings001DPlaceholderForD780ButNotZ5)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x001D, 1U);

    {
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D780",
                                                      mn);

        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote   = true;
        const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds,
                                                      options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

        store.finalize();
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikonsettings_main_0", 0x001D));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(e.origin.name_context_kind,
                  EntryNameContextKind::NikonSettingsMain);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("NikonSettings_0x001d"));
    }

    {
        const std::vector<std::byte> tiff
            = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 5", mn);

        MetaStore store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote   = true;
        const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds,
                                                      options);
        EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

        store.finalize();
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nikonsettings_main_0", 0x001D));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("AF-CPrioritySel"));
    }
}

TEST(MakerNoteDecode, MarksNikonSettings0001PlaceholderForZ5)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x0001, 33U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 5", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x0001"));
}

TEST(MakerNoteDecode, MarksNikonSettings0001PlaceholderForZ30)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x0001, 33U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 30", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x0001"));
}

TEST(MakerNoteDecode, MarksNikonSettings001DPlaceholderForD850)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x001D, 1U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D850", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x001D));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x001d"));
}

TEST(MakerNoteDecode, MarksNikonSettings001DPlaceholderForZ30)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x001D, 1U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 30", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x001D));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x001d"));
}

TEST(MakerNoteDecode, RenamesNikonSettingsMovieButtonsForZ5)
{
    const std::vector<std::byte> mn1
        = make_nikon_makernote_with_single_settings_long_tag(0x00B1, 9U);
    const std::vector<std::byte> tiff1
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 5", mn1);

    MetaStore store1;
    std::array<ExifIfdRef, 8> ifds1 {};
    ExifDecodeOptions options1;
    options1.decode_makernote   = true;
    const ExifDecodeResult res1 = decode_exif_tiff(tiff1, store1, ifds1,
                                                   options1);
    EXPECT_EQ(res1.status, ExifDecodeStatus::Ok);

    store1.finalize();
    const std::span<const EntryId> ids1 = store1.find_all(
        exif_key("mk_nikonsettings_main_0", 0x00B1));
    ASSERT_EQ(ids1.size(), 1U);
    const Entry& e1 = store1.entry(ids1[0]);
    EXPECT_TRUE(any(e1.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e1.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e1.origin.name_context_variant, 2U);
    EXPECT_EQ(exif_entry_name(store1, e1, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("MovieFunc1Button"));

    const std::vector<std::byte> mn2
        = make_nikon_makernote_with_single_settings_long_tag(0x00B3, 13U);
    const std::vector<std::byte> tiff2
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 5", mn2);

    MetaStore store2;
    std::array<ExifIfdRef, 8> ifds2 {};
    ExifDecodeOptions options2;
    options2.decode_makernote   = true;
    const ExifDecodeResult res2 = decode_exif_tiff(tiff2, store2, ifds2,
                                                   options2);
    EXPECT_EQ(res2.status, ExifDecodeStatus::Ok);

    store2.finalize();
    const std::span<const EntryId> ids2 = store2.find_all(
        exif_key("mk_nikonsettings_main_0", 0x00B3));
    ASSERT_EQ(ids2.size(), 1U);
    const Entry& e2 = store2.entry(ids2[0]);
    EXPECT_TRUE(any(e2.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e2.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e2.origin.name_context_variant, 3U);
    EXPECT_EQ(exif_entry_name(store2, e2, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("MovieFunc2Button"));
}

TEST(MakerNoteDecode, KeepsNikonSettingsMovieButtonsAsPlaceholdersForD850AndZ30)
{
    const std::vector<std::byte> mn1
        = make_nikon_makernote_with_single_settings_long_tag(0x00B1, 9U);
    const std::vector<std::byte> tiff1
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D850", mn1);

    MetaStore store1;
    std::array<ExifIfdRef, 8> ifds1 {};
    ExifDecodeOptions options1;
    options1.decode_makernote   = true;
    const ExifDecodeResult res1 = decode_exif_tiff(tiff1, store1, ifds1,
                                                   options1);
    EXPECT_EQ(res1.status, ExifDecodeStatus::Ok);

    store1.finalize();
    const std::span<const EntryId> ids1 = store1.find_all(
        exif_key("mk_nikonsettings_main_0", 0x00B1));
    ASSERT_EQ(ids1.size(), 1U);
    const Entry& e1 = store1.entry(ids1[0]);
    EXPECT_TRUE(any(e1.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e1.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e1.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store1, e1, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x00b1"));

    const std::vector<std::byte> mn2
        = make_nikon_makernote_with_single_settings_long_tag(0x00B3, 13U);
    const std::vector<std::byte> tiff2
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z 30", mn2);

    MetaStore store2;
    std::array<ExifIfdRef, 8> ifds2 {};
    ExifDecodeOptions options2;
    options2.decode_makernote   = true;
    const ExifDecodeResult res2 = decode_exif_tiff(tiff2, store2, ifds2,
                                                   options2);
    EXPECT_EQ(res2.status, ExifDecodeStatus::Ok);

    store2.finalize();
    const std::span<const EntryId> ids2 = store2.find_all(
        exif_key("mk_nikonsettings_main_0", 0x00B3));
    ASSERT_EQ(ids2.size(), 1U);
    const Entry& e2 = store2.entry(ids2[0]);
    EXPECT_TRUE(any(e2.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e2.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e2.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store2, e2, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x00b3"));
}

TEST(MakerNoteDecode, KeepsNikonSettings010BCanonicalForZfcValue1)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x010B, 1U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON Z fc", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x010B));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("BracketIncrement"));
}

TEST(MakerNoteDecode, MarksNikonSettings0103PlaceholderForD6)
{
    const std::vector<std::byte> mn
        = make_nikon_makernote_with_single_settings_long_tag(0x0103, 3U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Nikon", "NIKON D6", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_nikonsettings_main_0", 0x0103));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::NikonSettingsMain);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("HDMIOutputHDR"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("NikonSettings_0x0103"));
}

TEST(MakerNoteDecode, DecodesNintendoCameraInfoDerivedSubdirectory)
{
    const std::vector<std::byte> mn = make_nintendo_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("Nintendo", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nintendo_camerainfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "3DS1");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nintendo_camerainfo_0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x12345678U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_nintendo_camerainfo_0", 0x0030));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 5U);
    }
}

TEST(MakerNoteDecode, RandomAccessMatchesNintendoCameraInfo)
{
    const std::vector<std::byte> mn = make_nintendo_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("Nintendo", mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_nintendo_camerainfo_0", 0x0008));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(ids[0]).value.data.u64, 0x12345678U);
}

TEST(MakerNoteDecode, DecodesHpType6MakerNote)
{
    const std::vector<std::byte> mn   = make_hp_type6_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("HP", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_hp_type6_0", 0x000c));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::URational);
        EXPECT_EQ(e.value.data.ur.numer, 28U);
        EXPECT_EQ(e.value.data.ur.denom, 10U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_hp_type6_0", 0x0034));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 200U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_hp_type6_0", 0x0058));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "HP-12345");
    }
}

TEST(MakerNoteDecode, DecodesPhaseOneMakerNoteAsClassicIfd)
{
    const std::vector<std::byte> mn = make_phaseone_makernote_main();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Phase One A/S", "IQ180", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_phaseone0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_phaseone0", 0x0105));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 35U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_phaseone_sensorcalibration_0", 0x0400));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 7U);
    }
}


TEST(MakerNoteDecode, DecodesLeafCredoIiqMakerNoteAsPhaseOne)
{
    const std::vector<std::byte> mn = make_phaseone_makernote_main();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Leaf", "Credo 40", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_phaseone0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 1U);
    }
    EXPECT_TRUE(store.find_all(exif_key("mk_kodak_type9_0", 0x000c)).empty());
}


TEST(MakerNoteDecode, DecodesAppleMakerNoteWithBigEndianIfdAtOffset14)
{
    const std::vector<std::byte> mn   = make_apple_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Apple",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_apple0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 17U);
}

TEST(MakerNoteDecode, DecodesAppleMakerNoteWithMixedValueKinds)
{
    const std::vector<std::byte> mn   = make_apple_makernote_extended();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("Apple",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_apple0", 0x0007));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_apple0", 0x0008));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "HELLO");
    }
}

TEST(MakerNoteDecode, RelocatesOnlyFullyPackedPrivateRationals)
{
    // A directory, its optional next link, then three rationals. The
    // directory stores them out of order. The middle value must abut
    // its neighbors. A gap or an overlap defeats local reconstruction.
    for (const uint32_t prefix : { 0U, 8U, 12U }) {
        SCOPED_TRACE(prefix);
        const std::string_view make = prefix == 0U ? "FLIR" : "Panasonic";
        const std::string_view name = prefix == 0U ? "mk_flir0"
                                                   : "mk_panasonic0";
        std::vector<std::byte> note;
        if (prefix)
            append_bytes(&note, prefix == 8U ? "LEICA" : "Panasonic");
        note.resize(prefix);
        append_u16le(&note, 3U);
        for (uint16_t tag = 0x0311U; tag <= 0x0313U; ++tag)
            append_classic_ifd_entry_le(&note, tag, 5U, 1U, 0U);
        if (prefix != 12U)
            append_u32le(&note, 0U);
        const auto payload = static_cast<uint32_t>(note.size());
        for (uint32_t i = 0U; i < 3U; ++i) {
            append_u32le(&note, i + 1U);
            append_u32le(&note, 50U + i);
        }
        auto tiff            = make_test_tiff_with_makernote(make, note);
        const auto root      = static_cast<uint32_t>(tiff.size() - note.size());
        const uint32_t first = prefix == 8U ? payload - prefix : root - 12U;
        write_u32le_at(&tiff, root + prefix + 22U, first);
        write_u32le_at(&tiff, root + prefix + 34U, first + 16U);
        for (const uint32_t middle : { 8U, 6U, 10U }) {
            SCOPED_TRACE(middle);
            write_u32le_at(&tiff, root + prefix + 10U, first + middle);
            for (const bool callback : { false, true }) {
                SCOPED_TRACE(callback);
                MetaStore store;
                ExifDecodeOptions opts;
                opts.decode_makernote = true;
                if (callback) {
                    const auto result
                        = decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                          store);
                    ASSERT_TRUE(result.complete());
                    ASSERT_EQ(result.decode.status, ExifDecodeStatus::Ok);
                } else {
                    ASSERT_EQ(decode_exif_tiff(tiff, store, {}, opts).status,
                              ExifDecodeStatus::Ok);
                }
                store.finalize();
                const Entry* value = find_entry(store, name, 0x0311U);
                ASSERT_NE(value, nullptr);
                EXPECT_EQ(value->maker_note_record, root + prefix + 2U);
                EXPECT_EQ(value->origin.maker_note_offset,
                          middle == 8U ? root + payload + middle
                                       : first + middle);
                if (middle == 8U) {
                    EXPECT_EQ(value->value.data.ur.denom, 51U);
                }
            }
        }
    }
}


TEST(MakerNoteDecode, LeicaCallbackIgnoresPaddingWhenRankingDirectories)
{
    std::vector<std::byte> note;
    append_bytes(&note, "LEICA");
    note.resize(8U);
    append_u16le(&note, 2U);
    append_classic_ifd_entry_le(&note, 1U, 3U, 1U, 7U);
    append_classic_ifd_entry_le(&note, 2U, 3U, 1U, 8U);
    append_u32le(&note, 0U);

    // A count followed by zero padding does not form a six-row IFD.
    append_u16le(&note, 6U);
    note.resize(note.size() + 6U * 12U + 4U);
    const auto tiff = make_test_tiff_with_makernote("LEICA", note);
    MetaStore span;
    MetaStore callback;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    ASSERT_EQ(decode_exif_tiff(tiff, span, {}, options).status,
              ExifDecodeStatus::Ok);
    const auto result
        = decode_makernote_callback_with_poisoned_scratch(tiff, callback);
    ASSERT_TRUE(result.complete());
    ASSERT_EQ(result.decode.status, ExifDecodeStatus::Ok);
    for (MetaStore* store : { &span, &callback }) {
        store->finalize();
        for (uint16_t tag = 1U; tag <= 2U; ++tag) {
            const Entry* field = find_entry(*store, "mk_panasonic0", tag);
            ASSERT_NE(field, nullptr);
            ASSERT_EQ(field->value.kind, MetaValueKind::Scalar);
            EXPECT_EQ(field->value.data.u64, 6U + tag);
        }
        EXPECT_EQ(find_entry(*store, "mk_panasonic0", 0U), nullptr);
    }
}


TEST(MakerNoteDecode, PanasonicNullSerialNeverUsesOuterTiffHeader)
{
    std::vector<std::byte> note;
    append_bytes(&note, "Panasonic");
    note.resize(12U);
    append_u16le(&note, 3U);
    append_classic_ifd_entry_le(&note, 0x0001U, 3U, 1U, 0U);
    append_classic_ifd_entry_le(&note, 0x0025U, 7U, 16U, 0U);
    append_classic_ifd_entry_le(&note, 0x0033U, 3U, 1U, 1U);
    append_u32le(&note, 0U);
    auto tiff         = make_test_tiff_with_makernote("Panasonic", note);
    const auto root   = tiff.size() - note.size();
    const auto serial = static_cast<uint32_t>(tiff.size());
    append_bytes(&tiff, "0123456789ABCDEF");
    for (const uint32_t off : { 0U, serial }) {
        SCOPED_TRACE(off);
        write_u32le_at(&tiff, root + 34U, off);
        for (const bool callback : { false, true }) {
            MetaStore store;
            ExifDecodeOptions options;
            options.decode_makernote = true;
            if (callback) {
                const auto result
                    = decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                      store);
                ASSERT_TRUE(result.complete());
                ASSERT_EQ(result.decode.status, ExifDecodeStatus::Ok);
            } else {
                ASSERT_EQ(decode_exif_tiff(tiff, store, {}, options).status,
                          ExifDecodeStatus::Ok);
            }
            store.finalize();
            const Entry* field = find_entry(store, "mk_panasonic0", 0x0025U);
            ASSERT_NE(field, nullptr);
            EXPECT_EQ(any(field->flags, EntryFlags::Unreadable), off == 0U);
            EXPECT_EQ(field->origin.wire_count, 16U);
            EXPECT_EQ(field->origin.maker_note_offset, off);
            EXPECT_EQ(field->value.count, off ? 16U : 0U);
            const Entry* scalar = find_entry(store, "mk_panasonic0", 1U);
            ASSERT_NE(scalar, nullptr);
            EXPECT_EQ(scalar->value.kind, MetaValueKind::Scalar);
            EXPECT_EQ(scalar->value.data.u64, 0U);
        }
    }
}


TEST(MakerNoteDecode, DecodesFlirMakerNoteClassicIfd)
{
    const std::vector<std::byte> mn   = make_flir_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("FLIR",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_flir0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.data.u64, 99U);
}

TEST(MakerNoteDecode, RandomAccessMatchesFlirClassicIfd)
{
    const std::vector<std::byte> mn   = make_flir_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("FLIR",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback_with_poisoned_scratch(
            tiff, callback_store, 256U, 16U, 16U);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_GT(callback_result.input.requests_issued, 1U);
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    span_store.finalize();
    callback_store.finalize();
    const std::span<const EntryId> span_ids = span_store.find_all(
        exif_key("mk_flir0", 0x0001));
    const std::span<const EntryId> ids = callback_store.find_all(
        exif_key("mk_flir0", 0x0001));
    ASSERT_EQ(span_ids.size(), 1U);
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(span_store.entry(span_ids[0]).value.data.u64,
              callback_store.entry(ids[0]).value.data.u64);
    EXPECT_EQ(callback_store.entry(ids[0]).value.data.u64, 99U);
}


TEST(MakerNoteDecode, DecodesOlympusMakerNoteWithOuterTiffOffsets)
{
    std::vector<std::byte> mn = make_olympus_makernote();

    const std::string_view make   = "OLYMPUS";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const uint32_t value_off_abs  = maker_note_off
                                   + static_cast<uint32_t>(mn.size());

    // Patch the out-of-line value offset in the MakerNote entry.
    // Layout: header(8) + entry_count(2) + tag(2) + type(2) + count(4) = 18.
    write_u32le_at(&mn, 18U, value_off_abs);

    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    append_u32le(&tiff, 1);
    append_u32le(&tiff, 2);
    append_u32le(&tiff, 3);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_olympus0", 0x0200));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Array);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
    EXPECT_EQ(e.value.count, 3U);
}

TEST(MakerNoteDecode, RandomAccessDecodesOlympusOuterTiffRelativeValues)
{
    std::vector<std::byte> mn       = make_olympus_makernote();
    const std::string_view make     = "OLYMPUS";
    const uint32_t maker_note_off   = 57U + static_cast<uint32_t>(make.size());
    const uint32_t value_offset_abs = maker_note_off
                                      + static_cast<uint32_t>(mn.size());
    write_u32le_at(&mn, 18U, value_offset_abs);

    std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
    append_u32le(&tiff, 1U);
    append_u32le(&tiff, 2U);
    append_u32le(&tiff, 3U);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_olympus0", 0x0200));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Array);
    EXPECT_EQ(store.entry(ids[0]).value.count, 3U);
}

TEST(MakerNoteDecode, DecodesOlympusMakerNoteWithOlympusSignatureSubIfdOffsets)
{
    const std::vector<std::byte> mn = make_olympus_makernote_olympus_signature();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OLYMPUS",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 16> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_olympus_main_0", 0x0201));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 2U);
}

TEST(MakerNoteDecode, RandomAccessDecodesOlympusRelativeSubIfd)
{
    const std::vector<std::byte> mn = make_olympus_makernote_olympus_signature();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OLYMPUS",
                                                                      mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_olympus_main_0", 0x0201));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 2U);
}

TEST(MakerNoteDecode, JpegReservesOnlyIndependentOlympusIdentifiers)
{
    constexpr uint32_t note_at = 192U;
    constexpr uint32_t name_at = 100U;
    constexpr uint32_t id_at   = 106U;
    // The second EXIF row and a later thumbnail may claim the same bytes.
    enum class Owner { None, Serial, Directory, Thumbnail, ManyRanges };
    for (const Owner owner : { Owner::None, Owner::Serial, Owner::Directory,
                               Owner::Thumbnail, Owner::ManyRanges }) {
        SCOPED_TRACE(static_cast<int>(owner));
        std::vector<std::byte> note;
        append_bytes(&note, "OLYMP");
        note.resize(8U);
        append_u16le(&note, 2U);
        append_classic_ifd_entry_le(&note, 0x0207U, 2U, 6U, name_at);
        append_classic_ifd_entry_le(&note, 0x0209U, 7U, 32U,
                                    owner == Owner::Directory ? 46U : id_at);
        append_u32le(&note, 0U);
        auto tiff = make_test_tiff_with_makernote("OLYMPUS", note, true);
        const auto old_start = tiff.size() - note.size();
        tiff.resize(old_start);
        write_u32le_at(&tiff, old_start - 20U, note_at);
        write_u16le_at(&tiff, old_start - 16U, 0xA431U);
        write_u16le_at(&tiff, old_start - 14U, 2U);
        write_u32le_at(&tiff, old_start - 12U, 32U);
        write_u32le_at(&tiff, old_start - 8U,
                       owner == Owner::Serial ? id_at : 144U);
        tiff.resize(note_at);
        std::memcpy(tiff.data() + name_at, "TYPE1", 6U);
        std::memset(tiff.data() + id_at, 0x5a, 31U);
        std::memset(tiff.data() + 144U, 0x53, 31U);
        tiff[180U] = std::byte { 0xBA };
        tiff.insert(tiff.end(), note.begin(), note.end());
        if (owner == Owner::Thumbnail) {
            write_u32le_at(&tiff, 34U, static_cast<uint32_t>(tiff.size()));
            append_u16le(&tiff, 2U);
            append_classic_ifd_entry_le(&tiff, 0x0201U, 4U, 1U, id_at + 8U);
            append_classic_ifd_entry_le(&tiff, 0x0202U, 4U, 1U, 16U);
            append_u32le(&tiff, 0U);
        } else if (owner == Owner::ManyRanges) {
            // Exhaust the fixed ownership table without limiting the read.
            write_u32le_at(&tiff, 34U, static_cast<uint32_t>(tiff.size()));
            append_u16le(&tiff, 128U);
            for (uint16_t i = 0U; i < 128U; ++i)
                append_classic_ifd_entry_le(&tiff, 0xC730U, 7U, 8U, 144U);
            append_u32le(&tiff, 0U);
        }
        for (const bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            ExifDecodeOptions opts;
            opts.decode_makernote = true;
            MetaStore source;
            const auto read
                = callback
                      ? decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                        source)
                            .decode
                      : decode_exif_tiff(tiff, source, {}, opts);
            ASSERT_EQ(read.status, ExifDecodeStatus::Ok);
            source.finalize();
            const auto* field = find_entry(source, "mk_olympus0", 0x0209U);
            ASSERT_NE(field, nullptr);
            EXPECT_EQ(field->maker_note_record != 0U, owner == Owner::None);
            // The ordinary value may already be gone before preparation.
            const auto serial = source.find_all(exif_key("exififd", 0xA431U));
            ASSERT_EQ(serial.size(), 1U);
            MetaEdit remove;
            remove.tombstone(serial.front());
            const auto edited = compact(commit(source, std::span(&remove, 1U)));
            PrepareTransferRequest req;
            req.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto prep = prepare_metadata_for_target(edited, req, &bundle);
            ASSERT_EQ(prep.status, TransferStatus::Ok) << prep.message;
            EXPECT_EQ(prep.message.find("earlier TIFF values")
                          == std::string::npos,
                      owner == Owner::None);
            ASSERT_EQ(bundle.blocks.size(), 1U);
            const auto packed = std::span(bundle.blocks[0].payload).subspan(6U);
            ASSERT_GE(packed.size(), note_at + note.size());
            EXPECT_EQ(std::memcmp(packed.data() + note_at, note.data(),
                                  note.size()),
                      0);
            EXPECT_EQ(std::memcmp(packed.data() + name_at,
                                  tiff.data() + name_at, 6U)
                          == 0,
                      owner != Owner::ManyRanges);
            EXPECT_EQ(std::memcmp(packed.data() + id_at, tiff.data() + id_at,
                                  32U)
                          == 0,
                      owner == Owner::None);
            if (owner != Owner::ManyRanges) {
                EXPECT_EQ(packed[180U], std::byte {});
            }
            if (owner != Owner::None)
                continue;
            // Private edits are not permission to write a new identifier.
            const auto id = edited.find_all(exif_key("mk_olympus0", 0x0209U));
            ASSERT_EQ(id.size(), 1U);
            MetaEdit change;
            std::array<std::byte, 32> replacement;
            replacement.fill(std::byte { 0x4a });
            change.set_value(id.front(),
                             make_bytes(change.arena(), replacement));
            const auto modified = commit(edited, std::span(&change, 1U));
            const auto dirty    = prepare_metadata_for_target(modified, req,
                                                              &bundle);
            ASSERT_EQ(dirty.status, TransferStatus::Ok);
            ASSERT_EQ(bundle.blocks.size(), 1U);
            const auto& bytes = bundle.blocks[0].payload;
            EXPECT_EQ(std::search(bytes.begin(), bytes.end(),
                                  replacement.begin(), replacement.end()),
                      bytes.end());
            EXPECT_EQ(std::search(bytes.begin(), bytes.end(),
                                  tiff.begin() + id_at,
                                  tiff.begin() + id_at + 32U),
                      bytes.end());
            for (const bool privacy : { false, true }) {
                req.omit_personal     = privacy;
                req.profile.makernote = privacy ? TransferPolicyAction::Keep
                                                : TransferPolicyAction::Drop;
                const auto drop       = prepare_metadata_for_target(edited, req,
                                                                    &bundle);
                ASSERT_EQ(drop.status, TransferStatus::Ok);
                ASSERT_EQ(bundle.blocks.size(), 1U);
                const auto& payload = bundle.blocks[0].payload;
                EXPECT_EQ(std::search(payload.begin(), payload.end(),
                                      tiff.begin() + id_at,
                                      tiff.begin() + id_at + 32U),
                          payload.end());
            }
        }
    }
}

TEST(MakerNoteDecode, JpegRetainsBigEndianCommentAndSharedEpsonSuffix)
{
    constexpr std::string_view body("UNICODE\0\0G\0r\0\xFC\0\xDF\0e", 18U);
    constexpr uint32_t size   = 512U;
    constexpr uint32_t header = 26U;
    for (const uint16_t type : { uint16_t { 7 }, uint16_t { 2 } }) {
        SCOPED_TRACE(type);
        // The UNDEFINED version is shared with a 512-byte Epson value.
        // The ASCII-labelled version is an ordinary, separate comment.
        const bool shared = type == 7U;
        std::vector<std::byte> note;
        append_bytes(&note, shared ? "EPSON" : "OTHER");
        note.resize(8U);
        append_u16be(&note, 1U);
        append_u16be(&note, 0x020AU);
        append_u16be(&note, 7U);
        append_u32be(&note, size);
        append_u32be(&note, 0U);
        append_u32be(&note, 0U);
        ASSERT_EQ(note.size(), header);
        note.resize(header + size - (shared ? body.size() : 0U),
                    std::byte { 0x19 });
        auto tiff = make_test_tiff_with_makernote_big_endian_parent(
            shared ? "EPSON" : "OTHER", note);
        const auto old_start = static_cast<uint32_t>(tiff.size() - note.size());
        const auto start     = old_start + 12U;
        tiff.insert(tiff.begin() + old_start - 4, 12U, std::byte { 0 });
        write_u16be_at(&tiff, start - 30U, 2U);
        write_u32be_at(&tiff, start - 20U, start);
        write_u32be_at(&tiff, start + 18U, start + header);
        write_u16be_at(&tiff, start - 16U, 0x9286U);
        write_u16be_at(&tiff, start - 14U, type);
        write_u32be_at(&tiff, start - 12U, static_cast<uint32_t>(body.size()));
        write_u32be_at(&tiff, start - 8U, static_cast<uint32_t>(tiff.size()));
        append_bytes(&tiff, body);
        for (const bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            MetaStore store;
            ExifDecodeOptions options;
            options.decode_makernote = true;
            const auto decoded
                = callback
                      ? decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                        store)
                            .decode
                      : decode_exif_tiff(tiff, store, {}, options);
            ASSERT_EQ(decoded.status, ExifDecodeStatus::Ok);
            store.finalize();
            const auto* comment = find_entry(store, "exififd", 0x9286U);
            ASSERT_NE(comment, nullptr);
            EXPECT_TRUE(any(comment->flags, EntryFlags::ValueBigEndian));
            PrepareTransferRequest request;
            request.include_xmp_app1 = false;
            PreparedTransferBundle bundle;
            const auto prepared = prepare_metadata_for_target(store, request,
                                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
            ASSERT_EQ(bundle.blocks.size(), 1U);
            const auto packed
                = std::span(bundle.blocks.front().payload).subspan(6U);
            if (shared) {
                ASSERT_GE(packed.size(), start + header + size);
                EXPECT_EQ(std::memcmp(packed.data() + start + header,
                                      tiff.data() + start + header, size),
                          0);
            }
            MetaStore reread;
            ASSERT_EQ(decode_exif_tiff(packed, reread, {}, options).status,
                      ExifDecodeStatus::Ok);
            reread.finalize();
            const auto* output = find_entry(reread, "exififd", 0x9286U);
            ASSERT_NE(output, nullptr);
            const auto bytes = reread.arena().span(output->value.data.span);
            ASSERT_EQ(bytes.size(), body.size());
            EXPECT_EQ(std::memcmp(bytes.data(), body.data(), body.size()), 0);
        }
    }
}

TEST(MakerNoteDecode, JpegSharesEpsonCommentAndKeepsMissingValuesUnreadable)
{
    constexpr uint32_t tail = 49U;
    constexpr uint32_t size = 512U;
    std::vector<std::byte> note;
    append_bytes(&note, "EPSON");
    note.resize(8U);
    append_u16le(&note, 3U);
    append_classic_ifd_entry_le(&note, 0x020AU, 7U, size, 0U);
    append_classic_ifd_entry_le(&note, 0x020DU, 2U, 6U, 0U);
    append_classic_ifd_entry_le(&note, 0x0300U, 5U, 1U, 0U);
    append_u32le(&note, 0U);
    const auto header = static_cast<uint32_t>(note.size());
    note.resize(header + size - tail, std::byte { 0x19 });
    auto tiff        = make_test_tiff_with_makernote("EPSON", note, true);
    const auto end   = static_cast<uint32_t>(tiff.size());
    const auto start = end - static_cast<uint32_t>(note.size());
    write_u32le_at(&tiff, start + 18U, start + header);
    write_u32le_at(&tiff, start + 30U, end + tail);
    write_u32le_at(&tiff, start + 42U, end + tail + 14U);
    write_u16le_at(&tiff, start - 16U, 0x9286U);
    write_u32le_at(&tiff, start - 12U, tail);
    write_u32le_at(&tiff, start - 8U, end);
    tiff.resize(end + 8U);
    tiff.resize(end + tail, std::byte { 0x35 });
    for (const bool callback : { false, true }) {
        SCOPED_TRACE(callback);
        ExifDecodeOptions opts;
        opts.decode_makernote = true;
        MetaStore store;
        const auto read
            = callback
                  ? decode_makernote_callback_with_poisoned_scratch(tiff, store)
                        .decode
                  : decode_exif_tiff(tiff, store, {}, opts);
        ASSERT_EQ(read.status, ExifDecodeStatus::Malformed);
        store.finalize();
        const auto ids = store.find_all(exif_key("exififd", 0x9286U));
        ASSERT_EQ(ids.size(), 1U);
        PrepareTransferRequest req;
        req.include_xmp_app1 = false;
        PreparedTransferBundle bundle;
        const auto prep = prepare_metadata_for_target(store, req, &bundle);
        ASSERT_EQ(prep.status, TransferStatus::Ok) << prep.message;
        EXPECT_NE(prep.message.find("unreadable external JPEG MakerNote values"),
                  std::string::npos);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        const auto packed = std::span(bundle.blocks[0].payload).subspan(6U);
        ASSERT_EQ(packed.size(), tiff.size());
        EXPECT_EQ(std::memcmp(packed.data() + start, tiff.data() + start,
                              tiff.size() - start),
                  0);
        MetaStore reread;
        EXPECT_EQ(decode_exif_tiff(packed, reread, {}, opts).status,
                  ExifDecodeStatus::Malformed);
        reread.finalize();
        for (const uint16_t tag : { uint16_t(0x020DU), uint16_t(0x0300U) }) {
            const auto* field = find_entry(reread, "mk_olympus0", tag);
            ASSERT_NE(field, nullptr);
            EXPECT_TRUE(any(field->flags, EntryFlags::Unreadable));
        }
        for (const bool erase : { false, true }) {
            MetaEdit edit;
            if (erase) {
                edit.tombstone(ids.front());
            } else {
                std::array<std::byte, tail> fresh {};
                fresh[8U] = std::byte { 0x52 };
                edit.set_value(ids.front(), make_bytes(edit.arena(), fresh));
            }
            const auto edited = compact(commit(store, std::span(&edit, 1U)));
            const auto result = prepare_metadata_for_target(edited, req,
                                                            &bundle);
            ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
            ASSERT_EQ(bundle.blocks.size(), 1U);
            const auto& payload = bundle.blocks[0].payload;
            EXPECT_EQ(std::search(payload.begin(), payload.end(),
                                  tiff.begin() + end, tiff.end()),
                      payload.end());
        }
        // Extending the comment would make the missing software and
        // rational fields read data from the replacement comment.
        std::array<std::byte, tail + 24U> longer {};
        MetaEdit extend;
        extend.set_value(ids.front(), make_bytes(extend.arena(), longer));
        const auto larger  = commit(store, std::span(&extend, 1U));
        const auto refused = prepare_metadata_for_target(larger, req, &bundle);
        EXPECT_EQ(refused.status, TransferStatus::Unsupported)
            << refused.message;
        EXPECT_EQ(refused.code, PrepareTransferCode::ExifPackFailed);
        EXPECT_NE(refused.message.find("unreadable JPEG MakerNote"),
                  std::string::npos);
        EXPECT_TRUE(bundle.blocks.empty());
        req.profile.makernote = TransferPolicyAction::Drop;
        const auto dropped = prepare_metadata_for_target(larger, req, &bundle);
        ASSERT_EQ(dropped.status, TransferStatus::Ok) << dropped.message;
        ASSERT_EQ(bundle.blocks.size(), 1U);
        MetaStore redacted;
        ASSERT_EQ(
            decode_exif_tiff(std::span(bundle.blocks[0].payload).subspan(6U),
                             redacted, {}, opts)
                .status,
            ExifDecodeStatus::Ok);
        redacted.finalize();
        EXPECT_EQ(find_entry(redacted, "exififd", 0x927CU), nullptr);
        const auto* kept = find_entry(redacted, "exififd", 0x9286U);
        ASSERT_NE(kept, nullptr);
        EXPECT_EQ(kept->value.count, longer.size());
    }
}

TEST(MakerNoteDecode, JpegReportsUnreadableEpsonOuterValues)
{
    std::vector<std::byte> note;
    append_bytes(&note, "EPSON");
    note.resize(8U);
    append_u16le(&note, 1U);
    append_classic_ifd_entry_le(&note, 0x0300U, 5U, 1U, 0U);
    append_u32le(&note, 0U);
    auto tiff       = make_test_tiff_with_makernote("EPSON", note);
    const auto root = tiff.size() - note.size();
    write_u32le_at(&tiff, root + 18U, static_cast<uint32_t>(tiff.size()));
    for (const bool readable : { false, true }) {
        SCOPED_TRACE(readable);
        if (readable) {
            append_u32le(&tiff, 1U);
            append_u32le(&tiff, 15U);
        }
        for (const bool callback : { false, true }) {
            SCOPED_TRACE(callback);
            MetaStore store;
            ExifDecodeOptions options;
            options.decode_makernote = true;
            const auto result
                = callback
                      ? decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                        store)
                            .decode
                      : decode_exif_tiff(tiff, store, {}, options);
            ASSERT_EQ(result.status, readable ? ExifDecodeStatus::Ok
                                              : ExifDecodeStatus::Malformed);
            store.finalize();
            const Entry* field = find_entry(store, "mk_olympus0", 0x0300U);
            ASSERT_NE(field, nullptr);
            EXPECT_EQ(any(field->flags, EntryFlags::Unreadable), !readable);
            PrepareTransferRequest request;
            request.include_xmp_app1   = false;
            request.include_icc_app2   = false;
            request.include_iptc_app13 = false;
            PreparedTransferBundle bundle;
            const auto prepared = prepare_metadata_for_target(store, request,
                                                              &bundle);
            ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
            constexpr std::string_view warning
                = "unreadable external JPEG MakerNote values";
            EXPECT_EQ(prepared.message.find(warning) != std::string::npos,
                      !readable);
            bool warned = false;
            for (const auto& decision : bundle.policy_decisions) {
                if (decision.subject == TransferPolicySubject::MakerNote)
                    warned = decision.message.find(warning)
                             != std::string::npos;
            }
            EXPECT_EQ(warned, !readable);
            request.omit_personal = true;
            const auto filtered   = prepare_metadata_for_target(store, request,
                                                                &bundle);
            EXPECT_EQ(filtered.status, TransferStatus::Ok);
            EXPECT_EQ(filtered.message.find(warning), std::string::npos);
        }
    }
}


TEST(MakerNoteDecode, JpegRebuildsOnlyOwnedOlympusRelativeDirectories)
{
    // The value of 0x927c stops just before Equipment. The child rows,
    // their external values and a trailing unrelated string share APP1.
    for (const bool om_system : { false, true }) {
        SCOPED_TRACE(om_system);
        const auto put16 = om_system ? append_u16be : append_u16le;
        const auto put32 = om_system ? append_u32be : append_u32le;
        std::vector<std::byte> root;
        append_bytes(&root, om_system ? "OM SYSTEM" : "OLYMPUS");
        root.resize(om_system ? 12U : 8U);
        append_bytes(&root, om_system ? "MM" : "II");
        put16(&root, 3U);
        const uint32_t relative = static_cast<uint32_t>(root.size()) + 18U;
        put16(&root, 1U);
        put16(&root, 0x2010U);
        put16(&root, om_system ? 13U : 4U);
        put32(&root, 1U);
        put32(&root, relative);
        put32(&root, 0U);
        ASSERT_EQ(root.size(), relative);

        for (const bool gap : { false, true }) {
            SCOPED_TRACE(gap);
            auto tiff          = make_test_tiff_with_makernote("OLYMPUS", root);
            const size_t child = tiff.size();
            put16(&tiff, 3U);
            put16(&tiff, 0x0100U);
            put16(&tiff, 2U);
            put32(&tiff, 6U);
            put32(&tiff, relative + (gap ? 44U : 42U));
            put16(&tiff, 0x0101U);
            put16(&tiff, 3U);
            put32(&tiff, 1U);
            put16(&tiff, 55U);
            put16(&tiff, 0xCCCCU);  // untouched inline padding is private
            put16(&tiff, 0x0103U);
            put16(&tiff, 5U);
            put32(&tiff, 1U);
            put32(&tiff, relative + (gap ? 50U : 48U));
            put32(&tiff, 0U);
            if (gap)
                put16(&tiff, 0xFFFFU);
            append_bytes(&tiff, "ABCDE");
            tiff.push_back(std::byte {});
            put32(&tiff, 1U);
            put32(&tiff, 125U);
            const size_t end = tiff.size();
            append_bytes(&tiff, "unrelated TIFF value");

            for (const bool callback : { false, true }) {
                SCOPED_TRACE(callback);
                MetaStore store;
                ExifDecodeOptions decode;
                decode.decode_makernote = true;
                if (callback) {
                    const auto read
                        = decode_makernote_callback_with_poisoned_scratch(tiff,
                                                                          store);
                    ASSERT_TRUE(read.complete());
                    ASSERT_EQ(read.decode.status, ExifDecodeStatus::Ok);
                } else {
                    ASSERT_EQ(decode_exif_tiff(tiff, store, {}, decode).status,
                              ExifDecodeStatus::Ok);
                }
                store.finalize();
                constexpr std::string_view equipment = "mk_olympus_equipment_0";
                const auto ids = store.find_all(exif_key(equipment, 0x0103U));
                ASSERT_EQ(ids.size(), 1U);
                const Entry& rational = store.entry(ids.front());
                EXPECT_EQ(rational.maker_note_record, child + 26U);
                EXPECT_EQ(rational.origin.maker_note_offset, end - 8U);
                EXPECT_EQ(rational.value.data.ur.denom, 125U);

                PrepareTransferRequest request;
                request.include_xmp_app1   = false;
                request.include_iptc_app13 = false;
                request.include_icc_app2   = false;
                PreparedTransferBundle bundle;
                const auto prepared
                    = prepare_metadata_for_target(store, request, &bundle);
                ASSERT_EQ(prepared.status, TransferStatus::Ok)
                    << prepared.message;
                ASSERT_EQ(bundle.blocks.size(), 1U);
                const auto payload
                    = std::span(bundle.blocks.front().payload).subspan(6U);
                EXPECT_EQ(prepared.message.find(
                              "external JPEG MakerNote directories")
                              != std::string::npos,
                          gap);
                ASSERT_GE(payload.size(), child);
                EXPECT_TRUE(std::equal(root.begin(), root.end(),
                                       payload.begin()
                                           + static_cast<std::ptrdiff_t>(
                                               child - relative)));
                if (gap) {
                    EXPECT_LT(payload.size(), end);
                    continue;
                }
                ASSERT_EQ(payload.size(), end);
                EXPECT_EQ(payload[child + 24U], std::byte {});
                EXPECT_EQ(payload[child + 25U], std::byte {});
                MetaStore reread;
                ASSERT_EQ(decode_exif_tiff(payload, reread, {}, decode).status,
                          ExifDecodeStatus::Ok);
                reread.finalize();
                const auto values = reread.find_all(
                    exif_key(equipment, 0x0103U));
                ASSERT_EQ(values.size(), 1U);
                EXPECT_EQ(reread.entry(values[0]).value.data.ur.denom, 125U);
                const auto text = reread.find_all(exif_key(equipment, 0x0100U));
                ASSERT_EQ(text.size(), 1U);
                EXPECT_TRUE(
                    arena_string(reread.arena(), reread.entry(text[0]).value)
                        .starts_with("ABCDE"));
                const auto scalar = reread.find_all(
                    exif_key(equipment, 0x0101U));
                ASSERT_EQ(scalar.size(), 1U);
                EXPECT_EQ(reread.entry(scalar[0]).value.data.u64, 55U);

                request.omit_personal = true;
                ASSERT_EQ(
                    prepare_metadata_for_target(store, request, &bundle).status,
                    TransferStatus::Ok);
                for (const auto& block : bundle.blocks) {
                    EXPECT_EQ(std::search(block.payload.begin(),
                                          block.payload.end(), root.begin(),
                                          root.end()),
                              block.payload.end());
                }
            }
        }
    }
}

TEST(MakerNoteDecode, IgnoresOlympusSignatureSubIfdOffsetWithoutEntryCountBytes)
{
    std::vector<std::byte> mn = make_olympus_makernote_olympus_signature();
    ASSERT_GE(mn.size(), 26U);
    write_u32le_at(&mn, 22U, static_cast<uint32_t>(mn.size() - 1U));

    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OLYMPUS",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 16> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_TRUE(store.find_all(exif_key("mk_olympus_main_0", 0x0201)).empty());
}

TEST(MakerNoteDecode, DecodesOlympusOmSystemMakerNoteNestedSubIfds)
{
    const std::vector<std::byte> mn
        = make_olympus_makernote_omsystem_nested_subifds();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OMDS",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 16> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_equipment_0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 7U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_camerasettings_0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_aftargetinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 11U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_subjectdetectinfo_0", 0x000A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 33U);
    }
}

TEST(MakerNoteDecode, RandomAccessDecodesOlympusOmSystemNestedSubIfds)
{
    const std::vector<std::byte> mn
        = make_olympus_makernote_omsystem_nested_subifds();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OMDS",
                                                                      mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_olympus_aftargetinfo_0", 0x0000)).size(),
        1U);
    EXPECT_EQ(store.find_all(exif_key("mk_olympus_subjectdetectinfo_0", 0x000A))
                  .size(),
              1U);
}


TEST(MakerNoteDecode, OlympusNestedWalkHonorsCallerWorkBudget)
{
    const std::vector<std::byte> mn
        = make_olympus_makernote_omsystem_nested_subifds();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OMDS",
                                                                      mn);

    MetaStore control_store;
    ExifDecodeOptions control_options;
    control_options.decode_makernote = true;
    const ExifDecodeResult control   = decode_exif_tiff(tiff, control_store, {},
                                                        control_options);
    ASSERT_EQ(control.status, ExifDecodeStatus::Ok);
    ASSERT_GT(control.decode_work_bytes, 1U);

    ExifDecodeOptions limited_options = control_options;
    limited_options.limits.max_total_decode_work_bytes
        = control.decode_work_bytes - 1U;
    MetaStore limited_store;
    const ExifDecodeResult limited = decode_exif_tiff(tiff, limited_store, {},
                                                      limited_options);
    EXPECT_EQ(limited.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(limited.limit_reason, ExifLimitReason::MaxTotalDecodeWorkBytes);
    EXPECT_LE(limited.decode_work_bytes,
              limited_options.limits.max_total_decode_work_bytes);
}

TEST(MakerNoteDecode, OldOlympusKeepsDistinctFeDirectoriesInBothReaders)
{
    const std::string_view make = "OLYMPUS";
    const uint32_t root         = 57U + static_cast<uint32_t>(make.size());
    std::vector<std::byte> note;
    append_bytes(&note, "OLYMP");
    note.push_back(std::byte { 0 });
    append_u16le(&note, 1U);
    append_u16le(&note, 3U);
    // Two tags reference the same child. Only a distinct offset takes
    // the next index, even when both children contain the same field.
    constexpr uint32_t first = 8U + 2U + 3U * 12U + 4U;
    append_classic_ifd_entry_le(&note, 0x2100U, 4U, 1U, root + first);
    append_classic_ifd_entry_le(&note, 0x2200U, 4U, 1U, root + first);
    append_classic_ifd_entry_le(&note, 0x2300U, 4U, 1U, root + first + 18U);
    append_u32le(&note, 0U);
    ASSERT_EQ(note.size(), first);
    for (const uint32_t value : { 91U, 92U }) {
        append_u16le(&note, 1U);
        append_classic_ifd_entry_le(&note, 0x0200U, 3U, 1U, value);
        append_u32le(&note, 0U);
    }
    const auto tiff = make_test_tiff_with_makernote(make, note);
    MetaStore span;
    MetaStore callback;
    ExifDecodeOptions options;
    options.decode_makernote = true;
    ASSERT_EQ(decode_exif_tiff(tiff, span, {}, options).status,
              ExifDecodeStatus::Ok);
    const auto result
        = decode_makernote_callback_with_poisoned_scratch(tiff, callback);
    ASSERT_TRUE(result.complete());
    ASSERT_EQ(result.decode.status, ExifDecodeStatus::Ok);
    for (MetaStore* store : { &span, &callback }) {
        store->finalize();
        const auto a = store->find_all(
            exif_key("mk_olympus_fetags_0", 0x0200U));
        const auto b = store->find_all(
            exif_key("mk_olympus_fetags_1", 0x0200U));
        ASSERT_EQ(a.size(), 1U);
        ASSERT_EQ(b.size(), 1U);
        EXPECT_EQ(store->entry(a[0]).value.data.u64, 91U);
        EXPECT_EQ(store->entry(b[0]).value.data.u64, 92U);
        EXPECT_EQ(find_entry(*store, "mk_olympus_fetags_2", 0x0200U), nullptr);
    }
}


TEST(MakerNoteDecode, DecodesOlympusOldStyleMakerNoteNestedSubIfds)
{
    const std::string_view make   = "OLYMPUS";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const std::vector<std::byte> mn
        = make_olympus_makernote_oldstyle_nested_subifds(maker_note_off);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 16> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_camerasettings_0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 2U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_aftargetinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 22U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_subjectdetectinfo_0", 0x000A));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 44U);
    }
}

TEST(MakerNoteDecode, DecodesOlympusOmSystemMainSubIfdMatrix)
{
    const std::vector<std::byte> mn
        = make_olympus_makernote_omsystem_main_subifd_matrix();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OMDS",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_equipment_0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 7U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_rawdevelopment_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_rawdevelopment2_0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_imageprocessing_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 5U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_focusinfo_0", 0x0209));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_fetags_0", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 6U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_fetags_1", 0x0100));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 8U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_olympus_rawinfo_0", 0x0614));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 321U);
    }
}


TEST(MakerNoteDecode,
     MarksOlympusFocusInfo1600PlaceholderWhenCameraSettingsAlreadyExposeImageStabilization)
{
    const std::vector<std::byte> mn
        = make_olympus_makernote_omsystem_focusinfo_name_context(true);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OMDS",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_olympus_focusinfo_0", 0x1600));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::OlympusFocusInfo1600);
    EXPECT_EQ(e.origin.name_context_variant, 2U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ImageStabilization"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Olympus_FocusInfo_0x1600"));
}


TEST(MakerNoteDecode,
     MarksOlympusFocusInfo1600SemanticWhenNoSeparateImageStabilizationExists)
{
    const std::vector<std::byte> mn
        = make_olympus_makernote_omsystem_focusinfo_name_context(false);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("OMDS",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_olympus_focusinfo_0", 0x1600));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::OlympusFocusInfo1600);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ImageStabilization"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ImageStabilization"));
}


TEST(MakerNoteDecode, MarksMotorola6420PlaceholderForLegacyXtModels)
{
    const std::vector<std::byte> mn = make_motorola_makernote_custom_rendered();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Motorola", "XT1060", mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_motorola0", 0x6420));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind,
              EntryNameContextKind::MotorolaMain6420);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("CustomRendered"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Motorola_0x6420"));
}


TEST(MakerNoteDecode, LeavesMotorola6420CanonicalForModernModels)
{
    const std::vector<std::byte> mn = make_motorola_makernote_custom_rendered();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("Motorola",
                                                  "motorola edge 50 neo", mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_motorola0", 0x6420));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_FALSE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("CustomRendered"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("CustomRendered"));
}

TEST(MakerNoteDecode, DecodesPanasonicBinarySubDirs)
{
    std::vector<std::byte> mn   = make_panasonic_makernote_with_subdirs();
    const std::string_view make = "Panasonic";
    const uint32_t maker_note_off
        = 57U + static_cast<uint32_t>(make.size());  // see builder layout

    // MakerNote IFD layout:
    // u16(count=3) + 3*12 bytes + u32(next_ifd) = 42 bytes header.
    const uint32_t header_size = 42U;
    const uint32_t facedet_off = maker_note_off + header_size;
    const uint32_t facerec_off = facedet_off + 10U;
    const uint32_t time_off    = facerec_off + 52U;

    // Patch UNDEFINED value offsets to be absolute (outer TIFF-relative).
    write_u32le_at(&mn, 10U, facedet_off);
    write_u32le_at(&mn, 22U, facerec_off);
    write_u32le_at(&mn, 34U, time_off);

    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facedetinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facedetinfo_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v.substr(0, 3), "Bob");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0018));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 4U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0020));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v.substr(0, 2), "25");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_timeinfo_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 123U);
    }
}

TEST(MakerNoteDecode, RandomAccessDecodesPanasonicBinarySubDirs)
{
    std::vector<std::byte> mn     = make_panasonic_makernote_with_subdirs();
    const std::string_view make   = "Panasonic";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const uint32_t facedet_off    = maker_note_off + 42U;
    const uint32_t facerec_off    = facedet_off + 10U;
    const uint32_t time_off       = facerec_off + 52U;
    write_u32le_at(&mn, 10U, facedet_off);
    write_u32le_at(&mn, 22U, facerec_off);
    write_u32le_at(&mn, 34U, time_off);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(
        store.find_all(exif_key("mk_panasonic_facedetinfo_0", 0x0001)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_panasonic_facerecinfo_0", 0x0004)).size(),
        1U);
    EXPECT_EQ(store.find_all(exif_key("mk_panasonic_timeinfo_0", 0x0010)).size(),
              1U);
}

TEST(MakerNoteDecode, DecodesPanasonicType2MakerNote)
{
    const std::vector<std::byte> mn = make_panasonic_type2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("Panasonic", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_type2_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Text);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_type2_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 42U);
    }
}

TEST(MakerNoteDecode, DecodesPanasonicExtendedBinarySubDirs)
{
    std::vector<std::byte> mn = make_panasonic_makernote_with_extended_subdirs(
        false);
    const std::string_view make   = "Panasonic";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const uint32_t header_size    = 42U;
    const uint32_t facedet_off    = maker_note_off + header_size;
    const uint32_t facerec_off    = facedet_off + 42U;
    const uint32_t time_off       = facerec_off + 148U;

    write_u32le_at(&mn, 10U, facedet_off);
    write_u32le_at(&mn, 22U, facerec_off);
    write_u32le_at(&mn, 34U, time_off);

    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facedetinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 5U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facedetinfo_0", 0x0005));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Array);
        ASSERT_EQ(e.value.elem_type, MetaElementType::U16);
        ASSERT_EQ(e.value.count, 4U);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        uint16_t v0 = 0;
        uint16_t v3 = 0;
        ASSERT_TRUE(read_u16le_at(raw, 0, &v0));
        ASSERT_TRUE(read_u16le_at(raw, 6, &v3));
        EXPECT_EQ(v0, 50U);
        EXPECT_EQ(v3, 80U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facedetinfo_0", 0x0011));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        uint16_t v0 = 0;
        uint16_t v3 = 0;
        ASSERT_TRUE(read_u16le_at(raw, 0, &v0));
        ASSERT_TRUE(read_u16le_at(raw, 6, &v3));
        EXPECT_EQ(v0, 170U);
        EXPECT_EQ(v3, 200U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0034));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v.substr(0, 3), "Ana");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0048));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        uint16_t v0 = 0;
        uint16_t v3 = 0;
        ASSERT_TRUE(read_u16le_at(raw, 0, &v0));
        ASSERT_TRUE(read_u16le_at(raw, 6, &v3));
        EXPECT_EQ(v0, 5U);
        EXPECT_EQ(v3, 8U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0050));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v.substr(0, 2), "30");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0064));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v.substr(0, 3), "Eve");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0078));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        uint16_t v0 = 0;
        uint16_t v3 = 0;
        ASSERT_TRUE(read_u16le_at(raw, 0, &v0));
        ASSERT_TRUE(read_u16le_at(raw, 6, &v3));
        EXPECT_EQ(v0, 9U);
        EXPECT_EQ(v3, 12U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0080));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e                       = store.entry(ids[0]);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v.substr(0, 2), "19");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_timeinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        ASSERT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v, "2024:06:27 12:53:52.54");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_timeinfo_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 321U);
    }
}

TEST(MakerNoteDecode, DecodesPanasonicWithTruncatedNextIfdPointer)
{
    std::vector<std::byte> mn = make_panasonic_makernote_with_extended_subdirs(
        true);
    const std::string_view make   = "Panasonic";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const uint32_t header_size    = 38U;
    const uint32_t facedet_off    = maker_note_off + header_size;
    const uint32_t facerec_off    = facedet_off + 42U;
    const uint32_t time_off       = facerec_off + 148U;

    write_u32le_at(&mn, 10U, facedet_off);
    write_u32le_at(&mn, 22U, facerec_off);
    write_u32le_at(&mn, 34U, time_off);

    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();

    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facedetinfo_0", 0x0011));
        ASSERT_EQ(ids.size(), 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_facerecinfo_0", 0x0080));
        ASSERT_EQ(ids.size(), 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_panasonic_timeinfo_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 321U);
    }
}

TEST(MakerNoteDecode, RandomAccessDecodesPanasonicWithTruncatedNextIfdPointer)
{
    std::vector<std::byte> mn = make_panasonic_makernote_with_extended_subdirs(
        true);
    const std::string_view make   = "Panasonic";
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const uint32_t facedet_off    = maker_note_off + 38U;
    const uint32_t facerec_off    = facedet_off + 42U;
    const uint32_t time_off       = facerec_off + 148U;
    write_u32le_at(&mn, 10U, facedet_off);
    write_u32le_at(&mn, 22U, facerec_off);
    write_u32le_at(&mn, 34U, time_off);
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    EXPECT_EQ(store.find_all(exif_key("mk_panasonic0", 0x004E)).size(), 1U);
    EXPECT_EQ(store.find_all(exif_key("mk_panasonic0", 0x0061)).size(), 1U);
    EXPECT_EQ(store.find_all(exif_key("mk_panasonic0", 0x2003)).size(), 1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_panasonic_facedetinfo_0", 0x0011)).size(),
        1U);
    EXPECT_EQ(
        store.find_all(exif_key("mk_panasonic_facerecinfo_0", 0x0080)).size(),
        1U);
    EXPECT_EQ(store.find_all(exif_key("mk_panasonic_timeinfo_0", 0x0010)).size(),
              1U);
}


TEST(MakerNoteDecode, DecodesPentaxMakerNoteWithAocHeaderAndCount)
{
    const std::vector<std::byte> mn   = make_pentax_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("PENTAX",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_pentax0", 0x0001));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
    EXPECT_EQ(e.value.data.u64, 2U);
}

TEST(MakerNoteDecode, DecodesPentaxBinarySubdirectories)
{
    const std::vector<std::byte> mn
        = make_pentax_makernote_with_binary_subdirs();
    std::vector<std::byte> tiff = make_test_tiff_with_makernote("PENTAX", mn);
    // This builder assembles its payload locally. Native AOC offsets on the
    // wire use the containing TIFF origin, so relocate the two external blobs
    // when embedding it. The payload bytes and assertions remain unchanged.
    const size_t note_off = tiff.size() - mn.size();
    ASSERT_LE(note_off, UINT32_MAX);
    for (size_t index : { 2U, 3U }) {
        const size_t field_off = note_off + 8U + index * 12U + 8U;
        uint32_t local_off     = 0U;
        ASSERT_TRUE(read_u32le_at(tiff, field_off, &local_off));
        write_u32le_at(&tiff, field_off,
                       static_cast<uint32_t>(note_off) + local_off);
    }

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_srinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x11U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_srinfo_0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0x44U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_faceinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 3U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_aeinfo2_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("Pentax_0x0001"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Pentax_0x0001"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_aeinfo2_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_aeinfo2_0", 0x0014));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 21U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_shotinfo_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0xA0U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_shotinfo_0", 0x0005));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 0xA5U);
    }
}

TEST(MakerNoteDecode, RoutesPentaxOptio330MakerNoteToType2Ifd)
{
    const std::vector<std::byte> mn = make_pentax_type2_makernote();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("PENTAX", "PENTAX Optio 330",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_type2_0", 0x0001));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("RecordingMode"));
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_type2_0", 0x0005));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("Pentax_Type2_0x0005"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Pentax_Type2_0x0005"));
    }
    EXPECT_TRUE(store.find_all(exif_key("mk_pentax0", 0x0001)).empty());
}

TEST(MakerNoteDecode, RoutesPentaxMakerNoteWithType2SignatureTagsToType2Ifd)
{
    const std::vector<std::byte> mn   = make_pentax_type2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("PENTAX",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax_type2_0", 0x1000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("HometownCityCode"));
    }
    EXPECT_TRUE(store.find_all(exif_key("mk_pentax0", 0x0001)).empty());
}

TEST(MakerNoteDecode, MarksPentax0062PlaceholderForKodakOemFiles)
{
    const std::vector<std::byte> mn = make_pentax_makernote_with_main_0062();
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote("EASTMAN KODAK COMPANY", mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_pentax0", 0x0062));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_TRUE(any(e.flags, EntryFlags::ContextualName));
    EXPECT_EQ(e.origin.name_context_kind, EntryNameContextKind::PentaxMain0062);
    EXPECT_EQ(e.origin.name_context_variant, 1U);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("RawDevelopmentProcess"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Pentax_0x0062"));
}

TEST(MakerNoteDecode, DoesNotExpandPentaxFaceTablesWhenFaceCountIsZero)
{
    const std::vector<std::byte> mn
        = make_pentax_makernote_with_zero_face_tables();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("PENTAX",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax0", 0x0227));
        ASSERT_EQ(ids.size(), 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_pentax0", 0x0228));
        ASSERT_EQ(ids.size(), 1U);
    }
    EXPECT_TRUE(
        store.find_all(exif_key("mk_pentax_facepos_0", 0x0000)).empty());
    EXPECT_TRUE(
        store.find_all(exif_key("mk_pentax_facesize_0", 0x0000)).empty());
}

TEST(MakerNoteDecode, DecodesRicohType2MakerNote)
{
    const std::vector<std::byte> mn   = make_ricoh_type2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("RICOH",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_ricoh_type2_0", 0x0207));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "GRIII");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_ricoh_type2_0", 0x0300));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "RICOH");
    }
}

TEST(MakerNoteDecode, RandomAccessMatchesRicohClassicOffsetBase)
{
    const std::vector<std::byte> mn   = make_ricoh_classic_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("RICOH",
                                                                      mn);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    EXPECT_TRUE(callback_result.complete());
    EXPECT_EQ(callback_result.decode.status, span_result.status);
    EXPECT_EQ(callback_result.decode.entries_decoded,
              span_result.entries_decoded);

    callback_store.finalize();
    const std::span<const EntryId> main_ids = callback_store.find_all(
        exif_key("mk_ricoh0", 0x1001));
    ASSERT_EQ(main_ids.size(), 1U);
    const std::span<const EntryId> derived_ids = callback_store.find_all(
        exif_key("mk_ricoh_imageinfo_0", 0x0005));
    ASSERT_EQ(derived_ids.size(), 1U);
    EXPECT_EQ(callback_store.entry(derived_ids[0]).value.data.u64, 6U);
}


static void
write_ricoh_test_text(std::span<std::byte> tiff, uint32_t off,
                      std::string_view value)
{
    ASSERT_EQ(value.size(), 19U);
    ASSERT_LE(uint64_t(off) + 20U, tiff.size());
    std::memcpy(tiff.data() + off, value.data(), value.size());
    tiff[off + value.size()] = std::byte { 0U };
}

TEST(MakerNoteDecode, RicohPackedSubdirPayloadSelectsMarkerBase)
{
    std::vector<std::byte> maker_note(8U, std::byte { 0 });
    append_u16le(&maker_note, 2U);
    append_classic_ifd_entry_le(&maker_note, 0x2001U, 4U, 1U, 0U);
    append_classic_ifd_entry_le(&maker_note, 0x2001U, 4U, 1U, 0U);
    append_u32le(&maker_note, 0U);

    const uint32_t marker_local = static_cast<uint32_t>(maker_note.size());
    append_bytes(&maker_note, "[Ricoh Camera Info]");
    maker_note.push_back(std::byte { 0 });
    append_u16be(&maker_note, 6U);
    append_u16be(&maker_note, 0x0012U);
    append_u16be(&maker_note, 7U);
    append_u32be(&maker_note, 8U);
    append_u32be(&maker_note, 220U);
    append_u16be(&maker_note, 0x0004U);
    append_u16be(&maker_note, 2U);
    append_u32be(&maker_note, 20U);
    append_u32be(&maker_note, 94U);
    append_u16be(&maker_note, 0x0004U);
    append_u16be(&maker_note, 2U);
    append_u32be(&maker_note, 20U);
    append_u32be(&maker_note, 114U);
    append_u16be(&maker_note, 0x0005U);
    append_u16be(&maker_note, 2U);
    append_u32be(&maker_note, 20U);
    append_u32be(&maker_note, 134U);
    append_u16be(&maker_note, 0x000AU);
    append_u16be(&maker_note, 5U);
    append_u32be(&maker_note, 1U);
    append_u32be(&maker_note, 154U);
    append_u16be(&maker_note, 0x000BU);
    append_u16be(&maker_note, 5U);
    append_u32be(&maker_note, 1U);
    append_u32be(&maker_note, 162U);
    ASSERT_EQ(maker_note.size(), marker_local + 20U + 2U + 6U * 12U);
    append_bytes(&maker_note, "LOCAL-RICOH-TAG4XYZ");
    maker_note.push_back(std::byte { 0 });
    append_bytes(&maker_note, "LOCAL-RICOH-TAG4ALT");
    maker_note.push_back(std::byte { 0 });
    append_bytes(&maker_note, "LOCAL-RICOH-TAG5XYZ");
    maker_note.push_back(std::byte { 0 });
    append_u32be(&maker_note, 3U);
    append_u32be(&maker_note, 2U);
    append_u32be(&maker_note, 5U);
    append_u32be(&maker_note, 4U);
    ASSERT_EQ(maker_note.size(), marker_local + 170U);

    constexpr uint32_t maker_note_off = 330U;
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_large_ifd0_value("RICOH",
                                                             maker_note, 256U);
    const uint32_t marker_off = maker_note_off + marker_local;
    write_u32le_at(&tiff, maker_note_off + 18U, marker_off);
    write_ricoh_test_text(tiff, 94U, "OUTER-RICOH-TAG4XYZ");
    write_ricoh_test_text(tiff, 114U, "OUTER-RICOH-TAG4ALT");
    write_ricoh_test_text(tiff, 134U, "OUTER-RICOH-TAG5XYZ");
    write_u32be_at(&tiff, 154U, 11U);
    write_u32be_at(&tiff, 158U, 3U);
    write_u32be_at(&tiff, 162U, 13U);
    write_u32be_at(&tiff, 166U, 5U);
    for (uint32_t i = 0U; i < 8U; ++i) {
        tiff[220U + i] = std::byte { static_cast<uint8_t>(0xA0U + i) };
    }
    append_bytes(&tiff, "UNRELATED-TRAILING-DATA");
    const uint32_t other_marker_off = static_cast<uint32_t>(tiff.size());
    write_u32le_at(&tiff, maker_note_off + 30U, other_marker_off);
    append_bytes(&tiff, "[Ricoh Camera Info]");
    tiff.push_back(std::byte { 0U });
    append_u16be(&tiff, 1U);
    append_u16be(&tiff, 0x0042U);
    append_u16be(&tiff, 4U);
    append_u32be(&tiff, 1U);
    append_u32be(&tiff, 77U);
    append_u32be(&tiff, 0U);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);
    ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    ASSERT_TRUE(callback_result.complete());
    ASSERT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);

    for (MetaStore* store : { &span_store, &callback_store }) {
        store->finalize();
        const std::span<const EntryId> ids4 = store->find_all(
            exif_key("mk_ricoh_subdir_0", 0x0004U));
        ASSERT_EQ(ids4.size(), 2U);
        for (uint32_t i = 0U; i < ids4.size(); ++i) {
            const Entry& entry = store->entry(ids4[i]);
            EXPECT_EQ(entry.value.kind, MetaValueKind::Text);
            EXPECT_EQ(arena_string(store->arena(), entry.value),
                      i == 0U ? "LOCAL-RICOH-TAG4XYZ" : "LOCAL-RICOH-TAG4ALT");
            EXPECT_EQ(entry.maker_note_record, marker_off + 34U + i * 12U);
            EXPECT_EQ(entry.origin.maker_note_offset,
                      marker_off + (i == 0U ? 94U : 114U));
        }
        const std::span<const EntryId> ids5 = store->find_all(
            exif_key("mk_ricoh_subdir_0", 0x0005U));
        ASSERT_EQ(ids5.size(), 1U);
        for (EntryId id : ids5) {
            const Entry& entry = store->entry(id);
            EXPECT_EQ(entry.value.kind, MetaValueKind::Text);
            EXPECT_EQ(arena_string(store->arena(), entry.value),
                      "LOCAL-RICOH-TAG5XYZ");
            EXPECT_EQ(entry.maker_note_record, marker_off + 58U);
            EXPECT_EQ(entry.origin.maker_note_offset, marker_off + 134U);
        }
        for (uint32_t i = 0U; i < 2U; ++i) {
            const uint16_t tag                 = i == 0U ? 0x000AU : 0x000BU;
            const std::span<const EntryId> ids = store->find_all(
                exif_key("mk_ricoh_subdir_0", tag));
            ASSERT_EQ(ids.size(), 1U);
            const uint32_t entry_record_off = marker_off + 70U + i * 12U;
            const uint32_t value_off = marker_off + (i == 0U ? 154U : 162U);
            for (EntryId id : ids) {
                const Entry& entry = store->entry(id);
                EXPECT_EQ(entry.maker_note_record, entry_record_off);
                EXPECT_EQ(entry.origin.maker_note_offset, value_off);
                EXPECT_EQ(entry.value.kind, MetaValueKind::Scalar);
                EXPECT_EQ(entry.value.elem_type, MetaElementType::URational);
                EXPECT_EQ(entry.value.data.ur.numer, i == 0U ? 3U : 5U);
                EXPECT_EQ(entry.value.data.ur.denom, i == 0U ? 2U : 4U);
            }
        }
        const std::span<const EntryId> absolute_ids = store->find_all(
            exif_key("mk_ricoh_subdir_0", 0x0012U));
        ASSERT_EQ(absolute_ids.size(), 1U);
        for (EntryId id : absolute_ids) {
            const Entry& entry = store->entry(id);
            EXPECT_EQ(entry.value.kind, MetaValueKind::Bytes);
            EXPECT_EQ(entry.origin.maker_note_offset, 220U);
        }
        const std::span<const EntryId> other_ids = store->find_all(
            exif_key("mk_ricoh_subdir_0", 0x0042U));
        ASSERT_EQ(other_ids.size(), 1U);
        EXPECT_EQ(store->entry(other_ids[0]).value.data.u64, 77U);
    }
}

TEST(MakerNoteDecode, RicohPackedSubdirPayloadRejectsOneByteGap)
{
    // Reuse the structural layout from the positive test, but independently
    // make its four offsets start one byte past the record end. Absolute
    // targets remain readable, so the local interpretation must be rejected.
    std::vector<std::byte> maker_note(8U, std::byte { 0 });
    append_u16le(&maker_note, 1U);
    append_classic_ifd_entry_le(&maker_note, 0x2001U, 4U, 1U, 0U);
    append_u32le(&maker_note, 0U);
    const uint32_t marker_local = static_cast<uint32_t>(maker_note.size());
    append_bytes(&maker_note, "[Ricoh Camera Info]");
    maker_note.push_back(std::byte { 0U });
    append_u16be(&maker_note, 5U);
    append_u16be(&maker_note, 0x0012U);
    append_u16be(&maker_note, 7U);
    append_u32be(&maker_note, 8U);
    append_u32be(&maker_note, 200U);
    append_u16be(&maker_note, 0x0004U);
    append_u16be(&maker_note, 2U);
    append_u32be(&maker_note, 20U);
    append_u32be(&maker_note, 83U);
    append_u16be(&maker_note, 0x0005U);
    append_u16be(&maker_note, 2U);
    append_u32be(&maker_note, 20U);
    append_u32be(&maker_note, 103U);
    append_u16be(&maker_note, 0x000AU);
    append_u16be(&maker_note, 5U);
    append_u32be(&maker_note, 1U);
    append_u32be(&maker_note, 123U);
    append_u16be(&maker_note, 0x000BU);
    append_u16be(&maker_note, 5U);
    append_u32be(&maker_note, 1U);
    append_u32be(&maker_note, 131U);
    ASSERT_EQ(maker_note.size(), marker_local + 82U);
    append_bytes(&maker_note, "LOCAL-RICOH-TAG4XYZ");
    maker_note.push_back(std::byte { 0U });
    append_bytes(&maker_note, "LOCAL-RICOH-TAG5XYZ");
    maker_note.push_back(std::byte { 0U });
    append_u32be(&maker_note, 3U);
    append_u32be(&maker_note, 2U);
    append_u32be(&maker_note, 5U);
    append_u32be(&maker_note, 4U);

    constexpr uint32_t maker_note_off = 330U;
    std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_large_ifd0_value("RICOH",
                                                             maker_note, 256U);
    const uint32_t marker_off = maker_note_off + marker_local;
    write_u32le_at(&tiff, maker_note_off + 18U, marker_off);
    write_ricoh_test_text(tiff, 83U, "OUTER-RICOH-TAG4XYZ");
    write_ricoh_test_text(tiff, 103U, "OUTER-RICOH-TAG5XYZ");
    write_u32be_at(&tiff, 123U, 11U);
    write_u32be_at(&tiff, 127U, 3U);
    write_u32be_at(&tiff, 131U, 13U);
    write_u32be_at(&tiff, 135U, 5U);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);
    ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    ASSERT_TRUE(callback_result.complete());
    ASSERT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);

    for (MetaStore* store : { &span_store, &callback_store }) {
        store->finalize();
        const std::span<const EntryId> ids = store->find_all(
            exif_key("mk_ricoh_subdir_0", 0x0004U));
        ASSERT_EQ(ids.size(), 1U);
        for (EntryId id : ids) {
            const Entry& entry = store->entry(id);
            EXPECT_EQ(entry.value.kind, MetaValueKind::Text);
            EXPECT_NE(arena_string(store->arena(), entry.value),
                      "LOCAL-RICOH-TAG4XYZ");
            EXPECT_EQ(entry.origin.maker_note_offset, 83U);
        }
    }
}

TEST(MakerNoteDecode, RicohPointerRetriesMarkerAfterEmbeddedWalkFails)
{
    std::vector<std::byte> maker_note(8U, std::byte { 0 });
    append_u16le(&maker_note, 1U);
    append_classic_ifd_entry_le(&maker_note, 0x2001U, 4U, 1U, 0U);
    append_u32le(&maker_note, 0U);
    const uint32_t marker_local = static_cast<uint32_t>(maker_note.size());
    append_bytes(&maker_note, "[Ricoh Camera Info]");
    maker_note.push_back(std::byte { 0U });
    append_u16be(&maker_note, 1U);

    constexpr uint32_t maker_note_off = 62U;
    std::vector<std::byte> tiff       = make_test_tiff_with_makernote("RICOH",
                                                                      maker_note);
    const uint32_t marker_off         = maker_note_off + marker_local;
    write_u32le_at(&tiff, maker_note_off + 18U, marker_off);
    append_u16be(&tiff, 0x0042U);
    append_u16be(&tiff, 4U);
    append_u32be(&tiff, 1U);
    append_u32be(&tiff, 77U);
    append_u32be(&tiff, 0U);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);
    ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    ASSERT_TRUE(callback_result.complete());
    ASSERT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);

    for (MetaStore* store : { &span_store, &callback_store }) {
        store->finalize();
        const std::span<const EntryId> ids = store->find_all(
            exif_key("mk_ricoh_subdir_0", 0x0042U));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store->entry(ids[0]).value.data.u64, 77U);
    }
}


TEST(MakerNoteDecode, RicohSubdirRecordsExternalValueProvenance)
{
    std::vector<std::byte> maker_note(8U, std::byte { 0 });
    append_u16le(&maker_note, 1U);
    append_classic_ifd_entry_le(&maker_note, 0x2001U, 4U, 1U, 0U);
    append_u32le(&maker_note, 0U);

    constexpr uint32_t maker_note_off = 62U;
    std::vector<std::byte> tiff       = make_test_tiff_with_makernote("RICOH",
                                                                      maker_note);
    const uint32_t marker_off         = static_cast<uint32_t>(tiff.size());
    append_bytes(&tiff, "[Ricoh Camera Info]");
    tiff.push_back(std::byte { 0 });
    append_u16be(&tiff, 1U);
    append_u16be(&tiff, 0x0042U);
    append_u16be(&tiff, 7U);
    append_u32be(&tiff, 8U);
    append_u32be(&tiff, 0U);
    append_u32be(&tiff, 0U);
    const uint32_t value_off = static_cast<uint32_t>(tiff.size());
    for (uint8_t value = 0xA0U; value < 0xA8U; ++value) {
        tiff.push_back(std::byte { value });
    }
    write_u32le_at(&tiff, maker_note_off + 18U, marker_off);
    write_u32be_at(&tiff, marker_off + 30U, value_off);

    MetaStore span_store;
    ExifDecodeOptions options;
    options.decode_makernote           = true;
    const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store, {},
                                                          options);
    ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);

    MetaStore callback_store;
    const ExifRandomAccessDecodeResult callback_result
        = decode_makernote_callback(tiff, callback_store);
    ASSERT_TRUE(callback_result.complete());
    ASSERT_EQ(callback_result.decode.status, ExifDecodeStatus::Ok);

    for (MetaStore* store : { &span_store, &callback_store }) {
        store->finalize();
        const Entry* entry = find_entry(*store, "mk_ricoh_subdir_0", 0x0042U);
        ASSERT_NE(entry, nullptr);
        EXPECT_EQ(entry->maker_note_record, marker_off + 22U);
        EXPECT_EQ(entry->origin.maker_note_offset, value_off);
        EXPECT_EQ(entry->value.kind, MetaValueKind::Bytes);
        const std::span<const std::byte> value = store->arena().span(
            entry->value.data.span);
        ASSERT_EQ(value.size(), 8U);
        for (uint32_t i = 0U; i < value.size(); ++i) {
            EXPECT_EQ(value[i], std::byte { static_cast<uint8_t>(0xA0U + i) });
        }
    }
}


TEST(MakerNoteDecode, RicohPointerSubdirUsesSharedWorkBudget)
{
    std::vector<std::byte> maker_note(8U, std::byte { 0 });
    append_u16le(&maker_note, 1U);
    append_classic_ifd_entry_le(&maker_note, 0x2001U, 4U, 1U, 0U);
    append_u32le(&maker_note, 0U);

    const std::string_view make   = "RICOH";
    std::vector<std::byte> tiff   = make_test_tiff_with_makernote(make,
                                                                  maker_note);
    const uint32_t maker_note_off = 57U + static_cast<uint32_t>(make.size());
    const uint32_t subdir_off     = static_cast<uint32_t>(tiff.size());
    append_bytes(&tiff, "[Ricoh Camera Info]");
    tiff.push_back(std::byte { 0 });
    append_u16be(&tiff, 1U);
    append_u16be(&tiff, 0x0100U);
    append_u16be(&tiff, 3U);
    append_u32be(&tiff, 1U);
    append_u16be(&tiff, 42U);
    append_u16be(&tiff, 0U);
    append_u32be(&tiff, 0U);
    write_u32le_at(&tiff, maker_note_off + 18U, subdir_off);

    ExifDecodeOptions options;
    options.decode_makernote = true;
    MetaStore store;
    const ExifDecodeResult control = decode_exif_tiff(tiff, store, {}, options);
    ASSERT_EQ(control.status, ExifDecodeStatus::Ok);
    ASSERT_GT(control.decode_work_bytes, 1U);
    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_ricoh_subdir_0", 0x0100U));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 42U);

    ExifDecodeOptions limited_options = options;
    limited_options.limits.max_total_decode_work_bytes
        = control.decode_work_bytes - 1U;
    MetaStore limited_store;
    const ExifDecodeResult limited = decode_exif_tiff(tiff, limited_store, {},
                                                      limited_options);
    EXPECT_EQ(limited.status, ExifDecodeStatus::LimitExceeded);
    EXPECT_EQ(limited.limit_reason, ExifLimitReason::MaxTotalDecodeWorkBytes);
    EXPECT_LE(limited.decode_work_bytes,
              limited_options.limits.max_total_decode_work_bytes);
}

TEST(MakerNoteDecode, DecodesRicohPaddedType2MakerNoteUnderType2Ifd)
{
    const std::vector<std::byte> mn   = make_ricoh_type2_padded_ifd_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("RICOH",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 32> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_ricoh_type2_0", 0x0104));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_ricoh_type2_0", 0x0207));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
    }
}

TEST(MakerNoteDecode, DecodesSamsungStmnMakerNoteAndSamsungIfd)
{
    const std::vector<std::byte> mn   = make_samsung_stmn_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v, "STMN100");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung0", 0x0002));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x12345678U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung0", 0x0003));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U32);
        EXPECT_EQ(e.value.data.u64, 0x00010002U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_ifd_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("Samsung_IFD_0x0004"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Samsung_IFD_0x0004"));
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::span<const std::byte> raw = store.arena().span(
            e.value.data.span);
        const std::string_view v(reinterpret_cast<const char*>(raw.data()),
                                 raw.size());
        EXPECT_EQ(v, "HELLO");
    }
}

TEST(MakerNoteDecode, RandomAccessDecodesSamsungStmnAndSamsungIfd)
{
    const std::vector<std::byte> mn   = make_samsung_stmn_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_samsung_ifd_0", 0x0004));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(arena_string(store.arena(), store.entry(ids[0]).value), "HELLO");
}

TEST(MakerNoteDecode, DecodesSamsungType2PictureWizard)
{
    const std::vector<std::byte> mn   = make_samsung_type2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_type2_0", 0x0021));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.kind, MetaValueKind::Bytes);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_picturewizard_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 1U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_picturewizard_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 5U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_type2_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
                  std::string_view("Samsung_Type2_0x0004"));
        EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
                  std::string_view("Samsung_Type2_0x0004"));
    }
}

TEST(MakerNoteDecode, DecodesEverySamsungType2PictureWizardEntry)
{
    const std::vector<std::byte> mn
        = make_samsung_type2_makernote_with_duplicate_picturewizard();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote = true;
    const ExifDecodeResult result = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(result.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> first_values = store.find_all(
        exif_key("mk_samsung_picturewizard_0", 0x0000));
    ASSERT_EQ(first_values.size(), 2U);
    std::array<uint64_t, 2> first_numbers {
        store.entry(first_values[0]).value.data.u64,
        store.entry(first_values[1]).value.data.u64,
    };
    std::sort(first_numbers.begin(), first_numbers.end());
    EXPECT_EQ(first_numbers, (std::array<uint64_t, 2> { 1U, 11U }));

    const std::span<const EntryId> last_values = store.find_all(
        exif_key("mk_samsung_picturewizard_0", 0x0004));
    ASSERT_EQ(last_values.size(), 2U);
    std::array<uint64_t, 2> last_numbers {
        store.entry(last_values[0]).value.data.u64,
        store.entry(last_values[1]).value.data.u64,
    };
    std::sort(last_numbers.begin(), last_numbers.end());
    EXPECT_EQ(last_numbers, (std::array<uint64_t, 2> { 5U, 55U }));

    const std::span<const EntryId> trailing = store.find_all(
        exif_key("mk_samsung_type2_0", 0xA003));
    ASSERT_EQ(trailing.size(), 1U);
    EXPECT_EQ(store.entry(trailing[0]).value.data.u64, 0xBEEFU);
}

TEST(MakerNoteDecode, RandomAccessDecodesSamsungType2PictureWizard)
{
    const std::vector<std::byte> mn   = make_samsung_type2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    const ExifRandomAccessDecodeResult result
        = decode_makernote_callback(tiff, store);
    EXPECT_TRUE(result.complete());
    EXPECT_EQ(result.decode.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_samsung_picturewizard_0", 0x0004));
    ASSERT_EQ(ids.size(), 1U);
    EXPECT_EQ(store.entry(ids[0]).value.data.u64, 5U);
}

TEST(MakerNoteDecode, DecodesSamsungType2PictureWizardFromU16Array)
{
    const std::vector<std::byte> mn
        = make_samsung_type2_makernote_u16_picturewizard();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_type2_0", 0x0021));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Array);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.count, 5U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_picturewizard_0", 0x0000));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 11U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_samsung_picturewizard_0", 0x0004));
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(store.entry(ids[0]).value.data.u64, 55U);
    }
}

TEST(MakerNoteDecode, DecodesSamsungCompatTag0FromMalformedType2)
{
    const std::vector<std::byte> mn   = make_samsung_makernote_compat_digits();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_samsung0", 0x0000));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(e.value.kind, MetaValueKind::Text);
    const std::string_view v(reinterpret_cast<const char*>(
                                 store.arena().span(e.value.data.span).data()),
                             store.arena().span(e.value.data.span).size());
    EXPECT_EQ(v, "2024");
}

TEST(MakerNoteDecode, MapsSamsungType2A002ToCompatPlaceholder)
{
    const std::vector<std::byte> mn
        = make_samsung_type2_makernote_with_a002_and_a003();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("SAMSUNG",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_samsung_type2_0", 0xA002));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("SerialNumber"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Samsung_Type2_0xa002"));
}

TEST(MakerNoteDecode, SigmaAndHasselbladValuesUseParentTiffOffsets)
{
    for (uint32_t variant = 0U; variant < 6U; ++variant) {
        SCOPED_TRACE(variant);
        const bool sigma            = variant < 4U;
        const bool little           = (variant & 1U) == 0U;
        const std::string_view make = sigma ? "SIGMA" : "Hasselblad";
        const size_t prefix         = sigma ? 10U : 0U;
        std::vector<std::byte> mn(prefix + 18U, std::byte { 0 });
        if (sigma) {
            const char* signature = variant < 2U ? "SIGMA" : "FOVEON";
            std::memcpy(mn.data(), signature, std::strlen(signature));
            mn[9] = std::byte { 1 };
        }
        if (little) {
            write_u16le_at(&mn, prefix, 1U);
            write_u16le_at(&mn, prefix + 2U, 0x0002U);
            write_u16le_at(&mn, prefix + 4U, 2U);
            write_u32le_at(&mn, prefix + 6U, 8U);
        } else {
            write_u16be_at(&mn, prefix, 1U);
            write_u16be_at(&mn, prefix + 2U, 0x0002U);
            write_u16be_at(&mn, prefix + 4U, 2U);
            write_u32be_at(&mn, prefix + 6U, 8U);
        }
        std::vector<std::byte> tiff = make_test_tiff_with_makernote(make, mn);
        const size_t maker_offset   = tiff.size() - mn.size();
        const size_t value_field    = maker_offset + prefix + 10U;
        const uint32_t text_offset  = static_cast<uint32_t>(tiff.size());
        if (little) {
            write_u32le_at(&tiff, value_field, text_offset);
        } else {
            write_u32be_at(&tiff, value_field, text_offset);
        }
        append_bytes(&tiff, "1234567");
        tiff.push_back(std::byte { 0 });
        MetaStore span_store;
        std::array<ExifIfdRef, 8> ifds {};
        ExifDecodeOptions options;
        options.decode_makernote           = true;
        const ExifDecodeResult span_result = decode_exif_tiff(tiff, span_store,
                                                              ifds, options);
        ASSERT_EQ(span_result.status, ExifDecodeStatus::Ok);
        MetaStore callback_store;
        const ExifRandomAccessDecodeResult callback_result
            = decode_makernote_callback(tiff, callback_store);
        EXPECT_TRUE(callback_result.complete());
        EXPECT_EQ(callback_result.decode.status, span_result.status);
        const std::string_view token     = sigma ? "mk_sigma0" : "mkifd0";
        std::array<MetaStore*, 2> stores = { &span_store, &callback_store };
        for (MetaStore* store : stores) {
            store->finalize();
            const std::span<const EntryId> ids = store->find_all(
                exif_key(token, 0x0002U));
            ASSERT_EQ(ids.size(), 1U);
            const Entry& entry = store->entry(ids[0]);
            ASSERT_EQ(entry.value.kind, MetaValueKind::Text);
            const std::span<const std::byte> raw = store->arena().span(
                entry.value.data.span);
            EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(raw.data()),
                                       raw.size()),
                      "1234567");
            EXPECT_FALSE(any(entry.flags, EntryFlags::Unreadable));
        }
        if (little) {
            write_u32le_at(&tiff, value_field, 0xffffff00U);
        } else {
            write_u32be_at(&tiff, value_field, 0xffffff00U);
        }
        MetaStore malformed_store;
        const ExifDecodeResult malformed
            = decode_exif_tiff(tiff, malformed_store, ifds, options);
        EXPECT_EQ(malformed.status, sigma ? ExifDecodeStatus::Malformed
                                         : ExifDecodeStatus::Ok);
        MetaStore malformed_callback;
        EXPECT_EQ(
            decode_makernote_callback(tiff, malformed_callback).decode.status,
            sigma ? ExifDecodeStatus::Malformed : ExifDecodeStatus::Ok);
    }
}

TEST(MakerNoteDecode, NonBareHasselbladPayloadsFallThroughAndRemainRaw)
{
    std::array<std::vector<std::byte>, 7> notes;
    append_bytes(&notes[0], std::string_view("L01\0", 4U));
    append_bytes(&notes[0], "II");
    append_u16le(&notes[0], 42U);
    append_u32le(&notes[0], 8U);
    append_u16le(&notes[0], 1U);
    append_classic_ifd_entry_le(&notes[0], 0x0100U, 4U, 1U, 640U);
    append_u32le(&notes[0], 0U);
    append_bytes(&notes[1], "[ae_dbg_info: diagnostic payload");
    append_bytes(&notes[2], "DJI MakerNotes opaque payload");
    append_u16le(&notes[3], 1U);
    append_classic_ifd_entry_le(&notes[3], 0x7437U, 0xfce4U, 1U, 0U);
    append_u32le(&notes[3], 0U);
    append_u16le(&notes[4], 1U);
    append_classic_ifd_entry_le(&notes[4], 0x0100U, 7U, 8U, UINT32_MAX);
    append_u32le(&notes[4], 0U);
    append_u16le(&notes[5], 1U);
    append_classic_ifd_entry_le(&notes[5], 0x7437U, 0xfce4U, 0U, 0U);
    append_u32le(&notes[5], 0U);
    append_bytes(&notes[6], "Opaque");
    append_u16le(&notes[6], 1U);
    append_classic_ifd_entry_le(&notes[6], 0x0100U, 4U, 1U, 640U);
    append_u32le(&notes[6], 0U);

    for (size_t note_index = 0U; note_index < notes.size(); ++note_index) {
        for (bool callback : { false, true }) {
            SCOPED_TRACE(note_index);
            SCOPED_TRACE(callback);
            const std::vector<std::byte> tiff
                = make_test_tiff_with_makernote_and_model(
                    "Hasselblad", "L1D-20c", notes[note_index]);
            MetaStore store;
            ExifDecodeResult result;
            if (callback) {
                result = decode_makernote_callback(tiff, store).decode;
            } else {
                std::array<ExifIfdRef, 8> ifds {};
                ExifDecodeOptions options;
                options.decode_makernote = true;
                result = decode_exif_tiff(tiff, store, ifds, options);
            }
            EXPECT_EQ(result.status, ExifDecodeStatus::Ok);
            if (note_index >= 3U) {
                EXPECT_EQ(store.block_count(), 2U);
            }
            store.finalize();
            const std::span<const EntryId> raw_ids
                = store.find_all(exif_key("exififd", 0x927cU));
            ASSERT_EQ(raw_ids.size(), 1U);
            const Entry& raw_entry = store.entry(raw_ids[0]);
            ASSERT_EQ(raw_entry.value.kind, MetaValueKind::Bytes);
            const std::span<const std::byte> raw_bytes
                = store.arena().span(raw_entry.value.data.span);
            ASSERT_EQ(raw_bytes.size(), notes[note_index].size());
            EXPECT_TRUE(std::equal(raw_bytes.begin(), raw_bytes.end(),
                                   notes[note_index].begin()));
        }
    }
}

TEST(MakerNoteDecode, MapsSigmaTag0033ToCompatPlaceholderForDp2QuattroModel)
{
    const std::vector<std::byte> mn = make_sigma_makernote_main_u16(0x0033U,
                                                                    41U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("SIGMA", "SIGMA dp2 Quattro",
                                                  mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sigma0", 0x0033));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ExposureTime2"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Sigma_0x0033"));
}

TEST(MakerNoteDecode, KeepsSigmaTag0033SemanticForFpLModel)
{
    const std::vector<std::byte> mn = make_sigma_makernote_main_u16(0x0033U,
                                                                    41U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("SIGMA", "SIGMA fp L", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sigma0", 0x0033));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("ExposureTime2"));
}

TEST(MakerNoteDecode, MapsSigmaTag0026ToCompatPlaceholderForFpLModel)
{
    const std::vector<std::byte> mn = make_sigma_makernote_main_u16(0x0026U,
                                                                    41U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("SIGMA", "SIGMA fp L", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sigma0", 0x0026));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("FileFormat"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Sigma_0x0026"));
}

TEST(MakerNoteDecode, MapsSigmaTag0034ToCompatPlaceholderForSdQuattroHModel)
{
    const std::vector<std::byte> mn = make_sigma_makernote_main_u16(0x0034U,
                                                                    41U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("SIGMA", "sd Quattro H", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sigma0", 0x0034));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("BurstShot"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Sigma_0x0034"));
}

TEST(MakerNoteDecode, MapsSigmaTag004bToCompatPlaceholderForSdQuattroHModel)
{
    const std::vector<std::byte> mn = make_sigma_makernote_main_u16(0x004BU,
                                                                    41U);
    const std::vector<std::byte> tiff
        = make_test_tiff_with_makernote_and_model("SIGMA", "sd Quattro H", mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    const std::span<const EntryId> ids = store.find_all(
        exif_key("mk_sigma0", 0x004B));
    ASSERT_EQ(ids.size(), 1U);
    const Entry& e = store.entry(ids[0]);
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::Canonical),
              std::string_view("ExposureTime2"));
    EXPECT_EQ(exif_entry_name(store, e, ExifTagNamePolicy::ExifToolCompat),
              std::string_view("Sigma_0x004b"));
}

TEST(MakerNoteDecode, DecodesReconyxHyperfire2MakerNote)
{
    const std::vector<std::byte> mn   = make_reconyx_h2_makernote();
    const std::vector<std::byte> tiff = make_test_tiff_with_makernote("RECONYX",
                                                                      mn);

    MetaStore store;
    std::array<ExifIfdRef, 8> ifds {};
    ExifDecodeOptions options;
    options.decode_makernote   = true;
    const ExifDecodeResult res = decode_exif_tiff(tiff, store, ifds, options);
    EXPECT_EQ(res.status, ExifDecodeStatus::Ok);

    store.finalize();
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_reconyx_hyperfire2_0", 0x0010));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Scalar);
        EXPECT_EQ(e.value.elem_type, MetaElementType::U16);
        EXPECT_EQ(e.value.data.u64, 7U);
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_reconyx_hyperfire2_0", 0x0034));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "MD");
    }
    {
        const std::span<const EntryId> ids = store.find_all(
            exif_key("mk_reconyx_hyperfire2_0", 0x0068));
        ASSERT_EQ(ids.size(), 1U);
        const Entry& e = store.entry(ids[0]);
        EXPECT_EQ(e.value.kind, MetaValueKind::Text);
        const std::string_view v(
            reinterpret_cast<const char*>(
                store.arena().span(e.value.data.span).data()),
            store.arena().span(e.value.data.span).size());
        EXPECT_EQ(v, "NIGHT_RUN");
    }
}

}  // namespace openmeta
