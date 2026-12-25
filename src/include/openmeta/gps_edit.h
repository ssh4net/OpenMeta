// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/api.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

/**
 * \file gps_edit.h
 * \brief Transactional primary camera position updates in existing images.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr uint32_t kGpsPositionEditContractVersion = 1U;

enum class GpsEditAction : uint8_t { Keep, Set, Remove };

enum class GpsXmpPolicy : uint8_t {
    /// Refuse conflicting position properties in the existing embedded packet.
    FailOnConflict,
    /// Change or remove corresponding existing properties, preserving all
    /// other XML bytes. Never create a packet or edit a sibling sidecar.
    SyncExisting,
    /// Explicitly leave embedded XMP untouched, even if it will disagree.
    PreserveExisting,
};

/// Position is always a latitude/longitude pair. Altitude is independent.
/// Each Set requires an explicit precision from 0 to 7 decimal places.
struct GpsPositionEdit final {
    GpsEditAction position   = GpsEditAction::Keep;
    double latitude_deg      = 0;
    double longitude_deg     = 0;
    uint32_t second_decimals = UINT32_MAX;

    GpsEditAction altitude            = GpsEditAction::Keep;
    double altitude_above_sea_level_m = 0;
    uint32_t altitude_decimals        = UINT32_MAX;

    GpsXmpPolicy xmp_policy = GpsXmpPolicy::FailOnConflict;
    /// Optional limits on the entire input and output. Zero imposes no
    /// additional file limit. Metadata and container limits still apply.
    uint64_t max_file_bytes   = 0U;
    uint64_t max_output_bytes = 0U;
};

enum class GpsEditStatus : uint8_t {
    Ok,
    InvalidArgument,
    Unsupported,
    Malformed,
    LimitExceeded,
    XmpConflict,
    OpenFailed,
    OutputExists,
    WriteFailed,
    UnsafeTarget,
    InternalError,
};

/// Counts are per native GPS tag or existing XMP property. On failure these
/// describe planning only. No output is published and changed remains false.
struct GpsPositionEditResult final {
    GpsEditStatus status = GpsEditStatus::Ok;
    std::string message;
    uint32_t native_added     = 0U;
    uint32_t native_updated   = 0U;
    uint32_t native_removed   = 0U;
    uint32_t native_unchanged = 0U;
    uint32_t xmp_updated      = 0U;
    uint32_t xmp_removed      = 0U;
    uint32_t xmp_unchanged    = 0U;
    uint32_t xmp_conflicts    = 0U;
    uint64_t output_size      = 0U;
    bool changed              = false;

    bool ok() const noexcept { return status == GpsEditStatus::Ok; }
};

/// Edit a JPEG, PNG or TIFF using its own GPSVersionID and byte order.
/// Preserve unselected native fields, image data and other carriers.
/// Changed TIFF directories clear superseded values when their storage can
/// be separated from live data. Aliases and opaque data can retain a copy.
/// Use a separate sanitization step if disclosure requires complete erasure.
/// On failure the output vector is unchanged. The input may alias the output.
GpsPositionEditResult
edit_gps_position(std::span<const std::byte> input, const GpsPositionEdit& edit,
                  std::vector<std::byte>* output);

/// Publish the complete result by atomic file replacement. Passing the same
/// path requires overwrite_output. The caller must serialize competing writes.
GpsPositionEditResult
edit_gps_position_file(const char* input_path, const char* output_path,
                       const GpsPositionEdit& edit,
                       bool overwrite_output = false);

const char*
gps_edit_status_name(GpsEditStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
