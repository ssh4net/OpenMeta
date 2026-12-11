// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace openmeta {
namespace photoshop_irb_internal {

    static constexpr uint64_t pad2(uint64_t size) noexcept
    {
        return (size + 1U) & ~1ULL;
    }

    static constexpr uint64_t pascal_name_size(uint8_t name_length) noexcept
    {
        return pad2(static_cast<uint64_t>(name_length) + 1U);
    }

}  // namespace photoshop_irb_internal
}  // namespace openmeta
