// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_create_only.h"

#include <cstddef>
#include <span>
#include <vector>

namespace openmeta::detail {

TransferStatus
check_png_creation_layout(std::span<const std::byte> input) noexcept;

bool
serialize_png_text_chunks(const MetaStore& requested,
                          std::vector<std::byte>* output) noexcept;

MetadataCreateOnlyResult
create_png_text_only(std::span<const std::byte> input,
                     const MetaStore& requested, bool synchronize,
                     std::vector<std::byte>* output) noexcept;

}  // namespace openmeta::detail
