// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/meta_store.h"

#include <cstddef>
#include <span>

namespace openmeta::detail {

// Compare the selected resource with the complete sequence of live, decoded
// datasets. Neither the presence of a raw resource nor a tag match suffices.
bool
matches_decoded_iptc_iim(const MetaStore& store,
                         std::span<const std::byte> bytes) noexcept;

}  // namespace openmeta::detail
