// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace openmeta::exif_internal {

inline bool
olympus_has_outer_offsets(std::span<const std::byte> note) noexcept
{
    if (note.size() < 8U)
        return false;
    const auto* data = note.data();
    return std::memcmp(data, "OLYMP\0", 6U) == 0
           || std::memcmp(data, "EPSON\0", 6U) == 0
           || std::memcmp(data, "MINOL\0", 6U) == 0
           || std::memcmp(data, "CAMER\0", 6U) == 0;
}

// Unlike the older OLYMP header, these two families have an inner
// byte-order marker and use offsets relative to the note itself.
inline uint32_t
olympus_relative_root(std::span<const std::byte> note) noexcept
{
    if (note.size() < 16U)
        return 0U;
    if (std::memcmp(note.data(), "OLYMPUS\0", 8U) == 0)
        return 12U;
    if (std::memcmp(note.data(), "OM SYSTEM", 9U) == 0)
        return 16U;
    return 0U;
}

inline constexpr bool
olympus_scalar_directory_pointer(uint16_t type, uint32_t count,
                                 bool om_system) noexcept
{
    return count == 1U && (type == 13U || (type == 4U && !om_system));
}


inline constexpr std::string_view
olympus_main_subifd_table(uint16_t tag) noexcept
{
    switch (tag) {
    case 0x2010: return "equipment";
    case 0x2020: return "camerasettings";
    case 0x2030: return "rawdevelopment";
    case 0x2031: return "rawdevelopment2";
    case 0x2040: return "imageprocessing";
    case 0x2050: return "focusinfo";
    case 0x2100: return "fetags";
    case 0x2200: return "fetags";
    case 0x2300: return "fetags";
    case 0x2400: return "fetags";
    case 0x2500: return "fetags";
    case 0x2600: return "fetags";
    case 0x2700: return "fetags";
    case 0x2800: return "fetags";
    case 0x2900: return "fetags";
    case 0x3000: return "rawinfo";
    case 0x4000: return "main";
    case 0x5000: return "unknowninfo";
    default: return {};
    }
}

}  // namespace openmeta::exif_internal
