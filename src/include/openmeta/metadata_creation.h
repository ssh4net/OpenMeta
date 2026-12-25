// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/api.h"

#include "openmeta/meta_store.h"

#include <cstdint>
#include <span>
#include <string_view>

/**
 * \file metadata_creation.h
 * \brief Bounded construction of fresh portable metadata stores.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

/// Stable metadata creation contract version.
inline constexpr uint32_t kMetadataCreationContractVersion = 3U;

inline constexpr uint32_t kMetadataCreationMaxFields            = 1024U;
inline constexpr uint32_t kMetadataCreationMaxTextBytesPerField = 1024U * 1024U;
inline constexpr uint64_t kMetadataCreationMaxTotalTextBytes    = 8ULL * 1024ULL
                                                               * 1024ULL;
inline constexpr uint32_t kInvalidMetadataCreationFieldIndex = 0xffffffffU;

/// Logical portable field accepted by `create_metadata(...)`.
enum class MetadataCreationFieldKind : uint8_t {
    Title,
    Description,
    Creator,
    Keyword,
    Copyright,
    RightsUsageTerms,
    Credit,
    Source,
    /// XMP accepts YYYY, YYYY-MM, YYYY-MM-DD, or full ISO date-time with an
    /// optional fraction and UTC offset.
    CreateDate,
    /// XMP accepts YYYY, YYYY-MM, YYYY-MM-DD, or full ISO date-time with an
    /// optional fraction and UTC offset.
    ModifyDate,
    Rating,
    Label,
    CameraMake,
    CameraModel,
    Software,
    /// XMP accepts YYYY, YYYY-MM, YYYY-MM-DD, or full ISO date-time with an
    /// optional fraction and UTC offset.
    DateTimeOriginal,
    Orientation,
    PixelWidth,
    PixelHeight,
    ColorSpace,
    ExposureTime,
    FNumber,
    IsoSensitivity,
    FocalLength,
    GpsLatitude,
    GpsLongitude,
    GpsAltitude,
    GpsTimestamp,
    GpsImageDirection,
    GpsHorizontalError,
    GpsMapDatum,
    FocalLengthIn35mmFilm,
    /// Lens identity uses canonical exifEX properties; edits also recognize
    /// historical properties in the exif namespace.
    LensMake,
    /// Lens identity uses canonical exifEX properties; edits also recognize
    /// historical properties in the exif namespace.
    LensModel,
    /// Positive finite rational subject distance in metres. UINT32_MAX
    /// numerators are reserved by EXIF as the infinity sentinel.
    SubjectDistance,
    /// Canonical IPTC Digital Source Type URI: http://cv.iptc.org/newscodes/
    /// digitalsourcetype/ followed by one safe, unreserved token.
    DigitalSourceType,
};

/// Input value representation for one creation field.
enum class MetadataCreationValueKind : uint8_t {
    Text,
    UnsignedInteger,
    SignedInteger,
    UnsignedRational,
    GpsAngle,
    GpsAltitude,
    GpsDirection,
};

/// Exact normalized DMS angle. `seconds` is reduced and `hemisphere` is N/S/E/W.
struct MetadataCreationGpsAngle final {
    uint32_t degrees = 0U;
    uint32_t minutes = 0U;
    URational seconds;
    char hemisphere = '\0';
    bool valid      = false;
};

/// Exact nonnegative altitude magnitude and EXIF GPSAltitudeRef (0 or 1).
struct MetadataCreationGpsAltitude final {
    URational magnitude;
    uint8_t reference = 0U;
    bool valid        = false;
};

/// Exact image direction and EXIF GPSImgDirectionRef (T or M).
struct MetadataCreationGpsDirection final {
    URational degrees;
    char reference = '\0';
    bool valid     = false;
};

/// One logical field supplied by a host application.
struct MetadataCreationField final {
    MetadataCreationFieldKind kind       = MetadataCreationFieldKind::Title;
    MetadataCreationValueKind value_kind = MetadataCreationValueKind::Text;
    std::string_view text;
    uint32_t unsigned_value = 0U;
    int32_t signed_value    = 0;
    URational rational;
    MetadataCreationGpsAngle gps_angle;
    MetadataCreationGpsAltitude gps_altitude;
    MetadataCreationGpsDirection gps_direction;
};

/// Creates a text-valued field without copying \p value.
MetadataCreationField
make_metadata_creation_text(MetadataCreationFieldKind kind,
                            std::string_view value) noexcept;

/// Creates an unsigned-integer-valued field.
MetadataCreationField
make_metadata_creation_u32(MetadataCreationFieldKind kind,
                           uint32_t value) noexcept;

/// Creates a signed-integer-valued field.
MetadataCreationField
make_metadata_creation_i32(MetadataCreationFieldKind kind,
                           int32_t value) noexcept;

/// Creates an unsigned-rational-valued field.
MetadataCreationField
make_metadata_creation_urational(MetadataCreationFieldKind kind, uint32_t numer,
                                 uint32_t denom) noexcept;

/// Converts signed decimal degrees to exact normalized DMS, rounding the
/// binary64 input once to 0..7 fractional second digits with ties to even.
/// The returned `gps_angle.valid` is false for unsupported kinds or values.
MetadataCreationField
make_metadata_creation_angle(MetadataCreationFieldKind kind, double degrees,
                             uint32_t second_decimals) noexcept;

/// Creates an exact DMS angle when its seconds rational has a finite decimal
/// representation accepted by the GPS translator. No approximation is made.
MetadataCreationField
make_metadata_creation_angle_dms(MetadataCreationFieldKind kind,
                                 uint32_t degrees, uint32_t minutes,
                                 uint32_t seconds_numer, uint32_t seconds_denom,
                                 char hemisphere) noexcept;

/// Converts signed metres to a nonnegative exact rational magnitude and
/// sea-level reference, rounded once to 0..7 decimal places with ties to even.
MetadataCreationField
make_metadata_creation_altitude(double signed_metres,
                                uint32_t decimal_digits) noexcept;

/// Creates an exact altitude magnitude plus EXIF reference (0 above, 1 below).
MetadataCreationField
make_metadata_creation_altitude_rational(uint32_t magnitude_numer,
                                         uint32_t magnitude_denom,
                                         uint8_t reference) noexcept;

/// Creates an exact image direction plus true/magnetic north reference.
MetadataCreationField
make_metadata_creation_direction(uint32_t degrees_numer, uint32_t degrees_denom,
                                 char reference) noexcept;

/// Caller-selected limits, bounded by the public hard maxima above.
struct MetadataCreationLimits final {
    uint32_t max_fields               = kMetadataCreationMaxFields;
    uint32_t max_text_bytes_per_field = kMetadataCreationMaxTextBytesPerField;
    uint64_t max_total_text_bytes     = kMetadataCreationMaxTotalTextBytes;
};

/// Stable creation request.
struct MetadataCreationRequest final {
    std::span<const MetadataCreationField> fields;
    MetadataCreationLimits limits;
};

/// Status returned by `create_metadata(...)`.
enum class MetadataCreationStatus : uint8_t {
    Ok,
    NullOutput,
    InvalidLimits,
    TooManyFields,
    WrongValueKind,
    EmptyText,
    TextTooLong,
    TotalTextTooLong,
    InvalidText,
    InvalidValue,
    DuplicateSingleton,
    InternalError,
};

/// Result details for one creation request.
struct MetadataCreationResult final {
    MetadataCreationStatus status = MetadataCreationStatus::Ok;
    uint32_t failed_field_index   = kInvalidMetadataCreationFieldIndex;
    uint32_t field_count          = 0U;
    uint32_t entries_created      = 0U;
};

/**
 * \brief Builds a finalized store containing canonical portable-XMP entries.
 *
 * Validation is transactional: on any non-Ok result, \p out_store is not
 * modified. Creator and Keyword fields are additive and preserve request order;
 * every other field is a singleton. Text must be non-empty, valid UTF-8, and
 * valid XML 1.0 character data.
 *
 * The output representation is intentionally portable XMP. Projecting these
 * logical values into EXIF or IPTC wire fields belongs to the Translation
 * stage. Entries are marked \ref EntryFlags::Dirty and can be passed directly
 * to existing portable-XMP and metadata-transfer APIs.
 *
 * The function keeps no global state. Concurrent calls are safe when each call
 * uses a distinct output store.
 */
MetadataCreationResult
create_metadata(const MetadataCreationRequest& request, MetaStore* out_store);

const char*
metadata_creation_field_kind_name(MetadataCreationFieldKind kind) noexcept;

const char*
metadata_creation_status_name(MetadataCreationStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
