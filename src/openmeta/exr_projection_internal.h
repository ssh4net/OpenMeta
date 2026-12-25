// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "metadata_projection_internal.h"

#include "openmeta/exr_adapter.h"
#include "openmeta/metadata_transfer.h"

#include <span>

namespace openmeta::detail {

bool
decode_prepared_exr_attribute(const PreparedTransferBlock& block,
                              ExrPreparedAttributeView* out) noexcept;

ExrAdapterResult
project_exr_camera_attributes(const MetaStore& store,
                              const PrepareTransferRequest& request,
                              std::span<ProjectionOutcome> outcomes,
                              ExrAdapterBatch* out) noexcept;

}  // namespace openmeta::detail
