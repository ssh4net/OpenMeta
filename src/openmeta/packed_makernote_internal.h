// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "exif_tiff_decode_internal.h"

#include <algorithm>
#include <array>
#include <utility>

namespace openmeta::exif_internal {

enum class PackedMakerNote : uint8_t { Panasonic, Flir };

// A relocated absolute directory can still point into readable, unrelated
// outer EXIF data. Correct it only if the whole set of out-of-line values
// tiles the declared payload. LEICA instead uses an IFD-relative origin.
// The return value is the unsigned amount to add to the wire offsets.
inline uint64_t
packed_makernote_base(PackedMakerNote vendor, const TiffConfig& cfg,
                      std::span<const std::byte> note, uint64_t note_offset,
                      uint64_t directory, const ExifDecodeLimits& limits,
                      ExifDecodeResult* status_out) noexcept
{
    if (!note_offset || note.size() > UINT64_MAX - note_offset
        || directory > note.size() || note.size() - directory < 2U)
        return 0U;
    const bool leica = vendor == PackedMakerNote::Panasonic && directory == 8U
                       && match_bytes(note, 0U, "LEICA\0\0\0", 8U);
    if (vendor == PackedMakerNote::Panasonic && !leica
        && (directory != 12U || !match_bytes(note, 0U, "Panasonic\0\0\0", 12U)))
        return 0U;
    if (vendor == PackedMakerNote::Flir && directory != 0U)
        return 0U;

    uint16_t count = 0U;
    if (!read_tiff_u16(cfg, note, directory, &count) || count < 3U
        || count > limits.max_entries_per_ifd || count > 512U)
        return 0U;
    const uint64_t table = 2U + uint64_t(count) * 12U;
    if (table > note.size() - directory
        || !charge_decode_work(limits, status_out, table,
                               note_offset + directory))
        return 0U;
    uint64_t payload = directory + table;
    if (leica || vendor == PackedMakerNote::Flir) {
        uint32_t link = 0U;
        if (!read_tiff_u32(cfg, note, payload, &link) || link != 0U)
            return 0U;
        payload += 4U;
    }

    // Bound scratch independently of the file's table size. Normal
    // absolute layouts and cases beyond this recognition limit fall back.
    std::array<std::pair<uint32_t, uint32_t>, 64U> ranges;
    size_t used = 0U;
    for (uint32_t i = 0U; i < count; ++i) {
        ClassicIfdEntry row;
        uint64_t size = 0U;
        if (!read_classic_ifd_entry(cfg, note, directory + 2U + 12U * i, &row)
            || !classic_ifd_entry_value_bytes(row, &size))
            return 0U;
        if (size <= 4U)
            continue;
        if (row.value_or_off32 == 0U || size > UINT32_MAX - row.value_or_off32
            || used == ranges.size())
            return 0U;
        ranges[used++] = { row.value_or_off32,
                           row.value_or_off32 + static_cast<uint32_t>(size) };
    }
    if (used < 3U)
        return 0U;
    std::sort(ranges.begin(),
              ranges.begin() + static_cast<std::ptrdiff_t>(used));
    const uint64_t first = ranges[0].first;
    const uint64_t last  = ranges[used - 1U].second;
    if (last - first != note.size() - payload)
        return 0U;
    if (leica) {
        if (first != payload - directory)
            return 0U;
    } else if (first < payload || first >= note_offset || last <= note_offset) {
        // For absolute offsets require a run crossing the current root.
        return 0U;
    }
    for (size_t i = 1U; i < used; ++i) {
        const auto& prev    = ranges[i - 1U];
        const uint32_t next = ranges[i].first;
        if (next < prev.second
            || next - prev.second > ((prev.second - prev.first) & 1U))
            return 0U;
    }
    return note_offset + payload - first;
}

}  // namespace openmeta::exif_internal
