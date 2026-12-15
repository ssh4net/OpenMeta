// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <span>
#include <string>

namespace openmeta::netpbm_transfer_internal {

TransferStatus
validate(std::span<const std::byte> input,
         const TransferTargetImageSpec& expected, std::string* message,
         TransferTargetImageSpec* actual = nullptr) noexcept;

}  // namespace openmeta::netpbm_transfer_internal
