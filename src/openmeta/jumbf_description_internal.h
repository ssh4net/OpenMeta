// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace openmeta::detail {

/// JUMBF description boxes contain a 16-byte type UUID, the toggles byte
/// and an optional NUL-terminated label. Other optional fields can follow it.
inline std::string_view
jumd_label(std::span<const std::byte> payload) noexcept
{
    constexpr size_t start     = 17U;
    constexpr size_t max_label = 256U;
    if (payload.size() <= start
        || (static_cast<uint8_t>(payload[16U]) & 0x02U) == 0U) {
        return {};
    }
    for (size_t p = start; p < payload.size() && p - start <= max_label; ++p) {
        const auto c = static_cast<uint8_t>(payload[p]);
        if (c == 0U) {
            return { reinterpret_cast<const char*>(payload.data() + start),
                     p - start };
        }
        if (c < 0x20U || c > 0x7EU) {
            return {};
        }
    }
    return {};
}

}  // namespace openmeta::detail
