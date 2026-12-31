// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace openmeta::detail {

bool
looks_like_xmp_packet(std::span<const std::byte> bytes, uint64_t work_left,
                      bool* limited) noexcept;

bool
is_empty_jpeg_xmp_packet(std::span<const std::byte> packet) noexcept;

}  // namespace openmeta::detail
