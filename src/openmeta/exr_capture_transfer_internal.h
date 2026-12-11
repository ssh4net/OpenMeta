// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/meta_store.h"

#include <cstdint>

namespace openmeta {

struct ExrCaptureTransferResult final {
    bool append_ok = true;
    uint32_t entries_added = 0U;
    uint32_t skipped_unsupported_type = 0U;
    uint32_t skipped_invalid_value = 0U;
    uint32_t skipped_unrepresentable = 0U;
    uint32_t skipped_ambiguous = 0U;
    uint32_t preserved_existing = 0U;
};

ExrCaptureTransferResult
append_exr_capture_metadata(const MetaStore& source, uint32_t selected_part,
                            MetaStore* destination) noexcept;

}  // namespace openmeta
