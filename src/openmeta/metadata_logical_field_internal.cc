// SPDX-License-Identifier: Apache-2.0

#include "metadata_logical_field_internal.h"
#include "xmp_datetime_internal.h"

#include <charconv>
#include <cstdint>

namespace openmeta::detail {
namespace {

    static constexpr std::string_view kXmpNsDc
        = "http://purl.org/dc/elements/1.1/";
    static constexpr std::string_view kXmpNsExif
        = "http://ns.adobe.com/exif/1.0/";
    static constexpr std::string_view kXmpNsExifEX = "http://cipa.jp/exif/1.0/";
    static constexpr std::string_view kXmpNsIptc4xmpExt
        = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
    static constexpr std::string_view kXmpNsPhotoshop
        = "http://ns.adobe.com/photoshop/1.0/";
    static constexpr std::string_view kXmpNsTiff
        = "http://ns.adobe.com/tiff/1.0/";
    static constexpr std::string_view kXmpNsXmp = "http://ns.adobe.com/xap/1.0/";
    static constexpr std::string_view kXmpNsXmpRights
        = "http://ns.adobe.com/xap/1.0/rights/";
    static constexpr std::string_view kIptcDigitalSourceTypePrefix
        = "http://cv.iptc.org/newscodes/digitalsourcetype/";

    static bool xml_code_point_is_valid(uint32_t cp) noexcept
    {
        return cp == 0x09U || cp == 0x0aU || cp == 0x0dU
               || (cp >= 0x20U && cp <= 0xd7ffU)
               || (cp >= 0xe000U && cp <= 0xfffdU)
               || (cp >= 0x10000U && cp <= 0x10ffffU);
    }

    static bool continuation(uint8_t byte) noexcept
    {
        return (byte & 0xc0U) == 0x80U;
    }

    static bool append_u64(char* storage, size_t capacity, size_t* written,
                           uint64_t value) noexcept
    {
        if (!storage || !written || *written >= capacity) {
            return false;
        }
        const std::to_chars_result converted
            = std::to_chars(storage + *written, storage + capacity, value);
        if (converted.ec != std::errc()) {
            return false;
        }
        *written = static_cast<size_t>(converted.ptr - storage);
        return true;
    }

    static bool append_rational(char* storage, size_t capacity, size_t* written,
                                URational value) noexcept
    {
        if (value.denom == 0U
            || !append_u64(storage, capacity, written, value.numer)) {
            return false;
        }
        if (value.denom == 1U) {
            return true;
        }
        if (*written >= capacity) {
            return false;
        }
        storage[(*written)++] = '/';
        return append_u64(storage, capacity, written, value.denom);
    }

    // The translator accepts finite decimals with a uint64_t scale. Long
    // division handles unreduced public payloads and never rounds a rational.
    static std::string_view format_angle(const MetadataCreationGpsAngle& angle,
                                         std::array<char, 64>& buffer) noexcept
    {
        size_t written     = 0U;
        const auto seconds = angle.seconds;
        if (!seconds.denom) {
            return {};
        }
        for (const uint32_t component : { angle.degrees, angle.minutes }) {
            if (!append_u64(buffer.data(), buffer.size(), &written, component)
                || written == buffer.size()) {
                return {};
            }
            buffer[written++] = ',';
        }
        if (!append_u64(buffer.data(), buffer.size(), &written,
                        seconds.numer / seconds.denom)) {
            return {};
        }
        uint64_t remainder = seconds.numer % seconds.denom;
        if (remainder) {
            // Three uint32 integers, two commas, decimal point, up to 19
            // fractional digits and a hemisphere fit in the 64-byte buffer.
            buffer[written++] = '.';
            for (unsigned i = 0; i < 19U && remainder; ++i) {
                remainder *= 10U;
                buffer[written++] = static_cast<char>(
                    '0' + remainder / seconds.denom);
                remainder %= seconds.denom;
            }
            if (remainder) {
                return {};
            }
        }
        buffer[written++] = angle.hemisphere;
        return { buffer.data(), written };
    }

}  // namespace

bool
metadata_logical_field_descriptor(MetadataCreationFieldKind kind,
                                  MetadataLogicalFieldDescriptor* out) noexcept
{
    if (!out) {
        return false;
    }

    switch (kind) {
    case MetadataCreationFieldKind::Title:
        *out = { kXmpNsDc, "title[@xml:lang=x-default]",
                 MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::Description:
        *out = { kXmpNsDc, "description[@xml:lang=x-default]",
                 MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::Creator:
        *out = { kXmpNsDc, "creator", MetadataCreationValueKind::Text, true };
        return true;
    case MetadataCreationFieldKind::Keyword:
        *out = { kXmpNsDc, "subject", MetadataCreationValueKind::Text, true };
        return true;
    case MetadataCreationFieldKind::Copyright:
        *out = { kXmpNsDc, "rights[@xml:lang=x-default]",
                 MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::RightsUsageTerms:
        *out = { kXmpNsXmpRights, "UsageTerms[@xml:lang=x-default]",
                 MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::Credit:
        *out = { kXmpNsPhotoshop, "Credit", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::Source:
        *out = { kXmpNsPhotoshop, "Source", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::CreateDate:
        *out = { kXmpNsXmp, "CreateDate", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::ModifyDate:
        *out = { kXmpNsXmp, "ModifyDate", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::Rating:
        *out = { kXmpNsXmp, "Rating", MetadataCreationValueKind::SignedInteger,
                 false };
        return true;
    case MetadataCreationFieldKind::Label:
        *out = { kXmpNsXmp, "Label", MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::CameraMake:
        *out = { kXmpNsTiff, "Make", MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::CameraModel:
        *out = { kXmpNsTiff, "Model", MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::Software:
        *out = { kXmpNsXmp, "CreatorTool", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::DateTimeOriginal:
        *out = { kXmpNsExif, "DateTimeOriginal",
                 MetadataCreationValueKind::Text, false };
        return true;
    case MetadataCreationFieldKind::Orientation:
        *out = { kXmpNsTiff, "Orientation",
                 MetadataCreationValueKind::UnsignedInteger, false };
        return true;
    case MetadataCreationFieldKind::PixelWidth:
        *out = { kXmpNsExif, "ExifImageWidth",
                 MetadataCreationValueKind::UnsignedInteger, false };
        return true;
    case MetadataCreationFieldKind::PixelHeight:
        *out = { kXmpNsExif, "ExifImageHeight",
                 MetadataCreationValueKind::UnsignedInteger, false };
        return true;
    case MetadataCreationFieldKind::ColorSpace:
        *out = { kXmpNsExif, "ColorSpace",
                 MetadataCreationValueKind::UnsignedInteger, false };
        return true;
    case MetadataCreationFieldKind::ExposureTime:
        *out = { kXmpNsExif, "ExposureTime",
                 MetadataCreationValueKind::UnsignedRational, false };
        return true;
    case MetadataCreationFieldKind::FNumber:
        *out = { kXmpNsExif, "FNumber",
                 MetadataCreationValueKind::UnsignedRational, false };
        return true;
    case MetadataCreationFieldKind::IsoSensitivity:
        *out = { kXmpNsExif, "ISO", MetadataCreationValueKind::UnsignedInteger,
                 false };
        return true;
    case MetadataCreationFieldKind::FocalLength:
        *out = { kXmpNsExif, "FocalLength",
                 MetadataCreationValueKind::UnsignedRational, false };
        return true;
    case MetadataCreationFieldKind::GpsLatitude:
        *out = { kXmpNsExif, "GPSLatitude", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::GpsLongitude:
        *out = { kXmpNsExif, "GPSLongitude", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::GpsAltitude:
        *out = { kXmpNsExif, "GPSAltitude",
                 MetadataCreationValueKind::GpsAltitude, false,
                 "GPSAltitudeRef" };
        return true;
    case MetadataCreationFieldKind::GpsTimestamp:
        *out = { kXmpNsExif, "GPSTimeStamp", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::GpsImageDirection:
        *out = { kXmpNsExif, "GPSImgDirection",
                 MetadataCreationValueKind::GpsDirection, false,
                 "GPSImgDirectionRef" };
        return true;
    case MetadataCreationFieldKind::GpsHorizontalError:
        *out = { kXmpNsExif, "GPSHPositioningError",
                 MetadataCreationValueKind::UnsignedRational, false };
        return true;
    case MetadataCreationFieldKind::GpsMapDatum:
        *out = { kXmpNsExif, "GPSMapDatum", MetadataCreationValueKind::Text,
                 false };
        return true;
    case MetadataCreationFieldKind::FocalLengthIn35mmFilm:
        *out = { kXmpNsExif,
                 "FocalLengthIn35mmFilm",
                 MetadataCreationValueKind::UnsignedInteger,
                 false,
                 {},
                 "FocalLengthIn35mmFormat" };
        return true;
    case MetadataCreationFieldKind::LensMake:
        *out = { kXmpNsExifEX, "LensMake", MetadataCreationValueKind::Text,
                 false,        {},         "LensMake",
                 kXmpNsExif };
        return true;
    case MetadataCreationFieldKind::LensModel:
        *out = { kXmpNsExifEX, "LensModel", MetadataCreationValueKind::Text,
                 false,        {},          "LensModel",
                 kXmpNsExif };
        return true;
    case MetadataCreationFieldKind::SubjectDistance:
        *out = { kXmpNsExif, "SubjectDistance",
                 MetadataCreationValueKind::UnsignedRational, false };
        return true;
    case MetadataCreationFieldKind::DigitalSourceType:
        *out = { kXmpNsIptc4xmpExt, "DigitalSourceType",
                 MetadataCreationValueKind::Text, false };
        return true;
    }
    return false;
}

bool
metadata_logical_text_is_valid(std::string_view text) noexcept
{
    size_t i = 0U;
    while (i < text.size()) {
        const uint8_t a = static_cast<uint8_t>(text[i]);
        uint32_t cp     = 0U;
        size_t count    = 0U;

        if (a <= 0x7fU) {
            cp    = a;
            count = 1U;
        } else if (a >= 0xc2U && a <= 0xdfU) {
            if (i + 1U >= text.size()) {
                return false;
            }
            const uint8_t b = static_cast<uint8_t>(text[i + 1U]);
            if (!continuation(b)) {
                return false;
            }
            cp = (static_cast<uint32_t>(a & 0x1fU) << 6U)
                 | static_cast<uint32_t>(b & 0x3fU);
            count = 2U;
        } else if (a >= 0xe0U && a <= 0xefU) {
            if (i + 2U >= text.size()) {
                return false;
            }
            const uint8_t b = static_cast<uint8_t>(text[i + 1U]);
            const uint8_t c = static_cast<uint8_t>(text[i + 2U]);
            if (!continuation(b) || !continuation(c)
                || (a == 0xe0U && b < 0xa0U) || (a == 0xedU && b > 0x9fU)) {
                return false;
            }
            cp = (static_cast<uint32_t>(a & 0x0fU) << 12U)
                 | (static_cast<uint32_t>(b & 0x3fU) << 6U)
                 | static_cast<uint32_t>(c & 0x3fU);
            count = 3U;
        } else if (a >= 0xf0U && a <= 0xf4U) {
            if (i + 3U >= text.size()) {
                return false;
            }
            const uint8_t b = static_cast<uint8_t>(text[i + 1U]);
            const uint8_t c = static_cast<uint8_t>(text[i + 2U]);
            const uint8_t d = static_cast<uint8_t>(text[i + 3U]);
            if (!continuation(b) || !continuation(c) || !continuation(d)
                || (a == 0xf0U && b < 0x90U) || (a == 0xf4U && b > 0x8fU)) {
                return false;
            }
            cp = (static_cast<uint32_t>(a & 0x07U) << 18U)
                 | (static_cast<uint32_t>(b & 0x3fU) << 12U)
                 | (static_cast<uint32_t>(c & 0x3fU) << 6U)
                 | static_cast<uint32_t>(d & 0x3fU);
            count = 4U;
        } else {
            return false;
        }

        if (!xml_code_point_is_valid(cp)) {
            return false;
        }
        i += count;
    }
    return true;
}

bool
metadata_logical_value_kind_matches(
    const MetadataCreationField& field,
    const MetadataLogicalFieldDescriptor& descriptor) noexcept
{
    using Kind  = MetadataCreationFieldKind;
    using Value = MetadataCreationValueKind;
    return field.value_kind == descriptor.value_kind
           || (field.value_kind == Value::GpsAngle
               && (field.kind == Kind::GpsLatitude
                   || field.kind == Kind::GpsLongitude))
           || (field.value_kind == Value::Text
               && field.kind == Kind::GpsHorizontalError);
}

bool
metadata_logical_angle_is_valid(MetadataCreationFieldKind kind,
                                const MetadataCreationGpsAngle& angle) noexcept
{
    std::array<char, 64> buffer {};
    return metadata_logical_gps_text_is_valid(kind,
                                              format_angle(angle, buffer));
}

static bool
metadata_logical_digital_source_type_is_valid(std::string_view value) noexcept
{
    if (!value.starts_with(kIptcDigitalSourceTypePrefix)) {
        return false;
    }
    const std::string_view token = value.substr(
        kIptcDigitalSourceTypePrefix.size());
    if (token.empty()) {
        return false;
    }
    for (const char character : token) {
        const bool alpha_numeric = (character >= 'A' && character <= 'Z')
                                   || (character >= 'a' && character <= 'z')
                                   || (character >= '0' && character <= '9');
        if (!alpha_numeric && character != '-' && character != '.'
            && character != '_' && character != '~') {
            return false;
        }
    }
    return token != "." && token != "..";
}

bool
metadata_logical_field_value_is_valid(const MetadataCreationField& field) noexcept
{
    switch (field.kind) {
    case MetadataCreationFieldKind::GpsLatitude:
    case MetadataCreationFieldKind::GpsLongitude:
        if (field.value_kind == MetadataCreationValueKind::Text) {
            return !field.text.empty()
                   && metadata_logical_gps_text_is_valid(field.kind,
                                                         field.text);
        }
        return field.value_kind == MetadataCreationValueKind::GpsAngle
               && field.gps_angle.valid
               && metadata_logical_angle_is_valid(field.kind, field.gps_angle);
    case MetadataCreationFieldKind::GpsAltitude:
        return field.value_kind == MetadataCreationValueKind::GpsAltitude
               && field.gps_altitude.valid
               && field.gps_altitude.magnitude.denom != 0U
               && field.gps_altitude.reference <= 1U;
    case MetadataCreationFieldKind::GpsTimestamp:
        return field.value_kind == MetadataCreationValueKind::Text
               && !field.text.empty()
               && metadata_logical_gps_text_is_valid(field.kind, field.text);
    case MetadataCreationFieldKind::GpsImageDirection:
        return field.value_kind == MetadataCreationValueKind::GpsDirection
               && field.gps_direction.valid
               && field.gps_direction.degrees.denom != 0U
               && static_cast<uint64_t>(field.gps_direction.degrees.numer)
                      < static_cast<uint64_t>(360U)
                            * field.gps_direction.degrees.denom
               && (field.gps_direction.reference == 'T'
                   || field.gps_direction.reference == 'M');
    case MetadataCreationFieldKind::GpsHorizontalError:
        if (field.value_kind == MetadataCreationValueKind::Text) {
            return !field.text.empty()
                   && metadata_logical_gps_text_is_valid(field.kind,
                                                         field.text);
        }
        return field.value_kind == MetadataCreationValueKind::UnsignedRational
               && field.rational.denom != 0U;
    case MetadataCreationFieldKind::GpsMapDatum:
        return field.value_kind == MetadataCreationValueKind::Text
               && !field.text.empty()
               && metadata_logical_gps_text_is_valid(field.kind, field.text);
    case MetadataCreationFieldKind::FocalLengthIn35mmFilm:
        return field.value_kind == MetadataCreationValueKind::UnsignedInteger
               && field.unsigned_value <= UINT16_MAX;  // zero denotes unknown
    case MetadataCreationFieldKind::CreateDate:
    case MetadataCreationFieldKind::DateTimeOriginal:
    case MetadataCreationFieldKind::ModifyDate: {
        if (field.value_kind != MetadataCreationValueKind::Text) {
            return false;
        }
        xmp_datetime::ParsedXmpDateTime parsed;
        return xmp_datetime::parse_xmp_datetime(field.text, &parsed, true);
    }
    case MetadataCreationFieldKind::SubjectDistance:
        return field.value_kind == MetadataCreationValueKind::UnsignedRational
               && field.rational.numer != 0U
               && field.rational.numer != UINT32_MAX
               && field.rational.denom != 0U;
    case MetadataCreationFieldKind::DigitalSourceType:
        return field.value_kind == MetadataCreationValueKind::Text
               && metadata_logical_digital_source_type_is_valid(field.text);
    case MetadataCreationFieldKind::Rating:
        return field.signed_value >= -1 && field.signed_value <= 5;
    case MetadataCreationFieldKind::Orientation:
        return field.unsigned_value >= 1U && field.unsigned_value <= 8U;
    case MetadataCreationFieldKind::PixelWidth:
    case MetadataCreationFieldKind::PixelHeight:
    case MetadataCreationFieldKind::IsoSensitivity:
        return field.unsigned_value != 0U;
    case MetadataCreationFieldKind::ColorSpace:
        return field.unsigned_value != 0U && field.unsigned_value <= 0xffffU;
    case MetadataCreationFieldKind::ExposureTime:
    case MetadataCreationFieldKind::FNumber:
    case MetadataCreationFieldKind::FocalLength:
        return field.rational.numer != 0U && field.rational.denom != 0U;
    default: return true;
    }
}

bool
metadata_logical_field_values(ByteArena& arena,
                              const MetadataCreationField& field,
                              MetaValue* primary, MetaValue* companion) noexcept
{
    using Value = MetadataCreationValueKind;
    std::array<char, 64> buffer {};
    std::string_view text;
    *companion = {};
    switch (field.value_kind) {
    case Value::UnsignedInteger:
        *primary = make_u32(field.unsigned_value);
        return true;
    case Value::SignedInteger:
        *primary = make_i32(field.signed_value);
        return true;
    case Value::UnsignedRational:
        *primary = make_urational(field.rational.numer, field.rational.denom);
        return true;
    case Value::Text: text = field.text; break;
    case Value::GpsAngle: text = format_angle(field.gps_angle, buffer); break;
    case Value::GpsAltitude:
    case Value::GpsDirection: {
        const bool altitude   = field.value_kind == Value::GpsAltitude;
        const URational value = altitude ? field.gps_altitude.magnitude
                                         : field.gps_direction.degrees;
        const char reference
            = altitude ? static_cast<char>('0' + field.gps_altitude.reference)
                       : field.gps_direction.reference;
        size_t written = 0U;
        if (!append_rational(buffer.data(), buffer.size(), &written, value)) {
            return false;
        }
        text       = { buffer.data(), written };
        *companion = make_text(arena, std::string_view(&reference, 1U),
                               TextEncoding::Utf8);
        if (companion->data.span.size != 1U) {
            return false;
        }
        break;
    }
    }
    if (text.empty()) {
        return false;
    }
    *primary = make_text(arena, text, TextEncoding::Utf8);
    return primary->data.span.size == text.size();
}

std::string_view
metadata_logical_indexed_property_path(std::string_view base, uint32_t index,
                                       std::array<char, 48U>* storage) noexcept
{
    if (!storage || base.size() + 12U > storage->size()) {
        return {};
    }

    size_t written = 0U;
    for (size_t i = 0U; i < base.size(); ++i) {
        (*storage)[written++] = base[i];
    }
    (*storage)[written++] = '[';
    const std::to_chars_result converted
        = std::to_chars(storage->data() + written,
                        storage->data() + storage->size() - 1U, index);
    if (converted.ec != std::errc()) {
        return {};
    }
    written = static_cast<size_t>(converted.ptr - storage->data());
    (*storage)[written++] = ']';
    return std::string_view(storage->data(), written);
}

}  // namespace openmeta::detail
