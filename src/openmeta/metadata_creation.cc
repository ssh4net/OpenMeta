// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_creation.h"

#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"

#include "metadata_logical_field_internal.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string_view>
#include <utility>

namespace openmeta {
namespace {

    static_assert(std::numeric_limits<double>::is_iec559);
    static_assert(std::numeric_limits<double>::digits == 53);

    struct UInt128 final {
        uint64_t high = 0U;
        uint64_t low  = 0U;
    };

    static UInt128 multiply_u64(uint64_t a, uint64_t b) noexcept
    {
        constexpr uint64_t kMask = 0xffffffffULL;
        const uint64_t a0        = a & kMask;
        const uint64_t a1        = a >> 32U;
        const uint64_t b0        = b & kMask;
        const uint64_t b1        = b >> 32U;
        const uint64_t p00       = a0 * b0;
        const uint64_t p01       = a0 * b1;
        const uint64_t p10       = a1 * b0;
        const uint64_t p11       = a1 * b1;
        const uint64_t middle    = (p00 >> 32U) + (p01 & kMask) + (p10 & kMask);
        UInt128 result;
        result.low  = (p00 & kMask) | (middle << 32U);
        result.high = p11 + (p01 >> 32U) + (p10 >> 32U) + (middle >> 32U);
        return result;
    }

    static bool u128_bit(UInt128 value, uint32_t bit) noexcept
    {
        if (bit < 64U) {
            return ((value.low >> bit) & 1U) != 0U;
        }
        if (bit < 128U) {
            return ((value.high >> (bit - 64U)) & 1U) != 0U;
        }
        return false;
    }

    static bool u128_any_low_bits(UInt128 value, uint32_t count) noexcept
    {
        if (count == 0U) {
            return false;
        }
        if (count < 64U) {
            return (value.low & ((uint64_t { 1U } << count) - 1U)) != 0U;
        }
        if (count == 64U) {
            return value.low != 0U;
        }
        const uint32_t high_bits = count - 64U;
        const uint64_t high_mask = (uint64_t { 1U } << high_bits) - 1U;
        return value.low != 0U || (value.high & high_mask) != 0U;
    }

    static bool round_binary64_scaled(double value, uint64_t scale,
                                      uint64_t* out) noexcept
    {
        if (!out || !std::isfinite(value) || value < 0.0 || scale == 0U) {
            return false;
        }
        static_assert(sizeof(double) == sizeof(uint64_t));
        const uint64_t bits          = std::bit_cast<uint64_t>(value);
        const uint64_t fraction      = bits & ((uint64_t { 1U } << 52U) - 1U);
        const uint32_t exponent_bits = static_cast<uint32_t>((bits >> 52U)
                                                             & 0x7ffU);
        uint64_t mantissa            = fraction;
        int32_t exponent2            = -1074;
        if (exponent_bits != 0U) {
            mantissa |= uint64_t { 1U } << 52U;
            exponent2 = static_cast<int32_t>(exponent_bits) - 1075;
        }

        UInt128 product = multiply_u64(mantissa, scale);
        if (exponent2 >= 0) {
            return false;
        }
        const uint32_t denominator_shift = static_cast<uint32_t>(-exponent2);
        uint64_t quotient                = 0U;
        if (denominator_shift < 64U) {
            quotient = (product.low >> denominator_shift)
                       | (product.high << (64U - denominator_shift));
            if ((product.high >> denominator_shift) != 0U) {
                return false;
            }
        } else if (denominator_shift == 64U) {
            quotient = product.high;
        } else if (denominator_shift < 128U) {
            quotient = product.high >> (denominator_shift - 64U);
        }
        if (denominator_shift <= 128U) {
            const bool halfway = u128_bit(product, denominator_shift - 1U);
            const bool above_half
                = halfway && u128_any_low_bits(product, denominator_shift - 1U);
            if (above_half || (halfway && (quotient & 1U) != 0U)) {
                if (quotient == std::numeric_limits<uint64_t>::max()) {
                    return false;
                }
                ++quotient;
            }
        }
        *out = quotient;
        return true;
    }

    static bool is_angle_kind(MetadataCreationFieldKind kind) noexcept
    {
        return kind == MetadataCreationFieldKind::GpsLatitude
               || kind == MetadataCreationFieldKind::GpsLongitude;
    }

    static bool normalize_rational(uint32_t numerator, uint32_t denominator,
                                   URational* output) noexcept
    {
        if (!output || denominator == 0U) {
            return false;
        }
        const uint32_t divisor = std::gcd(numerator, denominator);
        output->numer          = static_cast<uint32_t>(numerator / divisor);
        output->denom          = static_cast<uint32_t>(denominator / divisor);
        return true;
    }

    static bool limits_are_valid(const MetadataCreationLimits& limits) noexcept
    {
        return limits.max_fields != 0U
               && limits.max_fields <= kMetadataCreationMaxFields
               && limits.max_text_bytes_per_field != 0U
               && limits.max_text_bytes_per_field
                      <= kMetadataCreationMaxTextBytesPerField
               && limits.max_total_text_bytes != 0U
               && limits.max_total_text_bytes
                      <= kMetadataCreationMaxTotalTextBytes;
    }

    static bool append_creation_property(
        MetaStore* store, BlockId block, uint32_t order,
        const detail::MetadataLogicalFieldDescriptor& descriptor,
        std::string_view path, const MetaValue& value)
    {
        Entry entry;
        entry.key = make_xmp_property_key(store->arena(), descriptor.schema_ns,
                                          path);
        if (entry.key.data.xmp_property.schema_ns.size
                != descriptor.schema_ns.size()
            || entry.key.data.xmp_property.property_path.size != path.size()) {
            return false;
        }
        entry.value                 = value;
        entry.origin.block          = block;
        entry.origin.order_in_block = order;
        entry.flags                 = EntryFlags::Dirty;
        return store->add_entry(entry) != kInvalidEntryId;
    }

    static bool append_creation_entry(
        MetaStore* store, BlockId block, uint32_t order,
        const MetadataCreationField& field,
        const detail::MetadataLogicalFieldDescriptor& descriptor,
        uint32_t repeated_index)
    {
        std::array<char, 48U> indexed_path {};
        std::string_view property_path = descriptor.property_path;
        if (descriptor.repeated) {
            property_path = detail::metadata_logical_indexed_property_path(
                descriptor.property_path, repeated_index, &indexed_path);
            if (property_path.empty()) {
                return false;
            }
        }

        MetaValue primary;
        MetaValue companion;
        if (!detail::metadata_logical_field_values(store->arena(), field,
                                                   &primary, &companion)
            || !append_creation_property(store, block, order, descriptor,
                                         property_path, primary)) {
            return false;
        }
        return descriptor.companion_property_path.empty()
               || append_creation_property(store, block, order + 1U, descriptor,
                                           descriptor.companion_property_path,
                                           companion);
    }

    static MetadataCreationResult
    creation_error(MetadataCreationStatus status, uint32_t field_count,
                   uint32_t failed_field_index) noexcept
    {
        MetadataCreationResult result;
        result.status             = status;
        result.failed_field_index = failed_field_index;
        result.field_count        = field_count;
        return result;
    }

}  // namespace

MetadataCreationField
make_metadata_creation_text(MetadataCreationFieldKind kind,
                            std::string_view value) noexcept
{
    MetadataCreationField field;
    field.kind       = kind;
    field.value_kind = MetadataCreationValueKind::Text;
    field.text       = value;
    return field;
}


MetadataCreationField
make_metadata_creation_u32(MetadataCreationFieldKind kind,
                           uint32_t value) noexcept
{
    MetadataCreationField field;
    field.kind           = kind;
    field.value_kind     = MetadataCreationValueKind::UnsignedInteger;
    field.unsigned_value = value;
    return field;
}


MetadataCreationField
make_metadata_creation_i32(MetadataCreationFieldKind kind,
                           int32_t value) noexcept
{
    MetadataCreationField field;
    field.kind         = kind;
    field.value_kind   = MetadataCreationValueKind::SignedInteger;
    field.signed_value = value;
    return field;
}


MetadataCreationField
make_metadata_creation_urational(MetadataCreationFieldKind kind, uint32_t numer,
                                 uint32_t denom) noexcept
{
    MetadataCreationField field;
    field.kind           = kind;
    field.value_kind     = MetadataCreationValueKind::UnsignedRational;
    field.rational.numer = numer;
    field.rational.denom = denom;
    return field;
}


MetadataCreationField
make_metadata_creation_angle(MetadataCreationFieldKind kind, double degrees,
                             uint32_t second_decimals) noexcept
{
    MetadataCreationField field;
    field.kind       = kind;
    field.value_kind = MetadataCreationValueKind::GpsAngle;
    if (!is_angle_kind(kind) || !std::isfinite(degrees)
        || second_decimals > 7U) {
        return field;
    }
    const bool latitude = kind == MetadataCreationFieldKind::GpsLatitude;
    const double limit  = latitude ? 90.0 : 180.0;
    if (degrees < -limit || degrees > limit) {
        return field;
    }
    uint64_t scale = 1U;
    for (uint32_t i = 0U; i < second_decimals; ++i) {
        scale *= 10U;
    }
    const uint64_t ticks_per_degree = 3600U * scale;
    const double magnitude = std::signbit(degrees) ? -degrees : degrees;
    uint64_t total_ticks   = 0U;
    if (!round_binary64_scaled(magnitude, ticks_per_degree, &total_ticks)) {
        return field;
    }
    const uint64_t ticks_per_minute = 60U * scale;
    const uint64_t ticks_per_second = scale;
    const uint64_t whole_degrees    = total_ticks / ticks_per_degree;
    const uint64_t remainder_degree = total_ticks % ticks_per_degree;
    const uint64_t whole_minutes    = remainder_degree / ticks_per_minute;
    const uint64_t seconds_ticks    = remainder_degree % ticks_per_minute;
    const uint64_t divisor          = std::gcd(seconds_ticks, ticks_per_second);
    field.gps_angle.degrees         = static_cast<uint32_t>(whole_degrees);
    field.gps_angle.minutes         = static_cast<uint32_t>(whole_minutes);
    field.gps_angle.seconds
        = { static_cast<uint32_t>(seconds_ticks / divisor),
            static_cast<uint32_t>(ticks_per_second / divisor) };
    if (latitude) {
        field.gps_angle.hemisphere = std::signbit(degrees) ? 'S' : 'N';
    } else {
        field.gps_angle.hemisphere = std::signbit(degrees) ? 'W' : 'E';
    }
    field.gps_angle.valid = true;
    return field;
}


MetadataCreationField
make_metadata_creation_angle_dms(MetadataCreationFieldKind kind,
                                 uint32_t degrees, uint32_t minutes,
                                 uint32_t seconds_numer, uint32_t seconds_denom,
                                 char hemisphere) noexcept
{
    MetadataCreationField field;
    field.kind       = kind;
    field.value_kind = MetadataCreationValueKind::GpsAngle;
    URational seconds;
    if (!is_angle_kind(kind)
        || !normalize_rational(seconds_numer, seconds_denom, &seconds)) {
        return field;
    }
    field.gps_angle.degrees    = degrees;
    field.gps_angle.minutes    = minutes;
    field.gps_angle.seconds    = seconds;
    field.gps_angle.hemisphere = hemisphere;
    field.gps_angle.valid
        = detail::metadata_logical_angle_is_valid(kind, field.gps_angle);
    return field;
}


MetadataCreationField
make_metadata_creation_altitude(double signed_metres,
                                uint32_t decimal_digits) noexcept
{
    MetadataCreationField field;
    field.kind       = MetadataCreationFieldKind::GpsAltitude;
    field.value_kind = MetadataCreationValueKind::GpsAltitude;
    if (!std::isfinite(signed_metres) || decimal_digits > 7U) {
        return field;
    }
    const double magnitude = std::signbit(signed_metres) ? -signed_metres
                                                         : signed_metres;
    if (magnitude > static_cast<double>(std::numeric_limits<uint32_t>::max())) {
        return field;
    }
    uint64_t scale = 1U;
    for (uint32_t i = 0U; i < decimal_digits; ++i) {
        scale *= 10U;
    }
    uint64_t ticks = 0U;
    if (!round_binary64_scaled(magnitude, scale, &ticks)) {
        return field;
    }
    const uint64_t divisor     = std::gcd(ticks, scale);
    const uint64_t numerator   = ticks / divisor;
    const uint64_t denominator = scale / divisor;
    if (numerator > std::numeric_limits<uint32_t>::max()
        || denominator > std::numeric_limits<uint32_t>::max()) {
        return field;
    }
    field.gps_altitude.magnitude = { static_cast<uint32_t>(numerator),
                                     static_cast<uint32_t>(denominator) };
    field.gps_altitude.reference = std::signbit(signed_metres) ? 1U : 0U;
    field.gps_altitude.valid     = true;
    return field;
}


MetadataCreationField
make_metadata_creation_altitude_rational(uint32_t magnitude_numer,
                                         uint32_t magnitude_denom,
                                         uint8_t reference) noexcept
{
    MetadataCreationField field;
    field.kind       = MetadataCreationFieldKind::GpsAltitude;
    field.value_kind = MetadataCreationValueKind::GpsAltitude;
    if (reference > 1U
        || !normalize_rational(magnitude_numer, magnitude_denom,
                               &field.gps_altitude.magnitude)) {
        return field;
    }
    field.gps_altitude.reference = reference;
    field.gps_altitude.valid     = true;
    return field;
}


MetadataCreationField
make_metadata_creation_direction(uint32_t degrees_numer, uint32_t degrees_denom,
                                 char reference) noexcept
{
    MetadataCreationField field;
    field.kind       = MetadataCreationFieldKind::GpsImageDirection;
    field.value_kind = MetadataCreationValueKind::GpsDirection;
    if ((reference != 'T' && reference != 'M') || degrees_denom == 0U
        || static_cast<uint64_t>(degrees_numer)
               >= static_cast<uint64_t>(360U) * degrees_denom
        || !normalize_rational(degrees_numer, degrees_denom,
                               &field.gps_direction.degrees)) {
        return field;
    }
    field.gps_direction.reference = reference;
    field.gps_direction.valid     = true;
    return field;
}


MetadataCreationResult
create_metadata(const MetadataCreationRequest& request, MetaStore* out_store)
{
    const uint32_t field_count
        = request.fields.size() > std::numeric_limits<uint32_t>::max()
              ? std::numeric_limits<uint32_t>::max()
              : static_cast<uint32_t>(request.fields.size());
    if (!out_store) {
        return creation_error(MetadataCreationStatus::NullOutput, field_count,
                              kInvalidMetadataCreationFieldIndex);
    }
    if (!limits_are_valid(request.limits)) {
        return creation_error(MetadataCreationStatus::InvalidLimits,
                              field_count, kInvalidMetadataCreationFieldIndex);
    }
    if (request.fields.size() > request.limits.max_fields
        || request.fields.size() > kMetadataCreationMaxFields) {
        return creation_error(MetadataCreationStatus::TooManyFields,
                              field_count, kInvalidMetadataCreationFieldIndex);
    }

    std::array<bool, detail::kMetadataLogicalFieldKindCount> seen {};
    uint64_t total_text_bytes = 0U;
    for (uint32_t i = 0U; i < field_count; ++i) {
        const MetadataCreationField& field = request.fields[i];
        detail::MetadataLogicalFieldDescriptor descriptor;
        if (!detail::metadata_logical_field_descriptor(field.kind, &descriptor)
            || !detail::metadata_logical_value_kind_matches(field, descriptor)) {
            return creation_error(MetadataCreationStatus::WrongValueKind,
                                  field_count, i);
        }

        const size_t kind_index = static_cast<size_t>(field.kind);
        if (kind_index >= seen.size()) {
            return creation_error(MetadataCreationStatus::WrongValueKind,
                                  field_count, i);
        }
        if (!descriptor.repeated && seen[kind_index]) {
            return creation_error(MetadataCreationStatus::DuplicateSingleton,
                                  field_count, i);
        }
        seen[kind_index] = true;

        if (field.value_kind == MetadataCreationValueKind::Text) {
            if (field.text.empty()) {
                return creation_error(MetadataCreationStatus::EmptyText,
                                      field_count, i);
            }
            if (field.text.size() > request.limits.max_text_bytes_per_field
                || field.text.size() > kMetadataCreationMaxTextBytesPerField) {
                return creation_error(MetadataCreationStatus::TextTooLong,
                                      field_count, i);
            }
            total_text_bytes += field.text.size();
            if (total_text_bytes > request.limits.max_total_text_bytes
                || total_text_bytes > kMetadataCreationMaxTotalTextBytes) {
                return creation_error(MetadataCreationStatus::TotalTextTooLong,
                                      field_count, i);
            }
            if (!detail::metadata_logical_text_is_valid(field.text)) {
                return creation_error(MetadataCreationStatus::InvalidText,
                                      field_count, i);
            }
        }
        if (!detail::metadata_logical_field_value_is_valid(field)) {
            return creation_error(MetadataCreationStatus::InvalidValue,
                                  field_count, i);
        }
    }

    MetaStore created;
    uint32_t entries_created = 0U;
    if (field_count != 0U) {
        const BlockId block = created.add_block(BlockInfo {});
        if (block == kInvalidBlockId) {
            return creation_error(MetadataCreationStatus::InternalError,
                                  field_count,
                                  kInvalidMetadataCreationFieldIndex);
        }

        uint32_t creator_index = 0U;
        uint32_t keyword_index = 0U;
        for (uint32_t i = 0U; i < field_count; ++i) {
            const MetadataCreationField& field = request.fields[i];
            detail::MetadataLogicalFieldDescriptor descriptor;
            if (!detail::metadata_logical_field_descriptor(field.kind,
                                                           &descriptor)) {
                return creation_error(MetadataCreationStatus::InternalError,
                                      field_count, i);
            }
            uint32_t repeated_index = 0U;
            if (field.kind == MetadataCreationFieldKind::Creator) {
                repeated_index = ++creator_index;
            } else if (field.kind == MetadataCreationFieldKind::Keyword) {
                repeated_index = ++keyword_index;
            }
            if (!append_creation_entry(&created, block, entries_created, field,
                                       descriptor, repeated_index)) {
                return creation_error(MetadataCreationStatus::InternalError,
                                      field_count, i);
            }
            entries_created += descriptor.companion_property_path.empty() ? 1U
                                                                          : 2U;
        }
    }

    created.finalize();
    *out_store = std::move(created);

    MetadataCreationResult result;
    result.field_count     = field_count;
    result.entries_created = entries_created;
    return result;
}


const char*
metadata_creation_field_kind_name(MetadataCreationFieldKind kind) noexcept
{
    switch (kind) {
    case MetadataCreationFieldKind::Title: return "title";
    case MetadataCreationFieldKind::Description: return "description";
    case MetadataCreationFieldKind::Creator: return "creator";
    case MetadataCreationFieldKind::Keyword: return "keyword";
    case MetadataCreationFieldKind::Copyright: return "copyright";
    case MetadataCreationFieldKind::RightsUsageTerms:
        return "rights_usage_terms";
    case MetadataCreationFieldKind::Credit: return "credit";
    case MetadataCreationFieldKind::Source: return "source";
    case MetadataCreationFieldKind::CreateDate: return "create_date";
    case MetadataCreationFieldKind::ModifyDate: return "modify_date";
    case MetadataCreationFieldKind::Rating: return "rating";
    case MetadataCreationFieldKind::Label: return "label";
    case MetadataCreationFieldKind::CameraMake: return "camera_make";
    case MetadataCreationFieldKind::CameraModel: return "camera_model";
    case MetadataCreationFieldKind::Software: return "software";
    case MetadataCreationFieldKind::DateTimeOriginal:
        return "date_time_original";
    case MetadataCreationFieldKind::Orientation: return "orientation";
    case MetadataCreationFieldKind::PixelWidth: return "pixel_width";
    case MetadataCreationFieldKind::PixelHeight: return "pixel_height";
    case MetadataCreationFieldKind::ColorSpace: return "color_space";
    case MetadataCreationFieldKind::ExposureTime: return "exposure_time";
    case MetadataCreationFieldKind::FNumber: return "f_number";
    case MetadataCreationFieldKind::IsoSensitivity: return "iso_sensitivity";
    case MetadataCreationFieldKind::FocalLength: return "focal_length";
    case MetadataCreationFieldKind::GpsLatitude: return "gps_latitude";
    case MetadataCreationFieldKind::GpsLongitude: return "gps_longitude";
    case MetadataCreationFieldKind::GpsAltitude: return "gps_altitude";
    case MetadataCreationFieldKind::GpsTimestamp: return "gps_timestamp";
    case MetadataCreationFieldKind::GpsImageDirection:
        return "gps_image_direction";
    case MetadataCreationFieldKind::GpsHorizontalError:
        return "gps_horizontal_error";
    case MetadataCreationFieldKind::GpsMapDatum: return "gps_map_datum";
    case MetadataCreationFieldKind::FocalLengthIn35mmFilm:
        return "focal_length_in_35mm_film";
    case MetadataCreationFieldKind::LensMake: return "lens_make";
    case MetadataCreationFieldKind::LensModel: return "lens_model";
    case MetadataCreationFieldKind::SubjectDistance: return "subject_distance";
    case MetadataCreationFieldKind::DigitalSourceType:
        return "digital_source_type";
    }
    return "unknown";
}


const char*
metadata_creation_status_name(MetadataCreationStatus status) noexcept
{
    switch (status) {
    case MetadataCreationStatus::Ok: return "ok";
    case MetadataCreationStatus::NullOutput: return "null_output";
    case MetadataCreationStatus::InvalidLimits: return "invalid_limits";
    case MetadataCreationStatus::TooManyFields: return "too_many_fields";
    case MetadataCreationStatus::WrongValueKind: return "wrong_value_kind";
    case MetadataCreationStatus::EmptyText: return "empty_text";
    case MetadataCreationStatus::TextTooLong: return "text_too_long";
    case MetadataCreationStatus::TotalTextTooLong: return "total_text_too_long";
    case MetadataCreationStatus::InvalidText: return "invalid_text";
    case MetadataCreationStatus::InvalidValue: return "invalid_value";
    case MetadataCreationStatus::DuplicateSingleton:
        return "duplicate_singleton";
    case MetadataCreationStatus::InternalError: return "internal_error";
    }
    return "unknown";
}

}  // namespace openmeta
