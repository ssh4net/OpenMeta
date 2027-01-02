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

// Every active dataset must belong to a complete Photoshop IIM resource.
// Empty slots contain no datasets. Zero padding can follow a complete stream.
// The caller checks the resource count against the physical APP13 segments.
bool
matches_photoshop_iptc(const MetaStore& store, size_t& resources) noexcept;

}  // namespace openmeta::detail
