// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <span>

namespace openmeta::detail {

[[nodiscard]] bool
verify_png_metadata_edit(std::span<const std::byte> before,
                         std::span<const std::byte> after, bool changed_exif,
                         bool changed_xmp) noexcept;

[[nodiscard]] bool
verify_webp_metadata_edit(std::span<const std::byte> before,
                          std::span<const std::byte> after, bool changed_exif,
                          bool changed_xmp) noexcept;

}  // namespace openmeta::detail
