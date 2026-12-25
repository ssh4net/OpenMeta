// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/container_scan.h"
#include "openmeta/gps_edit.h"

#include <array>
#include <string_view>

namespace openmeta::gps_edit_internal {

inline constexpr std::array<std::string_view, 4> kProperties {
    "GPSLatitude", "GPSLongitude", "GPSAltitude", "GPSAltitudeRef"
};

struct Values final {
    std::array<std::string, kProperties.size()> text;
    std::vector<std::byte> tiff;
    std::vector<uint16_t> removals;
};

bool
prepare_values(const GpsPositionEdit& edit, std::span<const std::byte> version,
               Values* values, GpsPositionEditResult* result);

bool
xmp_value_matches(size_t field, std::string_view existing,
                  std::string_view replacement);

bool
update_xmp(std::span<const std::byte> packet, const GpsPositionEdit& edit,
           const Values& values, std::vector<std::byte>* rewritten,
           GpsPositionEditResult* result);

inline bool
fail(GpsPositionEditResult* result, GpsEditStatus status,
     std::string_view message)
{
    result->status  = status;
    result->message = message;
    return false;
}

// Empty vectors mean that the corresponding original carrier stays in place.
struct CarrierChanges final {
    // If a MakerNote or an uninspected child may carry absolute offsets,
    // changing a preceding packet must not relocate this EXIF carrier.
    bool fixed_exif_offset = false;
    std::vector<std::byte> tiff;
    std::vector<std::byte> xmp;
};

bool
rewrite_tiff(std::span<const std::byte> tiff, ContainerFormat format,
             std::span<const std::byte> outer_xmp, const GpsPositionEdit& edit,
             CarrierChanges* replacement, GpsPositionEditResult* result);

bool
valid_png_crc(std::span<const std::byte> chunk) noexcept;

bool
serialize_carrier(ContainerFormat format, ContainerBlockKind kind,
                  std::span<const std::byte> prefix,
                  std::span<const std::byte> payload,
                  std::vector<std::byte>* frame);

}  // namespace openmeta::gps_edit_internal
