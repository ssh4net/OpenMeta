// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "metadata_projection_internal.h"
#include "openmeta/xmp_dump.h"
#include "xmp_patch_internal.h"

#include <span>
#include <vector>

namespace openmeta::detail {

// Keep the default spelling unless it would rename an existing standard
// property. Callers still verify every name after writing the whole packet.
XmpPortableProfile
xmp_profile_for_existing_names(const MetaStore& store) noexcept;

// Positions refer to emitted flat Bag/Seq items, after filtering and sorting.
// Explicit XMP indices only. Generated IPTC positions do not identify XMP keys.
struct XmpIndexChanges final {
    struct Change final {
        EntryId entry;
        uint32_t output_index;
    };
    std::vector<Change> details;
    uint32_t limit = 0U;
    uint32_t total = 0U;
};

XmpDumpResult
dump_xmp_sidecar_tracked(const MetaStore& store, std::vector<std::byte>* out,
                         const XmpSidecarRequest& request,
                         std::span<ProjectionOutcome> outcomes,
                         XmpIndexChanges* indices            = nullptr,
                         std::span<XmpScalarPatchSlot> slots = {}) noexcept;

}  // namespace openmeta::detail
