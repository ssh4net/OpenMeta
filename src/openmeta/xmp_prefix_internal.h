// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/xmp_dump.h"

#include <span>

namespace openmeta::detail {

/// Returns nullptr when all preferred namespace prefixes are valid. Otherwise
/// returns a stable diagnostic describing the first invalid mapping.
const char* validate_xmp_namespace_prefixes(
    std::span<const XmpNamespacePrefix> prefixes) noexcept;

}  // namespace openmeta::detail
