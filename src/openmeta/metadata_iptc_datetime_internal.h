// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

namespace openmeta::detail {

// The wire parser is shared with the IIM-to-XMP translator. A date has
// precision 1 (year), 2 (month), 3 (day) or 0 for an invalid dataset.
uint8_t
iptc_date_precision(std::string_view text) noexcept;
bool
valid_iptc_time(std::string_view text) noexcept;

}  // namespace openmeta::detail
