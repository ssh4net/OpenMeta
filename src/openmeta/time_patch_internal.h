// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"
#include "xmp_datetime_internal.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta::detail {

inline bool
time_patch_ranges_overlap(const void* first_data, uint64_t first_size,
                          const void* second_data,
                          uint64_t second_size) noexcept
{
    if (first_size == 0U || second_size == 0U || !first_data || !second_data) {
        return false;
    }
    const uintptr_t first_begin  = reinterpret_cast<uintptr_t>(first_data);
    const uintptr_t second_begin = reinterpret_cast<uintptr_t>(second_data);
    const uintptr_t max_address  = std::numeric_limits<uintptr_t>::max();
    if (first_size > max_address - first_begin
        || second_size > max_address - second_begin) {
        return true;
    }
    const uintptr_t first_end = first_begin
                                + static_cast<uintptr_t>(first_size);
    const uintptr_t second_end = second_begin
                                 + static_cast<uintptr_t>(second_size);
    return first_begin < second_end && second_begin < first_end;
}

// Prepared time slots precede the XMP block. Sidecar-only execution removes
// that block but still owns the packet and all packet-relative locations.
inline uint32_t
detach_prepared_xmp(PreparedTransferBundle& bundle) noexcept
{
    const auto old_size = bundle.blocks.size();
    std::erase_if(bundle.blocks, [](const PreparedTransferBlock& block) {
        return block.kind == TransferBlockKind::Xmp;
    });
    for (auto& slot : bundle.time_patch_map) {
        slot.xmp.block_index  = UINT32_MAX;
        slot.xmp.packet_start = 0U;
    }
    return static_cast<uint32_t>(old_size - bundle.blocks.size());
}

// Only the linked portion changes. In particular, changing whole seconds
// leaves an existing fraction and UTC offset intact.
struct PortableTimeText final {
    std::array<char, 19> bytes {};
    size_t size = 0U;
};

inline bool
portable_time_text(const TimePatchSlot& slot, std::span<const std::byte> value,
                   PortableTimeText* out) noexcept
{
    const auto field = slot.field;
    if (field == TimePatchField::GpsTimeStamp) {
        if (value.size() != 24U)
            return false;
        const auto word = [&](size_t pos) {
            uint32_t result = 0U;
            for (size_t i = 0; i < 4U; ++i) {
                const size_t j = slot.xmp.gps_time_big_endian ? i : 3U - i;
                result         = (result << 8U)
                         | std::to_integer<uint32_t>(value[pos + j]);
            }
            return result;
        };
        std::array<double, 3> time {};
        for (size_t i = 0; i < time.size(); ++i) {
            const auto denominator = word(i * 8U + 4U);
            if (!denominator)
                return false;
            time[i] = static_cast<double>(word(i * 8U)) / denominator;
        }
        out->size = xmp_datetime::format_gps_clock(time[0], time[1], time[2],
                                                   out->bytes);
        return out->size != 0U;
    }
    while (!value.empty() && value.back() == std::byte { 0 })
        value = value.first(value.size() - 1U);
    if (value.empty() || value.size() > out->bytes.size())
        return false;
    std::memcpy(out->bytes.data(), value.data(), value.size());
    out->size  = value.size();
    auto& text = out->bytes;
    using namespace xmp_datetime;
    switch (field) {
    case TimePatchField::GpsDateStamp: {
        if (out->size != 10U || text[4] != ':' || text[7] != ':')
            return false;
        text[4] = '-';
        text[7] = '-';
        ParsedXmpDateTime parsed;
        return parse_xmp_datetime({ text.data(), out->size }, &parsed, false);
    }
    case TimePatchField::DateTime:
    case TimePatchField::DateTimeOriginal:
    case TimePatchField::DateTimeDigitized: {
        if (out->size != 19U || text[4] != ':' || text[7] != ':'
            || text[10] != ' ')
            return false;
        text[4]  = '-';
        text[7]  = '-';
        text[10] = 'T';
        ParsedXmpDateTime parsed;
        return parse_xmp_datetime({ text.data(), out->size }, &parsed, false);
    }
    case TimePatchField::SubSecTime:
    case TimePatchField::SubSecTimeOriginal:
    case TimePatchField::SubSecTimeDigitized:
        for (size_t i = 0U; i < out->size; ++i)
            if (!ascii_digit(text[i]))
                return false;
        return true;
    case TimePatchField::OffsetTime:
    case TimePatchField::OffsetTimeOriginal:
    case TimePatchField::OffsetTimeDigitized: {
        if (out->size != 6U || (text[0] != '+' && text[0] != '-')
            || text[3] != ':' || !ascii_digit(text[1]) || !ascii_digit(text[2])
            || !ascii_digit(text[4]) || !ascii_digit(text[5]))
            return false;
        const std::string_view offset(text.data(), out->size);
        return decimal_digits(offset, 1U, 2U) < 24U
               && decimal_digits(offset, 4U, 2U) < 60U;
    }
    default: return false;
    }
}

// GPSDateStamp can appear twice, as YYYY-MM-DD in the combined UTC
// timestamp (slot zero) and as YYYY:MM:DD in the native property (slot one).
inline void
select_time_projection(TimePatchField field, size_t index,
                       PortableTimeText* text) noexcept
{
    if (field == TimePatchField::GpsDateStamp && index == 1U)
        text->bytes[4] = text->bytes[7] = ':';
}

inline bool
time_patch_xmp_matches(const TimePatchSlot& slot,
                       std::span<const std::byte> packet,
                       PortableTimeText old_text) noexcept
{
    const auto& link = slot.xmp;
    if (link.width != old_text.size
        || (link.offsets[0] == UINT32_MAX
            && (slot.field != TimePatchField::GpsDateStamp
                || link.offsets[1] == UINT32_MAX)))
        return false;
    for (size_t i = 0; i < link.offsets.size(); ++i) {
        const uint32_t offset = link.offsets[i];
        if (offset == UINT32_MAX)
            continue;
        select_time_projection(slot.field, i, &old_text);
        if (offset > packet.size() || link.width > packet.size() - offset
            || std::memcmp(packet.data() + offset, old_text.bytes.data(),
                           link.width)
                   != 0)
            return false;
    }
    return true;
}

inline bool
check_time_patch_xmp(const TimePatchSlot& slot,
                     std::span<const std::byte> native,
                     std::span<const std::byte> payload,
                     std::span<const std::byte> value,
                     const std::vector<std::byte>* sidecar = nullptr) noexcept
{
    const auto& link = slot.xmp;
    PortableTimeText before, after;
    if (link.requires_rebuild || link.packet_start > payload.size()
        || !portable_time_text(slot, native, &before)
        || !portable_time_text(slot, value, &after) || after.size != link.width)
        return false;
    const auto packet = payload.subspan(link.packet_start);
    return time_patch_xmp_matches(slot, packet, before)
           && (!sidecar
               || (sidecar->size() == packet.size()
                   && time_patch_xmp_matches(slot, *sidecar, before)));
}

// Both copies were checked as a unit before the first write in this batch.
inline void
write_time_patch_xmp(const TimePatchSlot& slot,
                     std::span<const std::byte> value, std::byte* payload,
                     std::byte* sidecar = nullptr) noexcept
{
    PortableTimeText text;
    if (!portable_time_text(slot, value, &text))
        return;
    for (size_t i = 0; i < slot.xmp.offsets.size(); ++i) {
        const uint32_t offset = slot.xmp.offsets[i];
        if (offset == UINT32_MAX)
            continue;
        select_time_projection(slot.field, i, &text);
        std::memcpy(payload + slot.xmp.packet_start + offset, text.bytes.data(),
                    text.size);
        if (sidecar)
            std::memcpy(sidecar + offset, text.bytes.data(), text.size);
    }
}

}  // namespace openmeta::detail
