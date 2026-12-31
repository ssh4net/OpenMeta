// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_named_editing.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta::detail {

struct NamedPngTextEdit final {
    std::string_view keyword;
    std::string_view language;
    std::string_view text;
    uint32_t field;
};

TransferStatus
check_png_creation_layout(std::span<const std::byte> input) noexcept;

bool
serialize_png_text_chunks(const MetaStore& requested,
                          std::vector<std::byte>* output) noexcept;

MetadataCreateOnlyResult
create_png_text_only(std::span<const std::byte> input,
                     const MetaStore& requested, bool synchronize,
                     std::vector<std::byte>* output) noexcept;

MetadataNamedEditResult
edit_png_text(std::span<const std::byte> input, MetadataNamedEditMode mode,
              std::span<const NamedPngTextEdit> fields,
              std::vector<std::byte>* output) noexcept;

}  // namespace openmeta::detail
