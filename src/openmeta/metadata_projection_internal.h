// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace openmeta::detail {

// One selected route per live entry in the store submitted to a projector.
// Later passes may promote a skipped value if it supplied a compound field.
enum class ProjectionOutcome : uint8_t {
    Unmapped,
    Emitted,
    Equivalent,
    Filtered,
    Invalid,
    Ambiguous,
    Conflict,
    Unrepresentable,
};

}  // namespace openmeta::detail
