// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace openmeta::bmp_edit_internal {

enum class IccAction : uint8_t {
    Keep,
    Replace,
    Remove,
};

struct IccEdit final {
    IccAction action = IccAction::Keep;
    std::span<const std::byte> profile;
};

TransferStatus
validate(std::span<const std::byte> input,
         const TransferTargetImageSpec& expected, std::string* message,
         TransferTargetImageSpec* actual = nullptr) noexcept;

TransferStatus
rewrite(std::span<const std::byte> input, const IccEdit& edit,
        std::vector<std::byte>* output, std::string* message,
        uint64_t* planned_size = nullptr) noexcept;

}  // namespace openmeta::bmp_edit_internal
