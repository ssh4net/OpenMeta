// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "jpeg_xmp_guid_internal.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace openmeta {
struct PreparedTransferBundle;
}

namespace openmeta::detail {

inline constexpr size_t kStandardJpegXmpBytes = 65502U;

struct JpegXmpPartition final {
    std::vector<std::byte> standard;
    std::vector<std::byte> extended;
    JpegXmpGuid guid {};
};

const char*
partition_jpeg_xmp(std::span<const std::byte> portable,
                   JpegXmpPartition* out) noexcept;

// Only accept the portable writer's generated XML. Move all namespace
// declarations onto the description before inserting it into another packet.
bool
jpeg_xmp_description(std::span<const std::byte> portable,
                     std::string* out) noexcept;

std::vector<std::byte>&
append_jpeg_xmp_block(PreparedTransferBundle* bundle) noexcept;

// An empty extension emits just the standard packet. A caller retaining
// original extension chunks can then append their exact APP1 bodies.
bool
append_jpeg_xmp_packets(const JpegXmpPartition& parts,
                        PreparedTransferBundle* bundle) noexcept;

}  // namespace openmeta::detail
