// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "metadata_projection_internal.h"
#include "openmeta/xmp_dump.h"

#include <span>
#include <vector>

namespace openmeta::detail {

XmpDumpResult
dump_xmp_sidecar_tracked(const MetaStore& store, std::vector<std::byte>* out,
                         const XmpSidecarRequest& request,
                         std::span<ProjectionOutcome> outcomes) noexcept;

}  // namespace openmeta::detail
