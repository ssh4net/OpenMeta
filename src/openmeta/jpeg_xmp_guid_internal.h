// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstddef>
#include <span>

namespace openmeta::detail {

using JpegXmpGuid = std::array<char, 32>;

// Adobe XMP Part 3, 1.1.3.1. Uppercase ASCII, without a trailing zero.
// This is a packet association identifier, never an authenticity check.
JpegXmpGuid
jpeg_extended_xmp_guid(std::span<const std::byte> data) noexcept;

// Some cameras write lowercase hexadecimal IDs. Keep physical linkage
// byte-exact and allow both spellings only when verifying the digest.
bool
jpeg_extended_xmp_guid_matches(std::span<const std::byte> data,
                               const JpegXmpGuid& id) noexcept;

}  // namespace openmeta::detail
