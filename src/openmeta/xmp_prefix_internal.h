// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/xmp_dump.h"

#include <span>

namespace openmeta::detail {

// Named group lookup is ASCII case-insensitive. The lower-level XML
// writer itself keeps its case-sensitive URI and QName rules.
bool
xmp_prefix_equal_ignore_case(std::string_view a, std::string_view b) noexcept;
bool
xmp_prefix_shadows_standard(std::string_view prefix) noexcept;

/// Returns nullptr when all preferred namespace prefixes are valid. Otherwise
/// returns a stable diagnostic describing the first invalid mapping.
const char* validate_xmp_namespace_prefixes(
    std::span<const XmpNamespacePrefix> prefixes) noexcept;

}  // namespace openmeta::detail
