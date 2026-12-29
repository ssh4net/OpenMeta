// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_transfer.h"
#include "xmp_projection_internal.h"

namespace openmeta::detail {

// Only the decoded owner contributes a source property to the transfer.
bool
nikon_preview_alias(const MetaStore& store, const Entry& alias) noexcept;

// Scratch only. One byte per entry for each enabled projection. Generated
// fields appended after source_ids are never counted as lost input.
struct TransferProjectionTrace final {
    std::vector<ProjectionOutcome> native;
    std::vector<ProjectionOutcome> portable;
    std::vector<ProjectionOutcome> exr;
    std::vector<EntryId> source_ids;
    std::vector<EntryId> image_ids;
    size_t target_begin = 0U;
    size_t target_end   = 0U;
    XmpIndexChanges indices;
    bool copied      = false;
    bool native_exif = false;
    bool native_iptc = false;
    bool iptc_unavailable = false;
    bool matching_iptc_copy = false;

    bool finish(const MetaStore& source, const MetaStore& store,
                const PrepareTransferRequest& request,
                PrepareTransferResult* result) const noexcept;
};

}  // namespace openmeta::detail
