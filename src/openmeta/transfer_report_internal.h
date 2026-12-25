// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "metadata_projection_internal.h"
#include "openmeta/metadata_transfer.h"

namespace openmeta::detail {

// Scratch only. One byte per entry for each enabled projection. Generated
// fields appended after source_ids are never counted as lost input.
struct TransferProjectionTrace final {
    std::vector<ProjectionOutcome> native;
    std::vector<ProjectionOutcome> portable;
    std::vector<ProjectionOutcome> exr;
    std::vector<EntryId> source_ids;
    bool copied      = false;
    bool native_exif = false;
    bool native_iptc = false;
    bool iptc_only   = false;

    bool finish(const MetaStore& store, const PrepareTransferRequest& request,
                PrepareTransferResult* result) const noexcept;
};

}  // namespace openmeta::detail
