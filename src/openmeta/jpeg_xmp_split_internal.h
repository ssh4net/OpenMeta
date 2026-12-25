// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "jpeg_xmp_guid_internal.h"

#include <cstddef>
#include <span>
#include <vector>

namespace openmeta::detail {

struct JpegXmpPartition final {
    std::vector<std::byte> standard;
    std::vector<std::byte> extended;
    JpegXmpGuid guid {};
};

const char*
partition_jpeg_xmp(std::span<const std::byte> portable,
                   JpegXmpPartition* out) noexcept;

}  // namespace openmeta::detail
