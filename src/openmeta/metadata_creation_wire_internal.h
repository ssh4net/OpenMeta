// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <span>

namespace openmeta::detail {

// Only explicit same-image deletions may end with no physical carrier.
// An omitted or failed creation must still fail the preservation check.
struct NamedCarrierRemovals final {
    bool exif = false;
    bool xmp  = false;
    bool iptc = false;
};

[[nodiscard]] bool
verify_png_metadata_edit(std::span<const std::byte> before,
                         std::span<const std::byte> after, bool changed_exif,
                         bool changed_xmp,
                         NamedCarrierRemovals removed = {}) noexcept;

[[nodiscard]] bool
verify_webp_metadata_edit(std::span<const std::byte> before,
                          std::span<const std::byte> after, bool changed_exif,
                          bool changed_xmp,
                          NamedCarrierRemovals removed = {}) noexcept;

}  // namespace openmeta::detail
