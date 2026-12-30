// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_transfer.h"

namespace openmeta::detail {

// Only the create-only editor may select this path. It validates new region
// coordinates against the input and checks the raster and metadata on readback.
PrepareTransferResult
prepare_create_only_snapshot(const TransferSourceSnapshot& snapshot,
                             const PrepareTransferRequest& request,
                             PreparedTransferBundle* out_bundle) noexcept;

}  // namespace openmeta::detail
