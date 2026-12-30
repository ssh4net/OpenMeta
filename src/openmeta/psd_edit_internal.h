// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace openmeta::psd_edit_internal {

struct ResourceEdit {
    std::span<const std::byte> payload;
    bool remove = false;
};

struct Edits {
    ResourceEdit exif;
    ResourceEdit xmp;
    ResourceEdit iptc;
    ResourceEdit icc;
    bool require_exif_action = false;
    bool require_xmp_action  = false;
    bool require_iptc_action = false;
};

TransferStatus
validate(std::span<const std::byte> input, const TransferTargetImageSpec& spec,
         std::string* message) noexcept;

TransferStatus
rewrite(std::span<const std::byte> input, const Edits& edits,
        std::vector<std::byte>* output, std::string* message,
        uint64_t* planned_size = nullptr) noexcept;

}  // namespace openmeta::psd_edit_internal
